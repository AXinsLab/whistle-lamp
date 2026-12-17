#pragma once
// ============================================================
// wifi_prov —— WiFi 凭据存取（NVS, 带 version S10）+ SoftAP captive portal 配网
// 纯状态转移逻辑见 prov_state.h（已单测）。本文件负责副作用（NVS/SoftAP/DNS/HTTP）。
// spec §9.1：无凭据→配网；连不上→回退 SoftAP。
// ============================================================
#include "esp_err.h"
#include "prov_state.h"
#include <stddef.h>
#include <stdbool.h>

/** NVS 是否存有有效（version 匹配）的 WiFi 凭据。 */
bool wifi_prov_has_creds(void);

/** 读取 NVS 凭据。返回 ESP_OK 且填充 ssid/pass；无凭据返回 ESP_ERR_NVS_NOT_FOUND。 */
esp_err_t wifi_prov_creds_load(char *ssid, size_t ssid_sz, char *pass, size_t pass_sz);

/** 写入 NVS 凭据（带 version）。 */
esp_err_t wifi_prov_creds_save(const char *ssid, const char *pass);

/** 清除 NVS 凭据（强制下次重新配网）。 */
esp_err_t wifi_prov_creds_erase(void);

/**
 * 启动 SoftAP + captive portal，阻塞直到用户在配网页提交凭据（已存入 NVS）。
 * 假定 nvs/esp_netif/event_loop 已初始化（由 net_wifi 统一初始化）。
 * 返回 ESP_OK 后调用方应 esp_restart() 以干净的 STA 模式重启。
 */
esp_err_t wifi_prov_run_portal(void);
