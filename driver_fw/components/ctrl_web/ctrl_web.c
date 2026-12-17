#include "ctrl_web.h"
#include "app_config.h"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ntc_monitor.h"
#include "recorder_ws.h"
#include <string.h>
#include <stdlib.h>

static const char *TAG = "ctrl_web";

/* 内嵌的 Gzip 控灯 UI（CMakeLists target_add_binary_data 生成符号）*/
extern const uint8_t index_html_gz_start[] asm("_binary_index_html_gz_start");
extern const uint8_t index_html_gz_end[]   asm("_binary_index_html_gz_end");

/* 录音模式进/出回调（P5.6 注册），默认 NULL */
static ctrl_web_record_fn_t s_record_fn = NULL;
/* OTA 触发回调（P5.5 注册），默认 NULL */
static ctrl_web_ota_fn_t    s_ota_fn    = NULL;

void ctrl_web_set_record_handler(ctrl_web_record_fn_t fn)
{
    s_record_fn = fn;
}

void ctrl_web_set_ota_handler(ctrl_web_ota_fn_t fn)
{
    s_ota_fn = fn;
}

/* ---- cmd 字符串 → lamp_command_t 映射表（绝不写死散落，集中于此）---- */
typedef struct {
    const char    *name;
    lamp_command_t cmd;
} cmd_map_t;

static const cmd_map_t CMD_MAP[] = {
    { "on",               LAMP_CMD_TURN_ON          },
    { "off",              LAMP_CMD_TURN_OFF         },
    { "brightness_up",    LAMP_CMD_BRIGHTNESS_UP    },
    { "brightness_down",  LAMP_CMD_BRIGHTNESS_DOWN  },
    { "brightness_set",   LAMP_CMD_SET_ABSOLUTE     },  // param=0..100
    { "warmer",           LAMP_CMD_TEMP_WARMER      },
    { "cooler",           LAMP_CMD_TEMP_COOLER      },
    { "temp_set",         LAMP_CMD_SET_COLOR_TEMP   },  // param=Kelvin
    { "temp_warmer_cont", LAMP_CMD_TEMP_WARMER_CONT },
    { "temp_cooler_cont", LAMP_CMD_TEMP_COOLER_CONT },
    { "temp_stop",        LAMP_CMD_TEMP_STOP        },
};

/* ---- 纯函数：解析 /api/cmd body（可单测）---- */
bool ctrl_web_parse_cmd(const char *json, size_t len, lamp_event_t *evt_out)
{
    if (!json || !evt_out || len == 0) return false;

    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) return false;

    bool ok = false;
    const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(root, "cmd");
    if (cJSON_IsString(cmd) && cmd->valuestring) {
        for (size_t i = 0; i < sizeof(CMD_MAP) / sizeof(CMD_MAP[0]); i++) {
            if (strcmp(cmd->valuestring, CMD_MAP[i].name) == 0) {
                const cJSON *param = cJSON_GetObjectItemCaseSensitive(root, "param");
                int p = cJSON_IsNumber(param) ? param->valueint : 0;
                evt_out->cmd          = CMD_MAP[i].cmd;
                evt_out->param        = (int16_t)p;
                evt_out->timestamp_ms = 0;   // 调用方填 esp_timer
                evt_out->source       = 2;   // 2 = web
                ok = true;
                break;
            }
        }
    }
    cJSON_Delete(root);
    return ok;
}

bool ctrl_web_parse_whistle_enabled(const char *json, size_t len, bool *enabled_out)
{
    if (!json || !enabled_out || len == 0) return false;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) return false;
    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(root, "enabled");
    const bool ok = cJSON_IsBool(enabled);
    if (ok) *enabled_out = cJSON_IsTrue(enabled);
    cJSON_Delete(root);
    return ok;
}

/* ---- 读取请求 body 到堆缓冲（调用方 free）---- */
static char *recv_body(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 1024) return NULL;
    char *buf = calloc(1, req->content_len + 1);
    if (!buf) return NULL;
    int off = 0;
    while (off < req->content_len) {
        int r = httpd_req_recv(req, buf + off, req->content_len - off);
        if (r <= 0) { free(buf); return NULL; }
        off += r;
    }
    buf[off] = '\0';
    return buf;
}

/* ---- GET / → 内嵌 Gzip 控灯 UI ---- */
static esp_err_t root_handler(httpd_req_t *req)
{
    const size_t len = index_html_gz_end - index_html_gz_start;
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    // OTA 后必须重新验证资源，避免浏览器继续使用旧版 UI。
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, (const char *)index_html_gz_start, len);
}

/* ---- GET /api/state ---- */
static esp_err_t state_handler(httpd_req_t *req)
{
    uint8_t  br = 0;
    uint16_t k  = 0;
    lamp_control_get_state(&br, &k);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "on", lamp_control_is_on());
    cJSON_AddNumberToObject(root, "brightness", br);
    cJSON_AddNumberToObject(root, "color_temp_k", k);
    cJSON_AddBoolToObject(root, "recording_active", recorder_ws_is_active());
    cJSON_AddBoolToObject(root, "whistle_enabled", recorder_ws_whistle_enabled());
    cJSON_AddBoolToObject(root, "whistle_available", recorder_ws_whistle_available());
    cJSON_AddBoolToObject(root, "whistle_effective", recorder_ws_whistle_should_process());
    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!payload) { httpd_resp_send_500(req); return ESP_ERR_NO_MEM; }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, payload);
    free(payload);
    return err;
}

