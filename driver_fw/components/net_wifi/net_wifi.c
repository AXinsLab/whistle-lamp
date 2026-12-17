#include "net_wifi.h"
#include "app_config.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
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

/* 用给定凭据尝试 STA 连接，阻塞到拿到 IP 或超时 */
static esp_err_t try_sta(const char *ssid, const char *pass)
{
    s_eg      = xEventGroupCreate();
    s_retries = 0;

    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, event_handler, NULL, NULL));

    wifi_config_t wc = { 0 };
    strlcpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, pass, sizeof(wc.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
    // REQ-WEB-003：日志会镜像到局域网 Web，不能暴露真实 SSID。
    ESP_LOGI(TAG, "STA connecting with local fixed credentials...");

    EventBits_t bits = xEventGroupWaitBits(s_eg,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE,
        pdMS_TO_TICKS(APP_WIFI_STA_TIMEOUT_MS));

    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(TAG, "STA connected");
        return ESP_OK;
    }
    ESP_LOGE(TAG, "STA connect failed; fixed-WiFi mode does not start SoftAP");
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

    /* 最终产品配置：用本地未跟踪头文件中的凭据直连，不启动配网页面。 */
    char ssid[33] = {0};
    char pass[65] = {0};
    strlcpy(ssid, APP_WIFI_SSID, sizeof(ssid));
    strlcpy(pass, APP_WIFI_PASS, sizeof(pass));
    ESP_LOGI(TAG, "固定 WiFi 模式：跳过 SoftAP 配网");
    return try_sta(ssid, pass);
}

const char *net_wifi_ip_str(void)
{
    return s_ip_str;
}
