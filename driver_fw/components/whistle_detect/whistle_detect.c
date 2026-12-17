#include "whistle_detect.h"
#include "whistle_model.h"
#include "lamp_control.h"
#include "app_config.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

// 定义 WHISTLE_DETECT_FEAT_LOG 可在手势完成时打印 39 维特征(CFEAT,...),
// 供与 Python gesture_features 逐项交叉验证(见 test_app on 交叉验证用例)。默认关闭。
// #define WHISTLE_DETECT_FEAT_LOG 1

static const char *TAG = "whis_det";

// ── 配置参数（spec §4.7 第一道防线 + §4.3 双路 + §4.7 后处理）─────────────
// 注: 与采集到的实测数据匹配，仍来自宏(铁律1)，可独立调
#ifndef APP_PURE_TONE_F0_CONF_MIN
// 实测板载哨音 conf 经常 8-15 间, 训练数据(浏览器WS录音)conf 偏高。降到 8 让
// 更多帧通过门控,接近训练数据帧数(~50)。flat<=0.80 双重保护噪声仍能被拒。
#define APP_PURE_TONE_F0_CONF_MIN   8.0f
#endif
#ifndef APP_PURE_TONE_FLATNESS_MAX
// 实测: 哨音帧逐帧 flatness 跳动大 (0.1-0.9), 而 spec/REAL_WHISTLE 的 "中位 0.1-0.45"
// 是选段后的统计。逐帧门控用 0.40 会漏掉大量真哨音帧。放宽到 0.80, 与 conf>=15
// 双重保护一起仍能可靠拒绝噪声 (噪声 conf 1-14 + flat 0.4-0.6 几乎必落网)。
#define APP_PURE_TONE_FLATNESS_MAX  0.80f
#endif
#ifndef APP_WHISTLE_DETECT_CONF_THR
// P4 demo: 浅 MLP 输出概率分布较平 (峰值 0.45-0.65), spec §13 验收期望 0.85 是
// 针对生产模型(深网络+大量数据)。本宏让本组件可独立调整, 不影响其它模块的
// APP_WHISTLE_DETECT_CONF_THR 全局含义。
#define APP_WHISTLE_DETECT_CONF_THR 0.50f
#endif

// 双路判定: F0 在 sustain_stable_pct 内持续 sustain_min_ms 视作"稳定持续音"→实时路
#ifndef APP_SUSTAIN_STABLE_PCT_HUNDREDTH
#define APP_SUSTAIN_STABLE_PCT_HUNDREDTH  (APP_SUSTAIN_STABLE_PCT * 0.01f)
#endif

// 实时路: 自适应参考音（中位数慢衰减 + 滞回）
#define REF_PITCH_ALPHA   0.01f             // 每帧融合系数（慢，~100 帧才追上）
#define REF_HYST_SEMI     APP_REF_PITCH_HYSTERESIS   // 滞回(半音)，spec
#define FRAME_MS          (1000 * APP_HOP_LEN / APP_SAMPLE_RATE_HZ)  // 16ms

// 手势特征参数（与 Py gesture_features.py 严格一致）
#define GES_N_TIME        APP_TIME_NORM_POINTS    // 32
#define GES_N_SCALARS     7
#define GES_N_FEATURES    (GES_N_TIME + GES_N_SCALARS)   // 39
#define GES_MAX_FRAMES    256                      // 单手势最多帧数 (256*16ms = 4s)

