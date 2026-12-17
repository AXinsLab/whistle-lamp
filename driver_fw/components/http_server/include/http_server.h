#pragma once
// ============================================================
// http_server —— 共享 HTTP server 生命周期（spec §9）
// 控灯 Web(ctrl_web) 与录音 WS(recorder_ws) 注册在同一 server 上。
// ============================================================
#include "esp_err.h"
#include "esp_http_server.h"

/** 启动共享 HTTP server（端口 APP_HTTP_PORT, Core1, 支持通配/WS）。幂等。 */
esp_err_t http_server_start(void);

/** 返回 server 句柄（未启动返回 NULL）。 */
httpd_handle_t http_server_handle(void);

/** 停止 server。 */
void http_server_stop(void);
