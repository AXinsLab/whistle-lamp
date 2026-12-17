#include "web_debug.h"
#include "app_config.h"
#include "audio_capture.h"
#include "whistle_detect.h"
#include "whistle_model.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_log_write.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "web_debug";

typedef struct {
    uint32_t seq;
    char text[APP_WEB_LOG_LINE_BYTES];
} web_log_line_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static web_log_line_t s_lines[APP_WEB_LOG_LINES];
static size_t s_oldest;
static size_t s_count;
static uint32_t s_next_seq = 1;
static vprintf_like_t s_uart_vprintf;
static bool s_initialized;

static void sanitize_log_line(char *text)
{
    char *read = text;
    char *write = text;
    while (*read) {
        if ((unsigned char)*read == 0x1b && read[1] == '[') {
            read += 2;
            while (*read && !(*read >= '@' && *read <= '~')) ++read;
            if (*read) ++read;
            continue;
        }
        if (*read == '\r' || *read == '\n') {
            *write++ = ' ';
            ++read;
            continue;
        }
        if ((unsigned char)*read >= 0x20 || *read == '\t') *write++ = *read;
        ++read;
    }
    while (write > text && (write[-1] == ' ' || write[-1] == '\t')) --write;
    *write = '\0';
}

static void store_line(const char *text)
{
    if (!text || text[0] == '\0') return;

    portENTER_CRITICAL(&s_lock);
    size_t index;
    if (s_count < APP_WEB_LOG_LINES) {
        index = (s_oldest + s_count) % APP_WEB_LOG_LINES;
        ++s_count;
    } else {
        index = s_oldest;
        s_oldest = (s_oldest + 1U) % APP_WEB_LOG_LINES;
    }
    s_lines[index].seq = s_next_seq++;
    strlcpy(s_lines[index].text, text, sizeof(s_lines[index].text));
    portEXIT_CRITICAL(&s_lock);
}

static int mirror_vprintf(const char *format, va_list args)
{
    va_list uart_args;
    va_list copy_args;
    va_copy(uart_args, args);
    va_copy(copy_args, args);

    const int result = s_uart_vprintf ? s_uart_vprintf(format, uart_args) : 0;
    va_end(uart_args);

    char line[APP_WEB_LOG_LINE_BYTES];
    vsnprintf(line, sizeof(line), format, copy_args);
    va_end(copy_args);
    sanitize_log_line(line);
    // DEBUG_FEATURE_LOG 可达约 62.5 行/秒：继续输出串口，但不让它占满 Web FIFO，
    // 也避免在 Core 0 音频热路径额外进入共享临界区。
    if (strstr(line, " feat:") != NULL) return result;
    store_line(line);
    return result;
}

static size_t copy_logs(uint32_t after_seq, web_log_line_t *out, size_t capacity,
                        uint32_t *latest_seq)
{
    size_t copied = 0;
    portENTER_CRITICAL(&s_lock);
    if (latest_seq) *latest_seq = s_next_seq - 1U;

    size_t first = 0;
    if (after_seq == 0 && s_count > capacity) first = s_count - capacity;
    for (size_t logical = first; logical < s_count && copied < capacity; ++logical) {
        const size_t index = (s_oldest + logical) % APP_WEB_LOG_LINES;
        if (after_seq != 0 && s_lines[index].seq <= after_seq) continue;
        out[copied++] = s_lines[index];
    }
    portEXIT_CRITICAL(&s_lock);
    return copied;
}

static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
        case ESP_RST_POWERON: return "power_on";
        case ESP_RST_EXT: return "external";
        case ESP_RST_SW: return "software";
        case ESP_RST_PANIC: return "panic";
        case ESP_RST_INT_WDT: return "interrupt_wdt";
        case ESP_RST_TASK_WDT: return "task_wdt";
        case ESP_RST_WDT: return "watchdog";
        case ESP_RST_DEEPSLEEP: return "deep_sleep";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_SDIO: return "sdio";
        case ESP_RST_USB: return "usb";
        case ESP_RST_JTAG: return "jtag";
        case ESP_RST_EFUSE: return "efuse";
        case ESP_RST_PWR_GLITCH: return "power_glitch";
        case ESP_RST_CPU_LOCKUP: return "cpu_lockup";
        case ESP_RST_UNKNOWN:
        default: return "unknown";
    }
}

