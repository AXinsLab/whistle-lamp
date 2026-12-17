#pragma once
#include "esp_err.h"
#include "esp_netif.h"

/**
 * Initialize and connect WiFi STA using fixed local credentials or provisioning state.
 * Blocks until IP obtained or timeout (10 s). Logs IP to serial on success.
 * Returns ESP_OK when connected, ESP_ERR_TIMEOUT otherwise.
 */
esp_err_t net_wifi_connect(void);

/** Return current IPv4 address string (valid after net_wifi_connect succeeds). */
const char *net_wifi_ip_str(void);
