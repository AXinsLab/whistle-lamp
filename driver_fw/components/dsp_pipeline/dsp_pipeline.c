#include "dsp_pipeline.h"
#include "app_config.h"
#include "esp_dsp.h"
#include "esp_log.h"
#include <math.h>
#include <string.h>

static const char *TAG = "dsp_pipe";

#define N        APP_FRAME_LEN          // 512
#define HOP      APP_HOP_LEN            // 256
#define NBINS    (APP_FRAME_LEN / 2 + 1) // 257

// ── 静态缓冲（.bss，避免大栈）──────────────────────────────────────────────
static float s_hann[N];                 // Hann 窗（与 numpy.hanning 同公式）
static float s_fft[N * 2] __attribute__((aligned(16))); // ESP32-S3 AES3 FFT 使用 64-bit 成对访存
_Static_assert(__alignof__(s_fft) >= 16, "ESP-DSP FFT workspace must be 16-byte aligned");
static float s_mag[NBINS];              // 幅度谱 0..256
static float s_frame[N];                // 当前帧累积缓冲（带通+预加重后）

// ── biquad 系数（RBJ，由 dsps_biquad_gen 生成）+ 延迟线状态 ──────────────────
static float s_hpf[5], s_lpf[5];        // {b0,b1,b2,a1,a2}
static float s_hpf_w[2], s_lpf_w[2];    // 各 biquad 延迟线

// ── 流式状态 ────────────────────────────────────────────────────────────────
static float s_preemph_prev;            // 预加重 x[n-1]
static int   s_fill;                    // s_frame 已填样本数
static bool  s_vad_active;
static float s_prev_f0;

// ── 频率 bin 常量（init 时按 config 计算，不写死）────────────────────────────
static float s_bin_hz;
static int   s_f0_lo_bin, s_f0_hi_bin, s_bp_hi_bin;

esp_err_t dsp_pipeline_init(void)
{
    // RBJ biquad 系数：归一化频率 = cutoff_hz / sample_rate
    dsps_biquad_gen_hpf_f32(s_hpf, (float)APP_BANDPASS_LOW_HZ  / APP_SAMPLE_RATE_HZ, APP_BANDPASS_Q);
    dsps_biquad_gen_lpf_f32(s_lpf, (float)APP_BANDPASS_HIGH_HZ / APP_SAMPLE_RATE_HZ, APP_BANDPASS_Q);

    // Hann 窗：0.5*(1-cos(2πn/(N-1)))，与 numpy.hanning / dsps_wind_hann_f32 一致
    for (int i = 0; i < N; i++) {
        s_hann[i] = 0.5f * (1.0f - cosf(2.0f * (float)M_PI * i / (N - 1)));
    }

    esp_err_t r = dsps_fft2r_init_fc32(NULL, N);
    if (r != ESP_OK) { ESP_LOGE(TAG, "fft init failed: %d", r); return r; }

    s_bin_hz    = (float)APP_SAMPLE_RATE_HZ / N;                       // 31.25
    s_f0_lo_bin = (int)ceilf((float)APP_F0_SEARCH_LOW_HZ  / s_bin_hz); // 20
    s_f0_hi_bin = (int)floorf((float)APP_F0_SEARCH_HIGH_HZ / s_bin_hz);// 76
    s_bp_hi_bin = (int)floorf((float)APP_BANDPASS_HIGH_HZ / s_bin_hz); // 160

    dsp_pipeline_reset();
    ESP_LOGI(TAG, "init: bin=%.2fHz f0[%d..%d] bp_hi=%d", s_bin_hz, s_f0_lo_bin, s_f0_hi_bin, s_bp_hi_bin);
    return ESP_OK;
}

void dsp_pipeline_reset(void)
{
    s_hpf_w[0] = s_hpf_w[1] = 0.0f;
    s_lpf_w[0] = s_lpf_w[1] = 0.0f;
    s_preemph_prev = 0.0f;
    s_fill = 0;
    s_vad_active = false;
    s_prev_f0 = 0.0f;
    memset(s_frame, 0, sizeof(s_frame));
}

