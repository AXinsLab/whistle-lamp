#include "audio_source.h"
#include <stdlib.h>
#include <string.h>

// 实采源上下文：包装 P1 的 PSRAM ringbuffer（BYTEBUF 类型）
typedef struct {
    RingbufHandle_t rb;
} i2s_ctx_t;

static size_t i2s_read(audio_source_t *self, int16_t *out, size_t max)
{
    i2s_ctx_t *c = (i2s_ctx_t *)self->ctx;
    size_t got_bytes = 0;
    // 最多取 max 个 int16，短超时不阻塞调用方
    void *item = xRingbufferReceiveUpTo(c->rb, &got_bytes,
                                        pdMS_TO_TICKS(100), max * sizeof(int16_t));
    if (!item) return 0;
    size_t n = got_bytes / sizeof(int16_t);
    memcpy(out, item, n * sizeof(int16_t));
    vRingbufferReturnItem(c->rb, item);
    return n;
}

audio_source_t *audio_source_i2s(RingbufHandle_t rb)
{
    audio_source_t *src = calloc(1, sizeof(audio_source_t));
    i2s_ctx_t      *ctx = calloc(1, sizeof(i2s_ctx_t));
    if (!src || !ctx) { free(src); free(ctx); return NULL; }
    ctx->rb   = rb;
    src->read = i2s_read;
    src->ctx  = ctx;
    return src;
}
