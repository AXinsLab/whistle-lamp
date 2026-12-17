#include "recorder_ws.h"
#include "ctrl_parse.h"
#include "app_config.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/ringbuf.h"
#include <stdlib.h>

static const char *TAG = "recorder_ws";

/* The shared PCM ring buffer has exactly one consumer. Recording/paused owns
 * it on Core 1; otherwise Core 0 either runs whistle DSP or drains PCM while
 * whistle control is disabled. */
typedef enum { STATE_IDLE, STATE_RECORDING, STATE_PAUSED } rec_state_t;

typedef struct {
    int fd;
} ws_session_ctx_t;

typedef struct {
    httpd_handle_t hd;
    int fd;
    const uint8_t *data;
    size_t len;
    TaskHandle_t waiter;
    esp_err_t result;
} ws_send_ctx_t;

static httpd_handle_t s_server = NULL;
static TaskHandle_t s_send_task = NULL;
static RingbufHandle_t s_ringbuf = NULL;
static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static int s_client_fd = -1;
static rec_state_t s_state = STATE_IDLE;
static int64_t s_last_activity_ms = 0;
static bool s_whistle_enabled = true;
static bool s_owns_server = false;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void get_session_snapshot(rec_state_t *state, int *fd)
{
    portENTER_CRITICAL(&s_state_lock);
    *state = s_state;
    *fd = s_client_fd;
    portEXIT_CRITICAL(&s_state_lock);
}

static bool touch_owner(int fd, rec_state_t next_state)
{
    const int64_t timestamp_ms = now_ms();
    bool accepted = false;
    portENTER_CRITICAL(&s_state_lock);
    if (s_client_fd == fd) {
        s_state = next_state;
        s_last_activity_ms = timestamp_ms;
        accepted = true;
    }
    portEXIT_CRITICAL(&s_state_lock);
    return accepted;
}

static void touch_activity(int fd)
{
    const int64_t timestamp_ms = now_ms();
    portENTER_CRITICAL(&s_state_lock);
    if (s_client_fd == fd && s_state != STATE_IDLE) {
        s_last_activity_ms = timestamp_ms;
    }
    portEXIT_CRITICAL(&s_state_lock);
}

static bool release_owner(int fd, bool clear_fd, const char *reason)
{
    bool released = false;
    portENTER_CRITICAL(&s_state_lock);
    if (fd < 0 || s_client_fd == fd) {
        released = s_state != STATE_IDLE || (clear_fd && s_client_fd >= 0);
        s_state = STATE_IDLE;
        s_last_activity_ms = 0;
        if (clear_fd) s_client_fd = -1;
    }
    portEXIT_CRITICAL(&s_state_lock);
    if (released) {
        ESP_LOGW(TAG, "%s; audio returned to whistle detector", reason);
    }
    return released;
}

/* Runs in the HTTP server task. The send task blocks until this callback is
 * complete, so the ring-buffer item and stack context remain valid and there
 * can be only one in-flight PCM block. */
static void ws_send_cb(void *arg)
{
    ws_send_ctx_t *ctx = (ws_send_ctx_t *)arg;
    ctx->result = ESP_FAIL;
    if (httpd_ws_get_fd_info(ctx->hd, ctx->fd) == HTTPD_WS_CLIENT_WEBSOCKET) {
        httpd_ws_frame_t frame = {
            .type = HTTPD_WS_TYPE_BINARY,
            .payload = (uint8_t *)ctx->data,
            .len = ctx->len,
            .final = true,
        };
        ctx->result = httpd_ws_send_frame_async(ctx->hd, ctx->fd, &frame);
    }
    xTaskNotifyGive(ctx->waiter);
}

static void ws_session_free(void *arg)
{
    ws_session_ctx_t *ctx = (ws_session_ctx_t *)arg;
    if (ctx) {
        release_owner(ctx->fd, true, "WS session closed");
        free(ctx);
    }
}