static esp_err_t debug_handler(httpd_req_t *req)
{
    uint32_t after_seq = 0;
    char query[64];
    char value[16];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "since", value, sizeof(value)) == ESP_OK) {
        after_seq = (uint32_t)strtoul(value, NULL, 10);
    }

    web_log_line_t *snapshot = calloc(APP_WEB_LOG_API_LINES, sizeof(*snapshot));
    if (!snapshot) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    uint32_t latest_seq = 0;
    const size_t count = copy_logs(after_seq, snapshot, APP_WEB_LOG_API_LINES, &latest_seq);
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        free(snapshot);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON *logs = cJSON_AddArrayToObject(root, "logs");
    if (!logs) {
        cJSON_Delete(root);
        free(snapshot);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    cJSON_AddNumberToObject(root, "uptime_ms", (double)(esp_timer_get_time() / 1000));
    cJSON_AddNumberToObject(root, "free_heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "min_free_heap",
                            heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(root, "audio_rx_queue_overflows",
                            audio_capture_get_rx_queue_overflows());
    const esp_reset_reason_t reset_reason = esp_reset_reason();
    cJSON_AddNumberToObject(root, "reset_reason", reset_reason);
    cJSON_AddStringToObject(root, "reset_reason_name", reset_reason_name(reset_reason));
    cJSON_AddNumberToObject(root, "latest_seq", latest_seq);

    whistle_detect_diag_t diag;
    whistle_detect_get_diag(&diag);
    cJSON *whistle = cJSON_AddObjectToObject(root, "whistle");
    if (whistle) {
        cJSON_AddStringToObject(whistle, "state", whistle_detect_state_name(diag.state));
        cJSON_AddNumberToObject(whistle, "frame_count", (double)diag.frame_count);
        cJSON_AddNumberToObject(whistle, "vad_frame_count", (double)diag.vad_frame_count);
        cJSON_AddNumberToObject(whistle, "pure_frame_count", (double)diag.pure_frame_count);
        cJSON_AddNumberToObject(whistle, "vad_segment_count", diag.vad_segment_count);
        cJSON_AddNumberToObject(whistle, "last_vad_frame_count", diag.last_vad_frame_count);
        cJSON_AddNumberToObject(whistle, "last_vad_pure_frame_count",
                               diag.last_vad_pure_frame_count);
        cJSON_AddNumberToObject(whistle, "gesture_count", diag.gesture_count);
        cJSON_AddNumberToObject(whistle, "inference_count", diag.inference_count);
        cJSON_AddNumberToObject(whistle, "command_count", diag.command_count);
        cJSON_AddNumberToObject(whistle, "reject_count", diag.reject_count);
        cJSON_AddNumberToObject(whistle, "low_confidence_count", diag.low_confidence_count);
        cJSON_AddNumberToObject(whistle, "disabled_count", diag.disabled_count);
        cJSON_AddNumberToObject(whistle, "debounce_count", diag.debounce_count);
        cJSON_AddNumberToObject(whistle, "post_failure_count", diag.post_failure_count);
        cJSON_AddNumberToObject(whistle, "last_frame_ms", diag.last_frame_ms);
        cJSON_AddNumberToObject(whistle, "last_pure_ms", diag.last_pure_ms);
        cJSON_AddNumberToObject(whistle, "last_inference_ms", diag.last_inference_ms);
        cJSON_AddNumberToObject(whistle, "last_command_ms", diag.last_command_ms);
        cJSON_AddBoolToObject(whistle, "vad_active", diag.vad_active);
        cJSON_AddBoolToObject(whistle, "pure_active", diag.pure_active);
        cJSON_AddBoolToObject(whistle, "vad_segment_active", diag.vad_segment_active);
        cJSON_AddNumberToObject(whistle, "f0_hz", diag.last_f0_hz);
        cJSON_AddNumberToObject(whistle, "f0_conf", diag.last_f0_conf);
        cJSON_AddNumberToObject(whistle, "flatness", diag.last_flatness);
        cJSON_AddNumberToObject(whistle, "energy", diag.last_energy);
        cJSON_AddNumberToObject(whistle, "last_vad_max_energy", diag.last_vad_max_energy);
        cJSON_AddNumberToObject(whistle, "last_vad_max_f0_conf", diag.last_vad_max_f0_conf);
        cJSON_AddNumberToObject(whistle, "last_vad_min_flatness", diag.last_vad_min_flatness);
        cJSON_AddNumberToObject(whistle, "last_class_id", diag.last_inference_cmd_id);
        cJSON_AddStringToObject(whistle, "last_class",
                               whistle_model_class_name(diag.last_inference_cmd_id));
        cJSON_AddNumberToObject(whistle, "last_confidence",
                               diag.last_inference_confidence);
    }

    for (size_t i = 0; i < count; ++i) {
        cJSON *entry = cJSON_CreateObject();
        if (!entry) break;
        cJSON_AddNumberToObject(entry, "seq", snapshot[i].seq);
        cJSON_AddStringToObject(entry, "text", snapshot[i].text);
        cJSON_AddItemToArray(logs, entry);
    }

    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    free(snapshot);
    if (!payload) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const esp_err_t err = httpd_resp_sendstr(req, payload);
    free(payload);
    return err;
}

esp_err_t web_debug_init(void)
{
    if (s_initialized) return ESP_OK;
    s_initialized = true;
    s_uart_vprintf = esp_log_set_vprintf(mirror_vprintf);
    ESP_LOGI(TAG, "volatile Web log mirror ready (%d x %d bytes)",
             APP_WEB_LOG_LINES, APP_WEB_LOG_LINE_BYTES);
    return ESP_OK;
}

esp_err_t web_debug_register(httpd_handle_t server)
{
    if (!server) return ESP_ERR_INVALID_ARG;
    const httpd_uri_t uri = {
        .uri = "/api/debug*",
        .method = HTTP_GET,
        .handler = debug_handler,
    };
    return httpd_register_uri_handler(server, &uri);
}