// ── 内部状态 ─────────────────────────────────────────────────────────────
static whistle_detect_state_t s_state = WHISTLE_STATE_IDLE;
static int     s_frames_in_state;
static float   s_f0_buf[GES_MAX_FRAMES];   // VAD 活跃帧 + 通过门控的 F0
static int     s_f0_n;
static float   s_f0_first;                  // 进入 TENTATIVE 时第一帧 F0
static float   s_f0_min, s_f0_max;
static float   s_ref_pitch_hz;              // 自适应参考音
static bool    s_ref_initialized;
static int64_t s_last_realtime_emit_us;
static int64_t s_last_cmd_emit_us;          // 防抖
static int     s_last_cmd_id;
static bool    s_realtime_active;           // 实时路是否已发过 CONT (用于发 STOP)
// Offset 宽容：连续 N 帧非 tonal 才视作手势结束（应对 flat/conf 单帧抖动）
#define OFFSET_GRACE_FRAMES  12  // ~192ms; 板载实测哨音末段 conf 跌得快, 给足容错
static int     s_offset_streak;
static portMUX_TYPE s_diag_lock = portMUX_INITIALIZER_UNLOCKED;
static whistle_detect_diag_t s_diag;

const char *whistle_detect_state_name(whistle_detect_state_t state) {
    switch (state) {
        case WHISTLE_STATE_IDLE:      return "idle";
        case WHISTLE_STATE_TENTATIVE: return "tentative";
        case WHISTLE_STATE_REALTIME:  return "realtime";
        case WHISTLE_STATE_GESTURE:   return "gesture";
        default:                      return "unknown";
    }
}

void whistle_detect_get_diag(whistle_detect_diag_t *out) {
    if (!out) return;
    portENTER_CRITICAL(&s_diag_lock);
    *out = s_diag;
    portEXIT_CRITICAL(&s_diag_lock);
}

static void diag_record_post(esp_err_t result, uint32_t now_ms) {
    portENTER_CRITICAL(&s_diag_lock);
    if (result == ESP_OK) {
        s_diag.command_count++;
        s_diag.last_command_ms = now_ms;
    } else {
        s_diag.post_failure_count++;
    }
    portEXIT_CRITICAL(&s_diag_lock);
}

// 拒绝类（手势路过滤）
static inline bool is_reject_class(int cmd_id) {
    return cmd_id == 9 /*reject*/;
}
// 注：warm(4)/cool(5) 在手势路被分类时, 视为"短持续音 → 一次性色温调整"
// (长持续音由实时路处理 CONT)，这是端到端 demo 的设计折中

// ── 纯音门控 (spec §4.7 第一道防线, 实测修订) ─────────────────────────────
static inline bool pure_tone_pass(const frame_features_t *f) {
    return f->vad_active
        && f->f0_conf          >= APP_PURE_TONE_F0_CONF_MIN
        && f->spectral_flatness <= APP_PURE_TONE_FLATNESS_MAX
        && f->f0_hz > 0;
}

// Offset 宽容: tonal=true 时清零计数, =false 时累加; 计数 >= GRACE 才算真 offset
static bool is_offset(bool cur_tonal) {
    if (cur_tonal) { s_offset_streak = 0; return false; }
    s_offset_streak++;
    return s_offset_streak >= OFFSET_GRACE_FRAMES;
}

// ── 自适应参考音 + 滞回判定 ───────────────────────────────────────────────
static void ref_pitch_update(float f0) {
    if (!s_ref_initialized) {
        s_ref_pitch_hz = f0;
        s_ref_initialized = true;
    } else {
        s_ref_pitch_hz = (1.0f - REF_PITCH_ALPHA) * s_ref_pitch_hz + REF_PITCH_ALPHA * f0;
    }
}

// 返回 0=中(滞回死区) / +1=高 / -1=低
static int ref_pitch_classify(float f0) {
    if (!s_ref_initialized || s_ref_pitch_hz < 1e-3f) return 0;
    float semitones = 12.0f * log2f(f0 / s_ref_pitch_hz);
    if (semitones >  REF_HYST_SEMI) return +1;
    if (semitones < -REF_HYST_SEMI) return -1;
    return 0;
}