bool recorder_ws_expire_lease_at(int64_t timestamp_ms)
{
    int expired_fd = -1;
    bool expired = false;
    portENTER_CRITICAL(&s_state_lock);
    if (s_state != STATE_IDLE && s_last_activity_ms > 0 &&
        timestamp_ms >= s_last_activity_ms &&
        timestamp_ms - s_last_activity_ms >= APP_RECORDER_LEASE_TIMEOUT_MS) {
        expired_fd = s_client_fd;
        s_client_fd = -1;
        s_state = STATE_IDLE;
        s_last_activity_ms = 0;
        expired = true;
    }
    portEXIT_CRITICAL(&s_state_lock);

    if (expired) {
        ESP_LOGW(TAG, "recording lease expired; audio returned to whistle detector");
        if (s_server && expired_fd >= 0) {
            httpd_sess_trigger_close(s_server, expired_fd);
        }
    }
    return expired;
}

/* Paused sessions still drain and discard PCM so resuming does not replay up
 * to 64 KiB of stale audio. */
static void ws_send_task(void *arg)
{
    (void)arg;
    while (true) {
        recorder_ws_expire_lease_at(now_ms());

        rec_state_t state;
        int fd;
        get_session_snapshot(&state, &fd);
        if (state == STATE_IDLE || fd < 0) {
            vTaskDelay(pdMS_TO_TICKS(APP_RECORDER_IDLE_POLL_MS));
            continue;
        }

        size_t item_size = 0;
        void *data = xRingbufferReceive(s_ringbuf, &item_size,
                                        pdMS_TO_TICKS(APP_RECORDER_RINGBUF_WAIT_MS));
        if (!data) continue;

        if (state == STATE_RECORDING) {
            ws_send_ctx_t send = {
                .hd = s_server,
                .fd = fd,
                .data = data,
                .len = item_size,
                .waiter = xTaskGetCurrentTaskHandle(),
                .result = ESP_FAIL,
            };
            if (httpd_queue_work(s_server, ws_send_cb, &send) == ESP_OK) {
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                if (send.result == ESP_OK) {
                    touch_activity(fd);
                } else {
                    release_owner(fd, true, "WS send failed");
                }
            } else {
                release_owner(fd, true, "HTTP work queue rejected PCM block");
            }
        }
        vRingbufferReturnItem(s_ringbuf, data);
    }
}

static esp_err_t ws_handler(httpd_req_t *req)
{
    const int fd = httpd_req_to_sockfd(req);
    if (req->method == HTTP_GET) {
        bool busy;
        int owner_fd;
        const int64_t timestamp_ms = now_ms();
        portENTER_CRITICAL(&s_state_lock);
        owner_fd = s_client_fd;
        busy = s_state != STATE_IDLE && owner_fd >= 0 && owner_fd != fd;
        if (!busy) {
            s_client_fd = fd;
            s_last_activity_ms = timestamp_ms;
        }
        portEXIT_CRITICAL(&s_state_lock);
        if (busy) {
            ESP_LOGW(TAG, "rejecting WS fd=%d; recorder owned by fd=%d", fd, owner_fd);
            return ESP_ERR_INVALID_STATE;
        }

        ws_session_ctx_t *ctx = calloc(1, sizeof(*ctx));
        if (!ctx) {
            release_owner(fd, true, "WS session allocation failed");
            return ESP_ERR_NO_MEM;
        }
        ctx->fd = fd;
        req->sess_ctx = ctx;
        req->free_ctx = ws_session_free;
        ESP_LOGI(TAG, "WS client connected, fd=%d", fd);
        return ESP_OK;
    }

    httpd_ws_frame_t packet = { .type = HTTPD_WS_TYPE_TEXT };
    esp_err_t ret = httpd_ws_recv_frame(req, &packet, 0);
    if (ret != ESP_OK) return ret;
    if (packet.type == HTTPD_WS_TYPE_CLOSE) {
        release_owner(fd, true, "WS close frame");
        return ESP_OK;
    }
    if (packet.len == 0 || packet.len > 256) return ESP_ERR_INVALID_SIZE;

    uint8_t buffer[257];
    packet.payload = buffer;
    ret = httpd_ws_recv_frame(req, &packet, packet.len);
    if (ret != ESP_OK) return ret;
    buffer[packet.len] = '\0';

    const rec_cmd_t cmd = ctrl_parse((char *)buffer, packet.len);
    switch (cmd) {
        case REC_CMD_START:
            if (!touch_owner(fd, STATE_RECORDING)) return ESP_ERR_INVALID_STATE;
            ESP_LOGI(TAG, "recording START fd=%d", fd);
            break;
        case REC_CMD_PAUSE:
            if (!touch_owner(fd, STATE_PAUSED)) return ESP_ERR_INVALID_STATE;
            ESP_LOGI(TAG, "recording PAUSE fd=%d", fd);
            break;
        case REC_CMD_STOP:
            release_owner(fd, false, "recording STOP");
            break;
        case REC_CMD_HEARTBEAT:
            touch_activity(fd);
            break;
        default:
            ESP_LOGW(TAG, "unknown cmd: %.*s", (int)packet.len, buffer);
            break;
    }
    return ESP_OK;
}

