#include "audio_capture.h"
#include "app_config.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/ringbuf.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include <string.h>

static const char *TAG = "audio_cap";

static i2s_chan_handle_t s_rx_chan = NULL;
static RingbufHandle_t   s_ringbuf = NULL;
static TaskHandle_t      s_task   = NULL;
static TaskHandle_t      s_start_waiter = NULL;
static volatile bool     s_running = false;
static volatile esp_err_t s_start_result = ESP_ERR_INVALID_STATE;
static DRAM_ATTR volatile uint32_t s_rx_queue_overflows = 0;

#define MIC_WAKE_FRAMES ((APP_I2S_SAMPLE_RATE_HZ * APP_ZTS6672_WAKE_MS) / 1000)
#define STARTUP_DISCARD_FRAMES ((APP_I2S_SAMPLE_RATE_HZ * APP_I2S_STARTUP_DISCARD_MS) / 1000)

/* 15-tap half-band FIR, Q15. 32kHz -> 16kHz 前先抑制 8kHz 以上频率，
 * 避免高频环境噪声折叠进 0-8kHz 的口哨识别频带。系数对称且和为 32768。 */
static const int16_t s_decim_fir_q15[15] = {
    -120, 0, 530, 0, -2242, 0, 9995, 16442,
    9995, 0, -2242, 0, 530, 0, -120,
};

_Static_assert(APP_I2S_SAMPLE_RATE_HZ == APP_SAMPLE_RATE_HZ * 2,
               "audio decimator currently requires an exact 2:1 ratio");
_Static_assert(APP_I2S_SLOT_COUNT == 2,
               "final ZTS6672 capture expects I2S1 stereo RX");
_Static_assert(APP_I2S_SLOT_BITS == 32,
               "ZTS6672 requires a 32-bit physical I2S slot at 32kHz");
_Static_assert(APP_I2S_SAMPLE_RATE_HZ * 2 * APP_I2S_SLOT_BITS >= APP_ZTS6672_BCLK_MIN_HZ,
               "ZTS6672 BCLK is below its datasheet minimum");
_Static_assert(APP_I2S_STARTUP_DISCARD_MS > APP_ZTS6672_WAKE_MS,
               "slot latch needs a post-wake observation window");
_Static_assert(APP_I2S_FALLBACK_DMA_SLOT < APP_I2S_SLOT_COUNT,
               "fallback DMA slot is out of range");

static int32_t unpack_pcm16(const uint32_t *raw, size_t frame, size_t slot)
{
    return (int16_t)(raw[frame * APP_I2S_SLOT_COUNT + slot] >> APP_I2S_DMA_MSB_SHIFT);
}

static bool IRAM_ATTR on_rx_queue_overflow(i2s_chan_handle_t handle,
                                            i2s_event_data_t *event,
                                            void *user_ctx)
{
    (void)handle;
    (void)event;
    (void)user_ctx;
    ++s_rx_queue_overflows;
    return false;
}