// ── 手势特征提取（与 Py gesture_features.py 镜像）─────────────────────────
static void linear_interp_resample(const float *src, int src_n,
                                   float *dst, int dst_n) {
    if (src_n < 2 || dst_n < 1) {
        for (int i = 0; i < dst_n; i++) dst[i] = 0;
        return;
    }
    float src_step = (float)(src_n - 1) / (float)(dst_n - 1);
    for (int i = 0; i < dst_n; i++) {
        float pos = i * src_step;
        int   idx = (int)pos;
        if (idx >= src_n - 1) { dst[i] = src[src_n - 1]; continue; }
        float frac = pos - (float)idx;
        dst[i] = src[idx] * (1.0f - frac) + src[idx + 1] * frac;
    }
}

static inline float semitones_safe(float ratio) {
    if (ratio < 1e-9f) ratio = 1e-9f;
    return 12.0f * log2f(ratio);
}

// 与 recorder/src/gesture_features.py 逐字镜像。
// 所有特征在**半音域**计算 (绝对音高无关, spec §4.5)。
// 数值不变性验证: 同手势在不同音区 (800→1600 vs 1500→3000) 特征完全一致。
static int extract_gesture_features(const float *f0_track, int n, float *out_feat) {
    if (n < 3) return 0;
    float tn[GES_N_TIME];
    linear_interp_resample(f0_track, n, tn, GES_N_TIME);

    // 转半音域: semi_tn[i] = 12 * log2(tn[i]) - mean(12*log2(tn))
    float log2_tn[GES_N_TIME];
    float log_mean = 0;
    for (int i = 0; i < GES_N_TIME; i++) {
        float v = tn[i] < 1.0f ? 1.0f : tn[i];
        log2_tn[i] = log2f(v);
        log_mean += log2_tn[i];
    }
    log_mean /= GES_N_TIME;
    float semi_tn[GES_N_TIME];
    for (int i = 0; i < GES_N_TIME; i++) {
        semi_tn[i] = 12.0f * (log2_tn[i] - log_mean);
    }

    // 1) shape curve = semi_tn (已减均值)
    for (int i = 0; i < GES_N_TIME; i++) out_feat[i] = semi_tn[i];

    // 2) scalars (6 个, 全部半音域无量纲)
    // 半音差分
    int dn = GES_N_TIME - 1;
    float diffs_semi[GES_N_TIME];
    for (int i = 0; i < dn; i++) diffs_semi[i] = semi_tn[i + 1] - semi_tn[i];

    // 1) direction = tanh(线性回归斜率 * 4)
    //    semi_tn 均值已为 0, 故 slope = Σ((i-x̄) * semi_tn[i]) / Σ((i-x̄)²)
    float x_mean = (GES_N_TIME - 1) / 2.0f;
    float num = 0, den = 0;
    for (int i = 0; i < GES_N_TIME; i++) {
        float dx = i - x_mean;
        num += dx * semi_tn[i];
        den += dx * dx;
    }
    float slope = (den > 1e-9f) ? (num / den) : 0.0f;
    float dir = tanhf(slope * 4.0f);

    // 2) span_semi = max(semi_tn) - min(semi_tn)
    float semi_min = semi_tn[0], semi_max = semi_tn[0];
    for (int i = 1; i < GES_N_TIME; i++) {
        if (semi_tn[i] < semi_min) semi_min = semi_tn[i];
        if (semi_tn[i] > semi_max) semi_max = semi_tn[i];
    }
    float span_semi = semi_max - semi_min;

    // 3) deriv_var = var(diffs_semi), 无量纲
    float d_mean = 0;
    for (int i = 0; i < dn; i++) d_mean += diffs_semi[i];
    d_mean /= dn;
    float d_var = 0;
    for (int i = 0; i < dn; i++) {
        float d = diffs_semi[i] - d_mean;
        d_var += d * d;
    }
    d_var /= dn;

    // 4) plateau count: 连续 |diff| < 0.8 半音段数
    int plat_n = 0, in_plat = 0;
    for (int i = 0; i < dn; i++) {
        if (fabsf(diffs_semi[i]) < 0.8f) {
            if (!in_plat) { plat_n++; in_plat = 1; }
        } else in_plat = 0;
    }

    // 5) sign changes
    int sign_changes = 0;
    if (dn > 1) {
        for (int i = 0; i < dn - 1; i++) {
            float s0 = (diffs_semi[i]   > 0) - (diffs_semi[i]   < 0);
            float s1 = (diffs_semi[i+1] > 0) - (diffs_semi[i+1] < 0);
            if (s0 * s1 < 0) sign_changes++;
        }
    }

    // 6) mid_vs_ends = mean(middle) - 0.5*(start+end)  [半音域]
    int mid_lo = GES_N_TIME / 3, mid_hi = 2 * GES_N_TIME / 3;
    float mid_sum = 0;
    for (int i = mid_lo; i < mid_hi; i++) mid_sum += semi_tn[i];
    float mid_mean = mid_sum / (float)(mid_hi - mid_lo);
    float mid_vs_ends = mid_mean - 0.5f * (semi_tn[0] + semi_tn[GES_N_TIME - 1]);

    // 7) jump_conc = (最大 2 个半音跳变之和) / (总运动量)  ── 在 tn(32点) 上算
    //    span/速度/*帧数* 均无关; 阶梯(集中跳变)高 ~0.45, 平滑滑音(摊开)低 ~0.22。
    //    用 tn 而非原始轨迹: 设备少捕获几帧时原始版 jc 虚高致滑音误判阶梯; tn 固定 32 点天然鲁棒。
    //    复用上面已算的 diffs_semi[] (= semi_tn 一阶差分)。与 Python jump_concentration() 逐字等价。
    float jc_total = 1e-6f, jc_m1 = 0.0f, jc_m2 = 0.0f;  // m1>=m2 两个最大 |Δ|
    for (int i = 0; i < dn; i++) {
        float ad = fabsf(diffs_semi[i]);
        jc_total += ad;
        if (ad > jc_m1) { jc_m2 = jc_m1; jc_m1 = ad; }
        else if (ad > jc_m2) { jc_m2 = ad; }
    }
    float jump_conc = (jc_m1 + jc_m2) / jc_total;

    out_feat[GES_N_TIME + 0] = dir;
    out_feat[GES_N_TIME + 1] = span_semi;
    out_feat[GES_N_TIME + 2] = d_var;
    out_feat[GES_N_TIME + 3] = (float)plat_n;
    out_feat[GES_N_TIME + 4] = (float)sign_changes;
    out_feat[GES_N_TIME + 5] = mid_vs_ends;
    out_feat[GES_N_TIME + 6] = jump_conc;
    return 1;
}

