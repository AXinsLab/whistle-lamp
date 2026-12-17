#pragma once
// ============================================================
// dsp_pipeline — C 侧帧级特征提取管线（spec §4.1/§4.2）
// 链路：int16 PCM → 带通(HPF+LPF biquad) → 预加重 → overlap分帧 + Hann
//       → 512点FFT(esp-dsp) → 8维帧级特征 → VAD滞回 → 每帧回调
// 与 recorder/src/dsp.py 镜像，逐项一致（S6，P4 模型上板前提）。
// 参数全部来自 app_config.h（见 AGENTS.md 配置集中约束）。
// ============================================================
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// 8 维帧级特征 + VAD（顺序/含义与 dsp.py FrameFeatures 一致）
typedef struct {
    float f0_hz;                 // 基频（F0 搜索区内主谱峰）
    float f0_conf;               // F0 置信度（峰值/均值比）
    float harmonic_ratio;        // 前3谐波(2F0,3F0)能量 / 带内总能量
    float spectral_centroid_hz;  // 谱质心
    float energy;                // 帧时域 RMS（加窗前）
    float zcr;                   // 过零率 [0,1]
    float spectral_flatness;     // 谱平坦度 [0,1]
    float f0_delta;              // F0 相邻帧变化（Hz）
    bool  vad_active;            // VAD 滞回状态
} frame_features_t;

// 每提取出一帧特征调用一次
typedef void (*frame_cb_t)(const frame_features_t *f, void *ctx);

// 初始化：生成 biquad 系数 + Hann 窗 + FFT 表（全局一次）
esp_err_t dsp_pipeline_init(void);

// 喂入 n 个 int16 样本（任意块大小），凑满一帧(512)即按 hop(256) 回调
void dsp_pipeline_feed(const int16_t *samples, size_t n, frame_cb_t cb, void *ctx);

// 复位所有状态（滤波延迟线/预加重/帧缓冲/VAD/prev_f0）——回放/一致性测试每段前调用
void dsp_pipeline_reset(void);