static void capture_task(void *arg)
{
    (void)arg;
    static uint32_t raw[APP_I2S_DMA_FRAMES * APP_I2S_SLOT_COUNT];
    static int16_t buf[(APP_I2S_DMA_FRAMES + 1) / APP_I2S_DOWNSAMPLE];
    static int32_t fir_hist[15];
    static unsigned fir_pos = 0;
    static unsigned decim_phase = 0;
    static int32_t dc_acc = 0;   /* Q(APP_I2S_HPF_SHIFT), persists across chunks */
    unsigned consecutive_zero_frames = 0;
    uint64_t total_input_frames = 0;
    uint64_t latch_energy[APP_I2S_SLOT_COUNT] = {0};
    unsigned active_slot = APP_I2S_FALLBACK_DMA_SLOT;
    bool active_slot_latched = false;
    size_t bytes_read = 0;

    const esp_err_t enable_ret = i2s_channel_enable(s_rx_chan);
    if (enable_ret != ESP_OK) {
        s_start_result = enable_ret;
        if (s_start_waiter) xTaskNotifyGive(s_start_waiter);
        s_running = false;
        s_task = NULL;
        vTaskDelete(NULL);
        return;
    }
    s_start_result = ESP_OK;
    if (s_start_waiter) xTaskNotifyGive(s_start_waiter);

    while (s_running) {
        esp_err_t ret = i2s_channel_read(s_rx_chan, raw,
                                         sizeof(raw),
                                         &bytes_read, pdMS_TO_TICKS(400));
        if (ret != ESP_OK || bytes_read == 0) continue;

        size_t out_count = 0;
        const size_t input_frames = bytes_read / (sizeof(raw[0]) * APP_I2S_SLOT_COUNT);

        /* The microphone can need 50 ms to wake. Pick one DMA slot during the
         * discarded 50-100 ms window, then keep it fixed for this run. */
        if (!active_slot_latched) {
            for (size_t i = 0; i < input_frames; ++i) {
                const uint64_t absolute_frame = total_input_frames + i;
                if (absolute_frame < MIC_WAKE_FRAMES || absolute_frame >= STARTUP_DISCARD_FRAMES) continue;
                for (size_t slot = 0; slot < APP_I2S_SLOT_COUNT; ++slot) {
                    const int32_t sample = unpack_pcm16(raw, i, slot);
                    latch_energy[slot] += sample < 0 ? (uint32_t)(-sample) : (uint32_t)sample;
                }
            }
            if (total_input_frames + input_frames >= STARTUP_DISCARD_FRAMES) {
                if (latch_energy[0] != latch_energy[1]) {
                    active_slot = latch_energy[1] > latch_energy[0] ? 1U : 0U;
                } else {
                    ESP_LOGE(TAG, "I2S slot latch ambiguous; using fallback DMA slot %u",
                             APP_I2S_FALLBACK_DMA_SLOT);
                }
                active_slot_latched = true;
                memset(fir_hist, 0, sizeof(fir_hist));
                fir_pos = 0;
                decim_phase = 0;
                dc_acc = 0;
                ESP_LOGI(TAG, "I2S input locked to DMA slot %u", active_slot);
            }
        }

        unsigned selected_nonzero = 0;
        for (size_t i = 0; i < input_frames; i++) {
            int32_t pcm = unpack_pcm16(raw, i, active_slot);
            selected_nonzero += pcm != 0;
            fir_hist[fir_pos] = pcm * (1 << APP_I2S_PCM_GAIN_BITS);
            fir_pos = (fir_pos + 1) % 15;
            decim_phase ^= 1U;
            if (decim_phase != 0 || out_count >= sizeof(buf) / sizeof(buf[0])) continue;

            int64_t acc = 0;
            unsigned p = fir_pos;
            for (unsigned tap = 0; tap < 15; tap++) {
                acc += (int64_t)fir_hist[p] * s_decim_fir_q15[tap];
                p = (p + 1) % 15;
            }
            int32_t val = (int32_t)(acc >> 15);
            dc_acc += val - (dc_acc >> APP_I2S_HPF_SHIFT);
            val -= dc_acc >> APP_I2S_HPF_SHIFT;
            if (total_input_frames + i < STARTUP_DISCARD_FRAMES) continue;
            buf[out_count++] = val > 32767 ? 32767 : val < -32768 ? -32768 : (int16_t)val;
        }
        total_input_frames += input_frames;
        if (out_count > 0) xRingbufferSend(s_ringbuf, buf, out_count * sizeof(int16_t), 0);
        if (!active_slot_latched) {
            consecutive_zero_frames = 0;
        } else if (selected_nonzero != 0) {
            consecutive_zero_frames = 0;
        } else if ((consecutive_zero_frames += input_frames) >= APP_I2S_SAMPLE_RATE_HZ * 2) {
            ESP_LOGE(TAG, "I2S payload stayed zero in latched DMA slot %u for 2 seconds", active_slot);
            consecutive_zero_frames = 0;
        }
    }

    s_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t audio_capture_init(void)
{
    s_ringbuf = xRingbufferCreateWithCaps(APP_RINGBUF_BYTES,
                                          RINGBUF_TYPE_BYTEBUF,
                                          MALLOC_CAP_SPIRAM);
    if (!s_ringbuf) {
        ESP_LOGE(TAG, "ringbuffer alloc failed");
        return ESP_ERR_NO_MEM;
    }

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    chan_cfg.dma_frame_num = APP_I2S_DMA_FRAMES;
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, NULL, &s_rx_chan));

    /* ZTS6672 uses Philips I2S with a 24-bit payload in a 32-bit slot. */
    i2s_std_config_t std_cfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(APP_I2S_SAMPLE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                         I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = APP_GPIO_I2S_BCLK,
            .ws   = APP_GPIO_I2S_WS,
            .dout = I2S_GPIO_UNUSED,
            .din  = APP_GPIO_I2S_DIN,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
    std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    std_cfg.slot_cfg.ws_width = APP_I2S_SLOT_BITS;
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(s_rx_chan, &std_cfg));
    const i2s_event_callbacks_t callbacks = {
        .on_recv_q_ovf = on_rx_queue_overflow,
    };
    ESP_ERROR_CHECK(i2s_channel_register_event_callback(s_rx_chan, &callbacks, NULL));
    ESP_ERROR_CHECK(gpio_pulldown_dis(APP_GPIO_I2S_DIN));
    ESP_ERROR_CHECK(gpio_pullup_dis(APP_GPIO_I2S_DIN));

    ESP_LOGI(TAG, "ZTS6672 I2S1 init: input=%dHz output=%dHz slot=%d stereo+latch bclk=%d ws=%d din=%d gain=%dx",
             APP_I2S_SAMPLE_RATE_HZ, APP_SAMPLE_RATE_HZ, APP_I2S_SLOT_BITS,
             APP_GPIO_I2S_BCLK, APP_GPIO_I2S_WS, APP_GPIO_I2S_DIN,
             1 << APP_I2S_PCM_GAIN_BITS);

    return ESP_OK;
}