// ── 命令 ID → lamp 事件映射 ────────────────────────────────────────────────
static void emit_lamp_cmd(int cmd_id, uint8_t source) {
    lamp_event_t e = { .source = source, .timestamp_ms = (uint32_t)(esp_timer_get_time() / 1000) };
    switch (cmd_id) {
        case 0: e.cmd = LAMP_CMD_TURN_ON; break;
        case 1: e.cmd = LAMP_CMD_TURN_OFF; break;
        case 2: e.cmd = LAMP_CMD_BRIGHTNESS_UP; break;
        case 3: e.cmd = LAMP_CMD_BRIGHTNESS_DOWN; break;
        case 4: e.cmd = LAMP_CMD_TEMP_WARMER; break;  // 短持续高音 → 一次性暖
        case 5: e.cmd = LAMP_CMD_TEMP_COOLER; break;  // 短持续低音 → 一次性冷
        case 6: case 7: case 8:
            // 扩展槽：spec §4.8 用户后填功能，本桩用亮度上调表示
            e.cmd = LAMP_CMD_BRIGHTNESS_UP; break;
        default:
            return;
    }
    diag_record_post(lamp_control_post(&e), e.timestamp_ms);
}

// ── 状态转移 ──────────────────────────────────────────────────────────────
static void enter_state(whistle_detect_state_t st) {
    s_state = st;
    s_frames_in_state = 0;
    if (st == WHISTLE_STATE_IDLE) {
        s_f0_n = 0;
        if (s_realtime_active) {
            // 收尾: 发 STOP
            lamp_event_t e = { .cmd = LAMP_CMD_TEMP_STOP, .source = 0,
                               .timestamp_ms = (uint32_t)(esp_timer_get_time() / 1000) };
            diag_record_post(lamp_control_post(&e), e.timestamp_ms);
            s_realtime_active = false;
        }
    }
}

