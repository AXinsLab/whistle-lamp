#include "ntc_monitor.h"
#include "app_config.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "ntc_monitor";

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static adc_channel_t s_cool_channel;
static adc_channel_t s_warm_channel;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static ntc_sample_t s_latest = {
    .cool_status = NTC_STATUS_NOT_READY,
    .warm_status = NTC_STATUS_NOT_READY,
};
static ntc_monitor_observer_t s_observer;
static void *s_observer_ctx;

static ntc_status_t voltage_to_temperature(uint32_t mv, float *temperature_c)
{
    if (mv <= APP_NTC_SHORT_MV) return NTC_STATUS_SHORT_CIRCUIT;
    if (mv >= APP_NTC_OPEN_MV) return NTC_STATUS_OPEN_CIRCUIT;

    uint32_t resistance_ohm = 0;
    if (!ntc_resistance_from_divider_mv(mv, APP_NTC_SUPPLY_MV,
                                        APP_NTC_PULLUP_OHM, &resistance_ohm)) {
        return NTC_STATUS_OUT_OF_RANGE;
    }
    return ntc_lookup_temperature(resistance_ohm, temperature_c) ?
           NTC_STATUS_OK : NTC_STATUS_OUT_OF_RANGE;
}

static ntc_status_t read_channel(adc_channel_t channel, uint16_t *mv_out, float *temperature_c)
{
    uint32_t raw_sum = 0;
    for (unsigned i = 0; i < APP_NTC_SAMPLE_COUNT; ++i) {
        int raw = 0;
        if (adc_oneshot_read(s_adc, channel, &raw) != ESP_OK) return NTC_STATUS_ADC_ERROR;
        raw_sum += (uint32_t)raw;
    }

    int mv = 0;
    const int raw_average = (int)((raw_sum + APP_NTC_SAMPLE_COUNT / 2U) /
                                  APP_NTC_SAMPLE_COUNT);
    if (adc_cali_raw_to_voltage(s_cali, raw_average, &mv) != ESP_OK || mv < 0) {
        return NTC_STATUS_ADC_ERROR;
    }
    if (mv > UINT16_MAX) mv = UINT16_MAX;
    *mv_out = (uint16_t)mv;
    return voltage_to_temperature((uint32_t)mv, temperature_c);
}

static void ntc_task(void *arg)
{
    (void)arg;
    TickType_t wake = xTaskGetTickCount();
    while (true) {
        ntc_sample_t sample = {0};
        sample.cool_status = read_channel(s_cool_channel, &sample.cool_mv, &sample.cool_c);
        sample.warm_status = read_channel(s_warm_channel, &sample.warm_mv, &sample.warm_c);
        sample.sample_ms = (uint32_t)(esp_timer_get_time() / 1000);

        ntc_monitor_observer_t observer;
        void *observer_ctx;
        portENTER_CRITICAL(&s_lock);
        s_latest = sample;
        observer = s_observer;
        observer_ctx = s_observer_ctx;
        portEXIT_CRITICAL(&s_lock);

        if (observer) observer(&sample, observer_ctx);
        xTaskDelayUntil(&wake, pdMS_TO_TICKS(APP_NTC_SAMPLE_PERIOD_MS));
    }
}

esp_err_t ntc_monitor_init(void)
{
    if (s_adc) return ESP_OK;

    adc_unit_t cool_unit;
    adc_unit_t warm_unit;
    ESP_RETURN_ON_ERROR(adc_oneshot_io_to_channel(APP_GPIO_NTC_COOL, &cool_unit,
                                                  &s_cool_channel), TAG,
                        "GPIO%d is not ADC capable", APP_GPIO_NTC_COOL);
    ESP_RETURN_ON_ERROR(adc_oneshot_io_to_channel(APP_GPIO_NTC_WARM, &warm_unit,
                                                  &s_warm_channel), TAG,
                        "GPIO%d is not ADC capable", APP_GPIO_NTC_WARM);
    if (cool_unit != ADC_UNIT_1 || warm_unit != ADC_UNIT_1) {
        ESP_LOGE(TAG, "NTC pins must both use ADC1 (got units %d/%d)", cool_unit, warm_unit);
        return ESP_ERR_INVALID_ARG;
    }

    const adc_oneshot_unit_init_cfg_t unit_cfg = { .unit_id = ADC_UNIT_1 };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&unit_cfg, &s_adc), TAG, "ADC1 init failed");

    const adc_oneshot_chan_cfg_t channel_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, s_cool_channel, &channel_cfg),
                        TAG, "cool channel config failed");
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, s_warm_channel, &channel_cfg),
                        TAG, "warm channel config failed");

    const adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = ADC_UNIT_1,
        .chan = s_cool_channel,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali), TAG,
                        "ADC curve-fitting calibration unavailable");

    if (xTaskCreatePinnedToCore(ntc_task, "ntc_monitor", APP_NTC_TASK_STACK_BYTES,
                                NULL, APP_TASK_PRIO_NTC, NULL, APP_CORE_NET) != pdPASS) {
        adc_cali_delete_scheme_curve_fitting(s_cali);
        adc_oneshot_del_unit(s_adc);
        s_cali = NULL;
        s_adc = NULL;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "GPIO%d/GPIO%d ADC1 monitor ready (%d samples / %d ms)",
             APP_GPIO_NTC_COOL, APP_GPIO_NTC_WARM,
             APP_NTC_SAMPLE_COUNT, APP_NTC_SAMPLE_PERIOD_MS);
    return ESP_OK;
}

void ntc_monitor_get_latest(ntc_sample_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_lock);
    *out = s_latest;
    portEXIT_CRITICAL(&s_lock);
}

void ntc_monitor_set_observer(ntc_monitor_observer_t observer, void *ctx)
{
    portENTER_CRITICAL(&s_lock);
    s_observer = observer;
    s_observer_ctx = ctx;
    portEXIT_CRITICAL(&s_lock);
}
