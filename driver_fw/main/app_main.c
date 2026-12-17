#include "esp_log.h"
#include "esp_system.h"
#include "app_config.h"
#include "audio_capture.h"
#include "audio_source.h"
#include "net_wifi.h"
#include "recorder_ws.h"
#include "http_server.h"
#include "ctrl_web.h"
#include "ota_update.h"
#include "dsp_pipeline.h"
#include "whistle_detect.h"
#include "whistle_model.h"
#include "lamp_control.h"
#include "ntc_monitor.h"
#include "web_debug.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include <string.h>

static const char *TAG = "main";

// NVS 初始化（灯状态持久化、WiFi 凭据、PHY 校准都依赖它）。幂等，最早调用。
static void nvs_init_once(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

// ── OTA 触发（Web POST /api/ota → 这里起任务异步下载 + 重启）─────────────
static char s_ota_url[256];
static void ota_task(void *arg)
{
    (void)arg;
    if (ota_update_start(s_ota_url) == ESP_OK) {
        ESP_LOGI(TAG, "OTA ok, rebooting into new firmware for self-test");
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
    }
    vTaskDelete(NULL);   // 失败：不重启，继续跑旧固件（不变砖）
}
static esp_err_t ota_trigger(const char *url)
{
    strlcpy(s_ota_url, url, sizeof(s_ota_url));
    return (xTaskCreatePinnedToCore(ota_task, "ota", 8192, NULL, 5, NULL,
                                    APP_CORE_NET) == pdPASS) ? ESP_OK : ESP_FAIL;
}

// ── 录音模式运行时进/出（Web POST /api/record，P5.6 控制器触发待硬件）──────
static esp_err_t record_trigger(bool enter)
{
    /* 保留旧 REST API 的兼容应答，但不再让无会话身份的 HTTP 请求改变
     * PCM 所有权。实际 WebSocket START/STOP/析构负责完整生命周期。 */
    ESP_LOGI(TAG, "录音接口兼容通知: %s", enter ? "准备" : "结束");
    return ESP_OK;
}

// ── P4 MODE_NORMAL: audio → dsp_pipeline → whistle_detect → lamp_control ─────
static void whistle_feature_cb(const frame_features_t *f, void *ctx)
{
    (void)ctx;
#if DEBUG_FEATURE_LOG
    // MODE_NORMAL 下也支持帧级特征打印，调试用。只在有声(VAD)时打，避免静音刷屏。
    if (f->vad_active) {
        ESP_LOGI("feat", "F0=%6.1fHz conf=%5.1f harm=%.2f cen=%6.1f e=%.4f zcr=%.2f flat=%.3f d=%+.1f",
                 f->f0_hz, f->f0_conf, f->harmonic_ratio, f->spectral_centroid_hz,
                 f->energy, f->zcr, f->spectral_flatness, f->f0_delta);
    }
#endif
    whistle_detect_feed(f);
}

static void whistle_task(void *arg)
{
    (void)arg;
    audio_source_t *src = audio_source_i2s(audio_capture_get_ringbuf());
    static int16_t buf[APP_HOP_LEN * 2];
    bool was_processing = false;
    while (1) {
        /* recorder_ws 与识别任务共享同一个非广播 ringbuffer。录音期间必须由
         * WS 独占消费，否则高优先级识别任务会先取走全部 PCM，Web 端无波形。 */
        if (recorder_ws_is_active()) {
            was_processing = false;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        size_t n = src->read(src, buf, APP_HOP_LEN * 2);
        if (!n) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        /* 关闭口哨控制时仍排空 PCM，保持 I2S/录音随时可用，但跳过 DSP、
         * FFT 和模型以降低 Core 0 负载。录音结束或重新开启后清除旧状态。 */
        if (!recorder_ws_whistle_should_process()) {
            was_processing = false;
            continue;
        }
        if (!was_processing) {
            dsp_pipeline_reset();
            whistle_detect_reset();
            was_processing = true;
        }
        dsp_pipeline_feed(buf, n, whistle_feature_cb, NULL);
    }
}

static void run_normal_mode(void)
{
    const bool ota_pending = ota_update_pending_verify();
    bool web_ready = false;
    bool ntc_ready = false;

    ESP_LOGI(TAG, "=== NORMAL mode (口哨控制) ===");
    ESP_ERROR_CHECK(lamp_control_init());
    ESP_ERROR_CHECK(whistle_model_init());
    ESP_ERROR_CHECK(whistle_detect_init());
    ESP_ERROR_CHECK(dsp_pipeline_init());
    ESP_ERROR_CHECK(audio_capture_init());
    ESP_ERROR_CHECK(audio_capture_start());
    xTaskCreatePinnedToCore(whistle_task, "whistle_det", 8192, NULL,
                            APP_TASK_PRIO_CAPTURE - 1, NULL, APP_CORE_AUDIO);

    // REQ-NTC-001：Core 1 低优先级只读监测；故障不影响灯和口哨主链路。
    const esp_err_t ntc_err = ntc_monitor_init();
    if (ntc_err == ESP_OK) ntc_ready = true;
    else ESP_LOGE(TAG, "NTC monitor unavailable: %s", esp_err_to_name(ntc_err));

    // 网络 + 嵌入式控灯 Web（spec §9，默认开）。固定 WiFi 失败时保留本地口哨控制。
    if (net_wifi_connect() == ESP_OK && http_server_start() == ESP_OK) {
        httpd_handle_t srv = http_server_handle();
        ctrl_web_set_ota_handler(ota_trigger);
        ctrl_web_set_record_handler(record_trigger);
        ESP_ERROR_CHECK(ctrl_web_register(srv));
        ESP_ERROR_CHECK(recorder_ws_register(srv, audio_capture_get_ringbuf()));
        ESP_ERROR_CHECK(web_debug_register(srv));
        web_ready = true;
        ESP_LOGI(TAG, "控灯 Web: http://%s/  (录音 WS: ws://%s%s)",
                 net_wifi_ip_str(), net_wifi_ip_str(), APP_WS_URI);
    } else {
        ESP_LOGW(TAG, "WiFi/Web 未就绪，口哨控制仍可用");
    }

    /* OTA 固件只有在音频任务、Wi-Fi、HTTP API 和录音 WebSocket 全部启动，
     * 并稳定运行完整自检窗口后才能取消回滚。旧逻辑在联网前就标记有效，
     * 会让启动后才暴露故障的镜像永久留在启动分区。 */
    if (ota_pending) {
        if (!web_ready || !ntc_ready) {
            ota_update_rollback();
        }
        ESP_LOGI(TAG, "OTA self-test: waiting %d ms before confirmation",
                 APP_OTA_SELFTEST_MS);
        vTaskDelay(pdMS_TO_TICKS(APP_OTA_SELFTEST_MS));
        ESP_ERROR_CHECK(ota_update_mark_valid());
    }

    ESP_LOGI(TAG, "normal mode ready — ZTS6672 口哨识别 + Hi6000B 双通道灯控");
}

static void run_recording_mode(void)
{
    ESP_ERROR_CHECK(audio_capture_init());
    ESP_ERROR_CHECK(net_wifi_connect());
    ESP_ERROR_CHECK(recorder_ws_start(audio_capture_get_ringbuf()));
    ESP_ERROR_CHECK(audio_capture_start());
    ESP_LOGI(TAG, "recording mode ready — connect ws://%s%s",
             net_wifi_ip_str(), APP_WS_URI);
}

void app_main(void)
{
    ESP_LOGI(TAG, "boot mode = %d, sample_rate = %d Hz",
             (int)DEFAULT_BOOT_MODE, APP_SAMPLE_RATE_HZ);

    nvs_init_once();
    ESP_ERROR_CHECK(web_debug_init());

    switch (DEFAULT_BOOT_MODE) {
        case MODE_RECORDING:
            run_recording_mode();
            break;
        case MODE_NORMAL:
            run_normal_mode();
            break;
        case MODE_CONFIG:
            ESP_LOGI(TAG, "config mode — not yet implemented");
            break;
        default:
            ESP_LOGE(TAG, "unknown boot mode %d", (int)DEFAULT_BOOT_MODE);
            break;
    }
}
