#pragma once
// ============================================================
// whistle_detect —— 双路检测状态机（spec §4.3）
// 输入：每帧 frame_features_t (来自 dsp_pipeline)
// 输出：lamp_event_t (送 lamp_control_post)
//
// 工作流（每帧）：
//   纯音门控 → 实时路(稳定持续音判高低色温) 或 手势路(轨迹累积+MLP分类)
//
// P4 精简实现:
//   - 实时路: 用自适应参考音判 warm/cool, 每 step_ms 触发一次
//   - 手势路: VAD onset 触发, offset 后做 MLP, 通过置信度+防抖
//   - 拒绝类 (id=9) / 持续音类 (warm=4/cool=5) 在状态机内过滤
// ============================================================
#include "esp_err.h"
#include "dsp_pipeline.h"   // frame_features_t
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    WHISTLE_STATE_IDLE,
    WHISTLE_STATE_TENTATIVE,
    WHISTLE_STATE_REALTIME,
    WHISTLE_STATE_GESTURE,
} whistle_detect_state_t;

typedef struct {
    uint64_t frame_count;
    uint64_t vad_frame_count;
    uint64_t pure_frame_count;
    uint32_t vad_segment_count;
    uint32_t last_vad_frame_count;
    uint32_t last_vad_pure_frame_count;
    uint32_t gesture_count;
    uint32_t inference_count;
    uint32_t command_count;
    uint32_t reject_count;
    uint32_t low_confidence_count;
    uint32_t disabled_count;
    uint32_t debounce_count;
    uint32_t post_failure_count;
    uint32_t last_frame_ms;
    uint32_t last_pure_ms;
    uint32_t last_inference_ms;
    uint32_t last_command_ms;
    float last_f0_hz;
    float last_f0_conf;
    float last_flatness;
    float last_energy;
    float last_inference_confidence;
    float last_vad_max_energy;
    float last_vad_max_f0_conf;
    float last_vad_min_flatness;
    int last_inference_cmd_id;
    whistle_detect_state_t state;
    bool vad_active;
    bool pure_active;
    bool vad_segment_active;
} whistle_detect_diag_t;

esp_err_t whistle_detect_init(void);
void whistle_detect_feed(const frame_features_t *f);
void whistle_detect_reset(void);
void whistle_detect_get_diag(whistle_detect_diag_t *out);
const char *whistle_detect_state_name(whistle_detect_state_t state);