esp_err_t audio_capture_start(void)
{
    if (!s_rx_chan || s_task) return ESP_ERR_INVALID_STATE;
    s_rx_queue_overflows = 0;
    s_start_result = ESP_ERR_INVALID_STATE;
    s_start_waiter = xTaskGetCurrentTaskHandle();
    s_running = true;
    BaseType_t ret = xTaskCreatePinnedToCore(capture_task, "audio_cap",
                                             4096, NULL,
                                             APP_TASK_PRIO_CAPTURE,
                                             &s_task,
                                             APP_CORE_AUDIO);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        s_running = false;
        s_start_waiter = NULL;
        return ESP_FAIL;
    }
    if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000)) == 0) {
        ESP_LOGE(TAG, "capture task did not enable I2S within 1000ms");
        s_running = false;
        s_start_waiter = NULL;
        return ESP_ERR_TIMEOUT;
    }
    s_start_waiter = NULL;
    if (s_start_result != ESP_OK) {
        ESP_LOGE(TAG, "I2S enable failed: %s", esp_err_to_name(s_start_result));
        return s_start_result;
    }
    ESP_LOGI(TAG, "capture started on core %d", APP_CORE_AUDIO);
    return ESP_OK;
}

void audio_capture_stop(void)
{
    s_running = false;
    if (s_task) {
        vTaskDelay(pdMS_TO_TICKS(300));
        s_task = NULL;
    }
    if (s_rx_chan) {
        i2s_channel_disable(s_rx_chan);
        i2s_del_channel(s_rx_chan);
        s_rx_chan = NULL;
    }
    if (s_ringbuf) {
        vRingbufferDeleteWithCaps(s_ringbuf);
        s_ringbuf = NULL;
    }
}

RingbufHandle_t audio_capture_get_ringbuf(void)
{
    return s_ringbuf;
}

uint32_t audio_capture_get_rx_queue_overflows(void)
{
    return s_rx_queue_overflows;
}
