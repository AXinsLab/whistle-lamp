#pragma once
// ============================================================
// 音频源抽象（01-simulation-and-test-strategy.md §4.1）
// 让"实采(I2S)"与"回放(内存 wav 数组)"共用完全相同的下游 DSP 代码，
// 录音回放仿真才有意义（喂回放 wav == 喂真实采集）。
// ============================================================
#include <stddef.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"

typedef struct audio_source_s audio_source_t;

// 读取最多 max 个 int16 样本到 out，返回实际读到的样本数；0 表示暂无/结束
typedef size_t (*audio_source_read_fn)(audio_source_t *self, int16_t *out, size_t max);

struct audio_source_s {
    audio_source_read_fn read;
    void                *ctx;
};

// 实采源：从 audio_capture 的 PSRAM ringbuffer 消费 PCM（P1 已有 ringbuf）
audio_source_t *audio_source_i2s(RingbufHandle_t rb);

// 回放源：从内存中的 int16 PCM 数组顺序读出（P2/P4 仿真/一致性测试用）
// pcm 生命周期由调用方保证；读到末尾后返回 0
audio_source_t *audio_source_wav(const int16_t *pcm, size_t n_samples);

// 释放源对象（i2s 源不拥有 ringbuf，wav 源不拥有 pcm，仅释放包装体）
void audio_source_free(audio_source_t *src);