static void finalize_gesture(void) {
    // 提取特征 → 推理 → 后处理 → emit
    if (s_f0_n < 3) { enter_state(WHISTLE_STATE_IDLE); return; }
    float feat[GES_N_FEATURES];
    if (!extract_gesture_features(s_f0_buf, s_f0_n, feat)) {
        enter_state(WHISTLE_STATE_IDLE); return;
    }
#ifdef WHISTLE_DETECT_FEAT_LOG
    printf("CFEAT,");
    for (int i = 0; i < GES_N_FEATURES; i++) printf("%.6f%s", feat[i], i+1<GES_N_FEATURES?",":"\n");
#endif
    infer_result_t r = whistle_model_infer(feat);
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    portENTER_CRITICAL(&s_diag_lock);
    s_diag.gesture_count++;
    s_diag.inference_count++;
    s_diag.last_inference_ms = now_ms;
    s_diag.last_inference_cmd_id = r.cmd_id;
    s_diag.last_inference_confidence = r.confidence;
    portEXIT_CRITICAL(&s_diag_lock);
    ESP_LOGI(TAG, "手势完成: 帧%d → %s (conf=%.2f)",
             s_f0_n, whistle_model_class_name(r.cmd_id), r.confidence);

    // 第二道防线: 置信度 + 防抖 + 拒绝类
    if (is_reject_class(r.cmd_id)) {
        portENTER_CRITICAL(&s_diag_lock);
        s_diag.reject_count++;
        portEXIT_CRITICAL(&s_diag_lock);
        ESP_LOGI(TAG, "  → 拒绝类，不触发"); enter_state(WHISTLE_STATE_IDLE); return;
    }
    // 未启用命令防护: 无训练数据的扩展槽(ext_135/up_down/down_up)对应输出神经元
    // 不受训练约束, 分布外输入可能高置信度落入 → 误驱动灯。默认掩码只放行已训练类,
    // 补齐 ext 数据重训后在 app_config.h 置位对应 bit 启用(spec §4.8 扩展槽)。
    if (!((APP_ENABLED_CMD_MASK >> r.cmd_id) & 1u)) {
        portENTER_CRITICAL(&s_diag_lock);
        s_diag.disabled_count++;
        portEXIT_CRITICAL(&s_diag_lock);
        ESP_LOGI(TAG, "  → 命令 %d(%s) 未启用(扩展槽无数据)，不触发",
                 r.cmd_id, whistle_model_class_name(r.cmd_id));
        enter_state(WHISTLE_STATE_IDLE); return;
    }
    if (r.confidence < APP_WHISTLE_DETECT_CONF_THR) {
        portENTER_CRITICAL(&s_diag_lock);
        s_diag.low_confidence_count++;
        portEXIT_CRITICAL(&s_diag_lock);
        ESP_LOGI(TAG, "  → 置信度低 (<%.2f)，不触发", APP_WHISTLE_DETECT_CONF_THR);
        enter_state(WHISTLE_STATE_IDLE); return;
    }
    int64_t now = esp_timer_get_time();
    if (r.cmd_id == s_last_cmd_id &&
        (now - s_last_cmd_emit_us) < (int64_t)APP_DEBOUNCE_MS * 1000) {
        portENTER_CRITICAL(&s_diag_lock);
        s_diag.debounce_count++;
        portEXIT_CRITICAL(&s_diag_lock);
        ESP_LOGI(TAG, "  → 防抖窗内同命令，不触发");
        enter_state(WHISTLE_STATE_IDLE); return;
    }
    s_last_cmd_id = r.cmd_id;
    s_last_cmd_emit_us = now;
    emit_lamp_cmd(r.cmd_id, 0 /*whistle*/);
    enter_state(WHISTLE_STATE_IDLE);
}

