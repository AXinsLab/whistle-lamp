#include "http_server.h"
#include "app_config.h"
#include "esp_log.h"

static const char *TAG = "http_server";
static httpd_handle_t s_server = NULL;

esp_err_t http_server_start(void)
{
    if (s_server) return ESP_OK;   // 幂等

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port      = APP_HTTP_PORT;
    cfg.core_id          = APP_CORE_NET;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 12;     // ctrl_web(7) + recorder_ws(1) + web_debug(1) + 余量
    cfg.uri_match_fn     = httpd_uri_match_wildcard;

    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        s_server = NULL;
        return err;
    }
    ESP_LOGI(TAG, "HTTP server started on port %d", APP_HTTP_PORT);
    return ESP_OK;
}

httpd_handle_t http_server_handle(void)
{
    return s_server;
}

void http_server_stop(void)
{
    if (s_server) { httpd_stop(s_server); s_server = NULL; }
}
