#include "net_wifi.h"
#include "wifi_prov.h"
#include "app_config.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include <stdbool.h>
#include <string.h>

static const char *TAG = "net_wifi";

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

static EventGroupHandle_t s_eg;
static char               s_ip_str[16] = "0.0.0.0";
static int                s_retries    = 0;

static void event_handler(void *arg, esp_event_base_t base,
                           int32_t id, void *data)
{
    (void)arg;
    if (!s_eg) return;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_retries < APP_WIFI_STA_RETRY_MAX) {
            esp_wifi_connect();
            s_retries++;
            ESP_LOGW(TAG, "retry %d/%d", s_retries, APP_WIFI_STA_RETRY_MAX);
        } else {
            xEventGroupSetBits(s_eg, WIFI_FAIL_BIT);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
        ESP_LOGI(TAG, "IP: %s", s_ip_str);
        s_retries = 0;
        xEventGroupSetBits(s_eg, WIFI_CONNECTED_BIT);
    }
}

static bool has_compiled_creds(void)
{
    return APP_WIFI_SSID[0] != '\0' && strcmp(APP_WIFI_SSID, "YOUR_WIFI_SSID") != 0;
}

/* 用给定凭据尝试 STA 连接，阻塞到拿到 IP 或超时；失败时清理 STA 资源以便安全回退 SoftAP */
static esp_err_t try_sta(const char *ssid, const char *pass)
{
    s_eg      = xEventGroupCreate();
    s_retries = 0;

    esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_instance_t wifi_inst = NULL;
    esp_event_handler_instance_t ip_inst   = NULL;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL, &wifi_inst));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, event_handler, NULL, &ip_inst));

    wifi_config_t wc = { 0 };
    strlcpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, pass, sizeof(wc.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
    // REQ-WEB-003：日志会镜像到局域网 Web，不能暴露真实 SSID。
    ESP_LOGI(TAG, "STA connecting...");

    EventBits_t bits = xEventGroupWaitBits(s_eg,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE,
        pdMS_TO_TICKS(APP_WIFI_STA_TIMEOUT_MS));

    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(TAG, "STA connected");
        return ESP_OK;
    }

    ESP_LOGW(TAG, "STA connect failed; cleaning up STA before SoftAP fallback");
    esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_inst);
    esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_inst);
    esp_wifi_stop();
    esp_wifi_deinit();
    if (sta_netif) {
        esp_netif_destroy_default_wifi(sta_netif);
    }
    vEventGroupDelete(s_eg);
    s_eg = NULL;
    return ESP_ERR_TIMEOUT;
}

esp_err_t net_wifi_connect(void)
{
    /* NVS（凭据存储 + WiFi 校准都需要）*/
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    /* 凭据来源优先级：
     * 1) NVS 中通过 SoftAP 配网页保存的凭据
     * 2) 源码中用户通过 wifi_credentials.h 配置的固定凭据（非默认占位符）
     * 3) 若均无凭据或 STA 连接失败，自动启动 SoftAP captive portal 配网（WhistleLamp-XXXXXX）
     *    同时 Core 0 本地口哨识别与控灯不受影响。 */
    char ssid[33] = {0};
    char pass[65] = {0};
    bool has_creds = false;

    if (wifi_prov_creds_load(ssid, sizeof(ssid), pass, sizeof(pass)) == ESP_OK) {
        ESP_LOGI(TAG, "使用 NVS 已保存的 WiFi 凭据连接 STA");
        has_creds = true;
    } else if (has_compiled_creds()) {
        strlcpy(ssid, APP_WIFI_SSID, sizeof(ssid));
        strlcpy(pass, APP_WIFI_PASS, sizeof(pass));
        ESP_LOGI(TAG, "使用编译期本地 WiFi 凭据连接 STA");
        has_creds = true;
    }

    prov_state_t st = prov_next(PROV_BOOT,
                                has_creds ? PROV_EV_HAS_CREDS : PROV_EV_NO_CREDS);
    if (st == PROV_TRY_STA) {
        if (try_sta(ssid, pass) == ESP_OK) {
            st = prov_next(st, PROV_EV_STA_OK);
            ESP_LOGI(TAG, "WiFi state -> %s", prov_state_name(st));
            return ESP_OK;
        }
        st = prov_next(st, PROV_EV_STA_TIMEOUT);
    }

    ESP_LOGW(TAG, "WiFi state -> %s; 启动 SoftAP 配网（本地口哨控灯继续运行）",
             prov_state_name(st));
    if (wifi_prov_run_portal() == ESP_OK) {
        st = prov_next(st, PROV_EV_CREDS_RECEIVED);
        ESP_LOGI(TAG, "WiFi state -> %s; 正在重启以连接新网络...", prov_state_name(st));
        esp_restart();
    }
    return ESP_FAIL;
}

const char *net_wifi_ip_str(void)
{
    return s_ip_str;
}
