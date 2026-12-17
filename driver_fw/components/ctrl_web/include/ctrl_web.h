#pragma once
// ============================================================
// ctrl_web —— 内嵌控灯/录音/监测 Web（REQ-WEB-001，运行在 S3 上）
// 在 P1 已有的 esp_http_server 上注册 REST 端点，命令转 lamp_control_post(source=2)。
// 浏览器承担 WAV、波形和 60 秒曲线缓存，ESP32 只提供最新状态与 PCM。
// ============================================================
#include "esp_err.h"
#include "esp_http_server.h"
#include "lamp_control.h"
#include <stdbool.h>
#include <stddef.h>

/**
 * 在已有的 httpd server 上注册控灯端点：
 *   GET  /            → 内嵌 Gzip 控灯 UI（P5.2）
 *   GET  /api/state   → {"on":bool,"brightness":0..100,"color_temp_k":K}
 *   GET  /api/temperature → 双路 NTC 最近值与有效状态
 *   POST /api/cmd     → body {"cmd":"...","param":N} → lamp_control_post(source=2)
 *   POST /api/whistle → body {"enabled":bool}，录音占用时返回 409
 *   POST /api/record  → {"enter":bool} 进/出录音模式（P5.6，需先 set_record_handler）
 * server 由调用方（http_server 组件）创建并持有。
 */
esp_err_t ctrl_web_register(httpd_handle_t server);

/**
 * 注册录音模式进/出回调（P5.6 由 app_main/recorder 侧提供）。
 * 未注册时 POST /api/record 返回 503。
 */
typedef esp_err_t (*ctrl_web_record_fn_t)(bool enter);
void ctrl_web_set_record_handler(ctrl_web_record_fn_t fn);

/**
 * 注册 OTA 触发回调（P5.5 由 app_main 提供，内部应起任务异步执行 + 重启）。
 * 未注册时 POST /api/ota 返回 503。
 */
typedef esp_err_t (*ctrl_web_ota_fn_t)(const char *url);
void ctrl_web_set_ota_handler(ctrl_web_ota_fn_t fn);

/**
 * 纯函数：解析 POST /api/cmd 的 JSON body → lamp_event_t（source=2 web）。
 * 抽出便于 Host/QEMU 单测（不依赖 httpd）。
 * 返回 true 表示解析出合法命令，evt_out 被填充；false 表示非法/未知命令。
 */
bool ctrl_web_parse_cmd(const char *json, size_t len, lamp_event_t *evt_out);

/** 纯函数：解析口哨控制开关 body，必须包含 boolean `enabled`。 */
bool ctrl_web_parse_whistle_enabled(const char *json, size_t len, bool *enabled_out);