static const httpd_uri_t s_ws_uri = {
    .uri = APP_WS_URI,
    .method = HTTP_GET,
    .handler = ws_handler,
    .is_websocket = true,
};

static esp_err_t register_on_server(httpd_handle_t server, RingbufHandle_t ringbuf,
                                    bool owns_server)
{
    if (!server || !ringbuf) return ESP_ERR_INVALID_ARG;
    s_server = server;
    s_ringbuf = ringbuf;
    s_owns_server = owns_server;
    release_owner(-1, true, "recorder initialized");

    ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &s_ws_uri));
    if (!s_send_task) {
        const BaseType_t ret = xTaskCreatePinnedToCore(ws_send_task, "ws_send",
                                                       4096, NULL,
                                                       APP_TASK_PRIO_WS_SEND,
                                                       &s_send_task,
                                                       APP_CORE_NET);
        if (ret != pdPASS) {
            ESP_LOGE(TAG, "send task create failed");
            return ESP_FAIL;
        }
    }
    ESP_LOGI(TAG, "WS registered at %s", APP_WS_URI);
    return ESP_OK;
}

esp_err_t recorder_ws_start(RingbufHandle_t ringbuf)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = APP_HTTP_PORT;
    config.core_id = APP_CORE_NET;
    config.lru_purge_enable = true;

    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &config));
    ESP_LOGI(TAG, "standalone HTTP server on port %d", APP_HTTP_PORT);
    return register_on_server(server, ringbuf, true);
}

esp_err_t recorder_ws_register(httpd_handle_t server, RingbufHandle_t ringbuf)
{
    return register_on_server(server, ringbuf, false);
}

void recorder_ws_set_streaming(bool on)
{
    const int64_t timestamp_ms = now_ms();
    portENTER_CRITICAL(&s_state_lock);
    s_state = on ? STATE_RECORDING : STATE_IDLE;
    s_last_activity_ms = on ? timestamp_ms : 0;
    portEXIT_CRITICAL(&s_state_lock);
    ESP_LOGI(TAG, "legacy streaming reservation %s", on ? "ON" : "OFF");
}

bool recorder_ws_is_active(void)
{
    bool active;
    portENTER_CRITICAL(&s_state_lock);
    active = s_state != STATE_IDLE;
    portEXIT_CRITICAL(&s_state_lock);
    return active;
}

esp_err_t recorder_ws_set_whistle_enabled(bool enabled)
{
    esp_err_t result = ESP_OK;
    portENTER_CRITICAL(&s_state_lock);
    if (s_state != STATE_IDLE) result = ESP_ERR_INVALID_STATE;
    else s_whistle_enabled = enabled;
    portEXIT_CRITICAL(&s_state_lock);
    if (result == ESP_OK) ESP_LOGI(TAG, "whistle control %s", enabled ? "enabled" : "disabled");
    return result;
}

bool recorder_ws_whistle_enabled(void)
{
    bool enabled;
    portENTER_CRITICAL(&s_state_lock);
    enabled = s_whistle_enabled;
    portEXIT_CRITICAL(&s_state_lock);
    return enabled;
}

bool recorder_ws_whistle_available(void)
{
    return !recorder_ws_is_active();
}

bool recorder_ws_whistle_should_process(void)
{
    bool process;
    portENTER_CRITICAL(&s_state_lock);
    process = s_whistle_enabled && s_state == STATE_IDLE;
    portEXIT_CRITICAL(&s_state_lock);
    return process;
}

void recorder_ws_stop(void)
{
    release_owner(-1, true, "recorder stopped");
    if (s_send_task) {
        vTaskDelete(s_send_task);
        s_send_task = NULL;
    }
    if (s_server && s_owns_server) httpd_stop(s_server);
    s_server = NULL;
    s_ringbuf = NULL;
    s_owns_server = false;
}