// ── 在当前 s_frame[0..N-1] 上计算 8 维特征（与 dsp.py 逐项一致）──────────────
static void compute_features(frame_features_t *out)
{
    const float eps = APP_FEATURE_EPS;

    // 能量 RMS（加窗前，时域）
    double sumsq = 0.0;
    for (int i = 0; i < N; i++) sumsq += (double)s_frame[i] * s_frame[i];
    float energy = sqrtf((float)(sumsq / N) + eps);

    // ZCR：符号变化数 / (2*(N-1))，sign(0)=0，与 numpy.sign 一致
    int zc = 0;
    for (int i = 1; i < N; i++) {
        float a = s_frame[i - 1], b = s_frame[i];
        int sa = (a > 0) - (a < 0);
        int sb = (b > 0) - (b < 0);
        zc += abs(sb - sa);
    }
    float zcr = (float)zc / (2.0f * (N - 1));

    // 加窗 → 装入交织复数（Im=0）→ FFT → bit reverse → 幅度谱
    for (int i = 0; i < N; i++) {
        s_fft[2 * i]     = s_frame[i] * s_hann[i];
        s_fft[2 * i + 1] = 0.0f;
    }
    dsps_fft2r_fc32(s_fft, N);
    dsps_bit_rev_fc32(s_fft, N);
    for (int k = 0; k < NBINS; k++) {
        float re = s_fft[2 * k], im = s_fft[2 * k + 1];
        s_mag[k] = sqrtf(re * re + im * im);
    }

    // F0：搜索区内峰值；置信度 = 峰值 / mean(mag[1..N/2])
    int lo = s_f0_lo_bin, hi = s_f0_hi_bin;
    int peak = lo; float peak_val = s_mag[lo];
    for (int k = lo + 1; k <= hi; k++) {
        if (s_mag[k] > peak_val) { peak_val = s_mag[k]; peak = k; }
    }
    double mean_acc = 0.0;
    for (int k = 1; k < NBINS; k++) mean_acc += s_mag[k];  // 1..256
    float mean_mag = (float)(mean_acc / (NBINS - 1)) + eps;
    float f0 = peak * s_bin_hz;
    float f0_conf = peak_val / mean_mag;

    // 谐波比：2F0,3F0 邻 bin 能量 / 带内(1..bp_hi)总能量
    double total = eps;
    for (int k = 1; k <= s_bp_hi_bin; k++) total += (double)s_mag[k] * s_mag[k];
    double harm = 0.0;
    if (f0 >= eps) {
        for (int kk = 2; kk <= 3; kk++) {
            int bk = (int)lroundf(kk * f0 / s_bin_hz);
            int blo = bk - 1; if (blo < 1) blo = 1;
            int bhi = bk + 1; if (bhi > s_bp_hi_bin) bhi = s_bp_hi_bin;
            for (int k = blo; k <= bhi; k++) harm += (double)s_mag[k] * s_mag[k];
        }
    }
    float harmonic_ratio = (float)(harm / total);

    // 谱质心：Σ(k*mag)*bin_hz / Σmag，k=1..bp_hi
    double num = 0.0, den = eps;
    for (int k = 1; k <= s_bp_hi_bin; k++) { num += (double)k * s_mag[k]; den += s_mag[k]; }
    float centroid = (float)(num / den) * s_bin_hz;

    // 谱平坦度：exp(mean(log(mag+eps))) / (mean(mag)+eps)，k=1..bp_hi（double 累加）
    double logsum = 0.0, arisum = 0.0; int cnt = s_bp_hi_bin;  // 1..bp_hi
    for (int k = 1; k <= s_bp_hi_bin; k++) {
        double m = (double)s_mag[k] + eps;
        logsum += log(m);
        arisum += m;
    }
    double geo = exp(logsum / cnt);
    double ari = arisum / cnt + eps;
    float flatness = (float)(geo / ari);
    if (flatness > 1.0f) flatness = 1.0f;

    // VAD 滞回
    float energy_db = 20.0f * log10f(energy + eps);
    float norm = (energy_db - APP_VAD_NOISE_FLOOR_DB) / (APP_VAD_DYNAMIC_RANGE_DB + eps);
    if (norm < 0) norm = 0;
    if (norm > 1) norm = 1;
    if (!s_vad_active && norm > APP_VAD_ON_THRESHOLD)      s_vad_active = true;
    else if (s_vad_active && norm < APP_VAD_OFF_THRESHOLD) s_vad_active = false;

    out->f0_hz = f0;
    out->f0_conf = f0_conf;
    out->harmonic_ratio = harmonic_ratio;
    out->spectral_centroid_hz = centroid;
    out->energy = energy;
    out->zcr = zcr;
    out->spectral_flatness = flatness;
    out->f0_delta = f0 - s_prev_f0;
    out->vad_active = s_vad_active;
    s_prev_f0 = f0;
}

void dsp_pipeline_feed(const int16_t *samples, size_t n, frame_cb_t cb, void *ctx)
{
    for (size_t i = 0; i < n; i++) {
        // int16 → float（/32768，与 dsp.py 一致）
        float x = (float)samples[i] / 32768.0f;

        // 带通：HPF → LPF（dsps_biquad_f32 逐样本可调，保持延迟线状态）
        float hp, lp;
        dsps_biquad_f32(&x, &hp, 1, s_hpf, s_hpf_w);
        dsps_biquad_f32(&hp, &lp, 1, s_lpf, s_lpf_w);

        // 预加重：y = x - α*x[n-1]
        float pe = lp - APP_PREEMPHASIS_ALPHA * s_preemph_prev;
        s_preemph_prev = lp;

        // 累积成帧
        s_frame[s_fill++] = pe;
        if (s_fill == N) {
            frame_features_t f;
            compute_features(&f);
            if (cb) cb(&f, ctx);
            // 滑动 hop：保留尾部 (N-HOP) 个样本作下一帧重叠
            memmove(s_frame, s_frame + HOP, (N - HOP) * sizeof(float));
            s_fill = N - HOP;
        }
    }
}
