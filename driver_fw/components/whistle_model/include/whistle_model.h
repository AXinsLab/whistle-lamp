#pragma once
// ============================================================
// whistle_model —— 量化 MLP 推理（fp32 输入 → INT8 三层 → 10 类 logits）
// 模型权重在 model_data.h 中（由 recorder/src/export_to_c.py 生成）
// 对应 P4.5/P4.8（精简版，无 esp-dl 依赖）
// ============================================================
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    int   cmd_id;       // 0..9 (与 dataset.CLASS_IDS 一致)
    float confidence;   // softmax 概率
    float logits[10];   // 原始 logits，调试/扩展用
} infer_result_t;

esp_err_t whistle_model_init(void);

// 输入: feat[38]（已与 Python 一致的特征向量, 未做归一化）
// 内部完成: 减均值/除标准差 → 量化 → 三层 INT8 → softmax → argmax
infer_result_t whistle_model_infer(const float *feat);

// 类名查表（与 dataset.py CLASS_IDS 一致）
const char *whistle_model_class_name(int cmd_id);
