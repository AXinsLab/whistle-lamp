#include "audio_source.h"
#include "esp_heap_caps.h"
#include <string.h>

// 回放源上下文：内存 PCM 数组 + 读游标
typedef struct {
    const int16_t *pcm;
    size_t         n;
    size_t         pos;
} wav_ctx_t;

static size_t wav_read(audio_source_t *self, int16_t *out, size_t max)
{
    wav_ctx_t *c = (wav_ctx_t *)self->ctx;
    size_t remain = c->n - c->pos;
    size_t take = remain < max ? remain : max;
    if (take == 0) return 0;
    memcpy(out, c->pcm + c->pos, take * sizeof(int16_t));
    c->pos += take;
    return take;
}

audio_source_t *audio_source_wav(const int16_t *pcm, size_t n_samples)
{
    audio_source_t *src = calloc(1, sizeof(audio_source_t));
    wav_ctx_t      *ctx = calloc(1, sizeof(wav_ctx_t));
    if (!src || !ctx) { free(src); free(ctx); return NULL; }
    ctx->pcm = pcm;
    ctx->n   = n_samples;
    ctx->pos = 0;
    src->read = wav_read;
    src->ctx  = ctx;
    return src;
}

void audio_source_free(audio_source_t *src)
{
    if (!src) return;
    free(src->ctx);
    free(src);
}
