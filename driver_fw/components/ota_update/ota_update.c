#include "ota_update.h"
#include "app_config.h"
#include "esp_https_ota.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_ota_ops.h"
#include "esp_log.h"

static const char *TAG = "ota_update";

esp_err_t ota_update_start(const char *url)
{
    if (!url || url[0] == '\0') return ESP_ERR_INVALID_ARG;
    // URL 可能带临时令牌；串口和 Web 镜像均不记录具体地址。
    ESP_LOGI(TAG, "OTA 开始下载");

    esp_http_client_config_t http_cfg = {
        .url               = url,
        .crt_bundle_attach = esp_crt_bundle_attach,  // https 用公共证书 bundle
        .timeout_ms        = APP_OTA_HTTP_TIMEOUT_MS,
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t ota_cfg = {
        .http_config = &http_cfg,
    };

    esp_err_t ret = esp_https_ota(&ota_cfg);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "OTA 写入成功，重启进入新固件做自检");
    } else {
        ESP_LOGE(TAG, "OTA 失败: %s（启动分区不变，不变砖）", esp_err_to_name(ret));
    }
    return ret;
}

bool ota_update_pending_verify(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(running, &state) == ESP_OK) {
        return state == ESP_OTA_IMG_PENDING_VERIFY;
    }
    return false;
}

esp_err_t ota_update_mark_valid(void)
{
    if (!ota_update_pending_verify()) return ESP_OK;   // 非首次启动，无需操作
    esp_err_t ret = esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI(TAG, "自检通过 → 固件标记有效 (%s)", esp_err_to_name(ret));
    return ret;
}

void ota_update_rollback(void)
{
    ESP_LOGE(TAG, "自检失败 → 回滚到上一个可用固件并重启");
    esp_ota_mark_app_invalid_rollback_and_reboot();
}