void whistle_detect_feed(const frame_features_t *f) {
    bool pure  = pure_tone_pass(f);
    bool ended = is_offset(pure);
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    portENTER_CRITICAL(&s_diag_lock);
    s_diag.frame_count++;
    s_diag.last_frame_ms = now_ms;
    s_diag.last_f0_hz = f->f0_hz;
    s_diag.last_f0_conf = f->f0_conf;
    s_diag.last_flatness = f->spectral_flatness;
    s_diag.last_energy = f->energy;
    s_diag.vad_active = f->vad_active;
    s_diag.pure_active = pure;
    if (f->vad_active) {
        s_diag.vad_frame_count++;
        if (!s_diag.vad_segment_active) {
            s_diag.vad_segment_active = true;
            s_diag.vad_segment_count++;
            s_diag.last_vad_frame_count = 0;
            s_diag.last_vad_pure_frame_count = 0;
            s_diag.last_vad_max_energy = 0.0f;
            s_diag.last_vad_max_f0_conf = 0.0f;
            s_diag.last_vad_min_flatness = 1.0f;
        }
        s_diag.last_vad_frame_count++;
        if (pure) s_diag.last_vad_pure_frame_count++;
        if (f->energy > s_diag.last_vad_max_energy) {
            s_diag.last_vad_max_energy = f->energy;
        }
        if (f->f0_conf > s_diag.last_vad_max_f0_conf) {
            s_diag.last_vad_max_f0_conf = f->f0_conf;
        }
        if (f->spectral_flatness < s_diag.last_vad_min_flatness) {
            s_diag.last_vad_min_flatness = f->spectral_flatness;
        }
    } else {
        s_diag.vad_segment_active = false;
    }
    if (pure) {
        s_diag.pure_frame_count++;
        s_diag.last_pure_ms = now_ms;
    }
    portEXIT_CRITICAL(&s_diag_lock);
    // 注: state transitions use `pure` (即时), 但 offset 用 `ended` 宽容判定

    switch (s_state) {
        case WHISTLE_STATE_IDLE:
            if (pure) {
                s_f0_first = f->f0_hz;
                s_f0_min = s_f0_max = f->f0_hz;
                s_f0_buf[0] = f->f0_hz;
                s_f0_n = 1;
                enter_state(WHISTLE_STATE_TENTATIVE);
            }
            break;

        case WHISTLE_STATE_TENTATIVE:
            if (ended) {
                if (s_f0_n < 3) { enter_state(WHISTLE_STATE_IDLE); }
                else finalize_gesture();
                break;
            }
            // 宽容窗内: 仅 pure 帧累积 F0; 否则只递增时间
            if (pure) {
                if (s_f0_n < GES_MAX_FRAMES) s_f0_buf[s_f0_n++] = f->f0_hz;
                if (f->f0_hz < s_f0_min) s_f0_min = f->f0_hz;
                if (f->f0_hz > s_f0_max) s_f0_max = f->f0_hz;
            }
            s_frames_in_state++;
            // 判断走哪条路: 持续 sustain_min_ms 且范围在 sustain_stable_pct → 实时路
            if (s_frames_in_state * FRAME_MS >= APP_SUSTAIN_MIN_MS) {
                float span_pct = (s_f0_max - s_f0_min) / s_f0_first * 100.0f;
                if (span_pct <= APP_SUSTAIN_STABLE_PCT) {
                    enter_state(WHISTLE_STATE_REALTIME);
                } else {
                    enter_state(WHISTLE_STATE_GESTURE);
                    // 进入手势路时把 TENTATIVE 累积的 F0 已经在 buf 里, 继续累积
                }
            }
            break;

        case WHISTLE_STATE_REALTIME: {
            if (ended) { enter_state(WHISTLE_STATE_IDLE); break; }
            if (!pure) break;  // 宽容窗内丢的帧, 不 emit
            // 注意: 实时路**不**更新参考音。参考音代表"用户音域中心"(spec §4.6),
            // 若在此用当前持续音更新, 会以 ALPHA/帧 慢慢把 ref 拉到当前音,
            // 数秒后落入滞回死区 → 色温调节自行停止(用户视角"吹着吹着失灵")。
            // 参考音改由手势路的 pure 帧慢更新(手势天然覆盖音域上下 → 均值=音域中心)。
            int64_t now = esp_timer_get_time();
            if ((now - s_last_realtime_emit_us) >= (int64_t)APP_COLOR_TEMP_STEP_MS * 1000) {
                int dir = ref_pitch_classify(f->f0_hz);
                if (dir != 0) {
                    lamp_event_t e = { .source = 0,
                                       .timestamp_ms = (uint32_t)(now / 1000) };
                    e.cmd = (dir > 0) ? LAMP_CMD_TEMP_WARMER_CONT : LAMP_CMD_TEMP_COOLER_CONT;
                    diag_record_post(lamp_control_post(&e), e.timestamp_ms);
                    s_realtime_active = true;
                    s_last_realtime_emit_us = now;
                }
            }
            break;
        }

        case WHISTLE_STATE_GESTURE:
            if (ended) { finalize_gesture(); break; }
            if (pure && s_f0_n < GES_MAX_FRAMES) {
                s_f0_buf[s_f0_n++] = f->f0_hz;
                ref_pitch_update(f->f0_hz);  // 参考音在手势路慢更新(见 ST_REALTIME 说明)
            }
            if (s_f0_n >= GES_MAX_FRAMES) finalize_gesture();
            break;
    }
    portENTER_CRITICAL(&s_diag_lock);
    s_diag.state = s_state;
    portEXIT_CRITICAL(&s_diag_lock);
}