static void add_temperature(cJSON *root, const char *name, float temperature_c,
                            uint16_t voltage_mv, ntc_status_t status)
{
    cJSON *channel = cJSON_AddObjectToObject(root, name);
    cJSON_AddBoolToObject(channel, "valid", status == NTC_STATUS_OK);
    if (status == NTC_STATUS_OK) cJSON_AddNumberToObject(channel, "c", temperature_c);
    else cJSON_AddNullToObject(channel, "c");
    cJSON_AddNumberToObject(channel, "mv", voltage_mv);
    cJSON_AddStringToObject(channel, "status", ntc_status_name(status));
}

/* ---- GET /api/temperature：只返回最近值，60s FIFO 由浏览器持有 ---- */
static esp_err_t temperature_handler(httpd_req_t *req)
{
    ntc_sample_t sample;
    ntc_monitor_get_latest(&sample);

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddNumberToObject(root, "sample_ms", sample.sample_ms);
    add_temperature(root, "cool", sample.cool_c, sample.cool_mv, sample.cool_status);
    add_temperature(root, "warm", sample.warm_c, sample.warm_mv, sample.warm_status);

    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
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

/* ---- POST /api/cmd ---- */
static esp_err_t cmd_handler(httpd_req_t *req)
{
    char *body = recv_body(req);
    if (!body) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad body"); return ESP_FAIL; }

    lamp_event_t evt;
    bool ok = ctrl_web_parse_cmd(body, strlen(body), &evt);
    free(body);
    if (!ok) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad cmd"); return ESP_FAIL; }

    evt.timestamp_ms = (uint32_t)(esp_timer_get_time() / 1000);
    lamp_control_post(&evt);
    ESP_LOGI(TAG, "web cmd %s param=%d", lamp_cmd_name(evt.cmd), evt.param);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

/* ---- POST /api/whistle  {"enabled":true|false} ---- */
static esp_err_t whistle_handler(httpd_req_t *req)
{
    char *body = recv_body(req);
    bool enabled = false;
    if (!body || !ctrl_web_parse_whistle_enabled(body, strlen(body), &enabled)) {
        free(body);
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"err\":\"enabled must be boolean\"}");
    }
    free(body);

    const esp_err_t err = recorder_ws_set_whistle_enabled(enabled);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (err == ESP_ERR_INVALID_STATE) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"err\":\"recorder active\"}");
    }
    if (err != ESP_OK) {
        httpd_resp_send_500(req);
        return err;
    }
    return httpd_resp_sendstr(req, enabled ?
                              "{\"ok\":true,\"enabled\":true}" :
                              "{\"ok\":true,\"enabled\":false}");
}

/* ---- POST /api/record  {"enter":true|false} ---- */
static esp_err_t record_handler(httpd_req_t *req)
{
    if (!s_record_fn) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"err\":\"record handler not set\"}");
        return ESP_FAIL;
    }
    char *body = recv_body(req);
    bool enter = true;   // 默认进入录音模式
    if (body) {
        cJSON *root = cJSON_ParseWithLength(body, strlen(body));
        if (root) {
            const cJSON *e = cJSON_GetObjectItemCaseSensitive(root, "enter");
            if (cJSON_IsBool(e)) enter = cJSON_IsTrue(e);
            cJSON_Delete(root);
        }
        free(body);
    }
    esp_err_t err = s_record_fn(enter);
    ESP_LOGI(TAG, "web record enter=%d -> %s", enter, esp_err_to_name(err));

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, err == ESP_OK ? "{\"ok\":true}" : "{\"ok\":false}");
}

/* ---- POST /api/ota  {"url":"http(s)://.../firmware.bin"} ---- */
static esp_err_t ota_handler(httpd_req_t *req)
{
    if (!s_ota_fn) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"err\":\"ota handler not set\"}");
        return ESP_FAIL;
    }
    char *body = recv_body(req);
    if (!body) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad body"); return ESP_FAIL; }

    char url[256] = {0};
    cJSON *root = cJSON_ParseWithLength(body, strlen(body));
    free(body);
    if (root) {
        const cJSON *u = cJSON_GetObjectItemCaseSensitive(root, "url");
        if (cJSON_IsString(u) && u->valuestring) strlcpy(url, u->valuestring, sizeof(url));
        cJSON_Delete(root);
    }
    if (url[0] == '\0') { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing url"); return ESP_FAIL; }

    esp_err_t err = s_ota_fn(url);   // 应起任务异步执行并最终重启
    // URL 可能带临时令牌；Web 日志只保留结果，不回显 URL。
    ESP_LOGW(TAG, "web OTA trigger -> %s", esp_err_to_name(err));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, err == ESP_OK ?
        "{\"ok\":true,\"msg\":\"OTA started; device will reboot\"}" :
        "{\"ok\":false}");
}

/* ---- 注册 ---- */
esp_err_t ctrl_web_register(httpd_handle_t server)
{
    if (!server) return ESP_ERR_INVALID_ARG;

    const httpd_uri_t uris[] = {
        { .uri = "/",           .method = HTTP_GET,  .handler = root_handler   },
        { .uri = "/api/state",  .method = HTTP_GET,  .handler = state_handler  },
        { .uri = "/api/temperature", .method = HTTP_GET, .handler = temperature_handler },
        { .uri = "/api/cmd",    .method = HTTP_POST, .handler = cmd_handler    },
        { .uri = "/api/whistle", .method = HTTP_POST, .handler = whistle_handler },
        { .uri = "/api/record", .method = HTTP_POST, .handler = record_handler },
        { .uri = "/api/ota",    .method = HTTP_POST, .handler = ota_handler    },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "register %s failed: %s", uris[i].uri, esp_err_to_name(err));
            return err;
        }
    }
    ESP_LOGI(TAG, "ctrl_web endpoints registered");
    return ESP_OK;
}
