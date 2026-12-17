#include "whistle_model.h"
#include "model_data.h"
#include "esp_log.h"
#include <math.h>
#include <stdlib.h>

static const char *TAG = "whistle_mdl";

static const char *CLASS_NAMES[] = {
    "on", "off", "bright", "dim", "warm", "cool",
    "ext_135", "ext_up_down", "ext_down_up", "reject",
};

esp_err_t whistle_model_init(void)
{
    ESP_LOGI(TAG, "init: %d -> %d -> %d -> %d (INT8 sym quant)",
             MODEL_N_IN, MODEL_N_H1, MODEL_N_H2, MODEL_N_OUT);
    return ESP_OK;
}

const char *whistle_model_class_name(int id)
{
    if (id < 0 || id >= MODEL_N_OUT) return "?";
    return CLASS_NAMES[id];
}

// 对称量化裁切到 INT8 范围
static inline int8_t clip_i8(int32_t v)
{
    if (v > 127) return 127;
    if (v < -127) return -127;
    return (int8_t)v;
}

// INT8 重量化: fp32_val / scale → INT8 (clipped, rounded)
static inline int8_t requantize(float val, float scale)
{
    int32_t q = (int32_t)lroundf(val / scale);
    return clip_i8(q);
}

// 单层 INT8 矩阵向量乘: out_fp32[j] = (Σ qW[i][j] * qx[i]) * (scale_x * scale_w) + b[j]
// W 行优先存储, 形状 [in_dim][out_dim]
static void linear_int8(const int8_t *qx, int in_dim,
                        const int8_t *W,  int out_dim,
                        const float *b,
                        float scale_x, float scale_w,
                        float *out_fp32)
{
    const float scale_xw = scale_x * scale_w;
    for (int j = 0; j < out_dim; j++) {
        int32_t acc = 0;
        for (int i = 0; i < in_dim; i++) {
            acc += (int32_t)W[i * out_dim + j] * (int32_t)qx[i];
        }
        out_fp32[j] = (float)acc * scale_xw + b[j];
    }
}

infer_result_t whistle_model_infer(const float *feat)
{
    infer_result_t r = {0};

    // 1) 输入归一化 + 量化
    int8_t qx[MODEL_N_IN];
    for (int i = 0; i < MODEL_N_IN; i++) {
        float xn = (feat[i] - MODEL_FEAT_MEAN[i]) / MODEL_FEAT_STD[i];
        qx[i] = requantize(xn, MODEL_SCALE_X);
    }

    // 2) Layer 1: fp32 输出 → ReLU → 量化到 A1 尺度
    float h1_f[MODEL_N_H1];
    linear_int8(qx, MODEL_N_IN, MODEL_W1, MODEL_N_H1, MODEL_B1,
                MODEL_SCALE_X, MODEL_SCALE_W1, h1_f);
    int8_t qh1[MODEL_N_H1];
    for (int j = 0; j < MODEL_N_H1; j++) {
        float v = h1_f[j]; if (v < 0) v = 0;     // ReLU
        qh1[j] = requantize(v, MODEL_SCALE_A1);
    }

    // 3) Layer 2: 同上 → A2 尺度
    float h2_f[MODEL_N_H2];
    linear_int8(qh1, MODEL_N_H1, MODEL_W2, MODEL_N_H2, MODEL_B2,
                MODEL_SCALE_A1, MODEL_SCALE_W2, h2_f);
    int8_t qh2[MODEL_N_H2];
    for (int j = 0; j < MODEL_N_H2; j++) {
        float v = h2_f[j]; if (v < 0) v = 0;
        qh2[j] = requantize(v, MODEL_SCALE_A2);
    }

    // 4) Layer 3 (输出层): 无 ReLU, 直接 fp32 logits
    linear_int8(qh2, MODEL_N_H2, MODEL_W3, MODEL_N_OUT, MODEL_B3,
                MODEL_SCALE_A2, MODEL_SCALE_W3, r.logits);

    // 5) softmax + argmax
    float lmax = r.logits[0]; int best = 0;
    for (int j = 1; j < MODEL_N_OUT; j++) {
        if (r.logits[j] > lmax) { lmax = r.logits[j]; best = j; }
    }
    float sum = 0;
    float probs[MODEL_N_OUT];
    for (int j = 0; j < MODEL_N_OUT; j++) {
        probs[j] = expf(r.logits[j] - lmax);
        sum += probs[j];
    }
    r.cmd_id = best;
    r.confidence = probs[best] / sum;
    return r;
}