void whistle_detect_reset(void) {
    enter_state(WHISTLE_STATE_IDLE);
    // 用默认参考音 (1200Hz, 半音区中点) 立即可用 — 避免首段被自适应"同化"陷入滞回死区。
    // 后续帧会以 ALPHA=0.01 慢速融合实际 F0, 即"长期收敛到用户中性音"。
    s_ref_pitch_hz = APP_REF_PITCH_DEFAULT_HZ;
    s_ref_initialized = true;
    s_last_realtime_emit_us = 0;
    s_last_cmd_emit_us = 0;
    s_last_cmd_id = -1;
    s_realtime_active = false;
    s_offset_streak = 0;
    portENTER_CRITICAL(&s_diag_lock);
    memset(&s_diag, 0, sizeof(s_diag));
    s_diag.last_inference_cmd_id = -1;
    s_diag.state = WHISTLE_STATE_IDLE;
    portEXIT_CRITICAL(&s_diag_lock);
}

esp_err_t whistle_detect_init(void) {
    whistle_detect_reset();
    ESP_LOGI(TAG, "init: gate(f0_conf>=%.0f, flat<=%.2f) sustain(>=%dms, ±%d%%) "
                  "conf_thr=%.2f debounce=%dms",
             APP_PURE_TONE_F0_CONF_MIN, APP_PURE_TONE_FLATNESS_MAX,
             APP_SUSTAIN_MIN_MS, APP_SUSTAIN_STABLE_PCT,
             APP_WHISTLE_DETECT_CONF_THR, APP_DEBOUNCE_MS);
    return ESP_OK;
}
