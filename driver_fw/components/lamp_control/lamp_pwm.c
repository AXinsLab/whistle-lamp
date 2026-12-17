#include "lamp_pwm.h"
#include "app_config.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"
#include <stdbool.h>

static const char *TAG = "lamp_pwm";

#define LAMP_LEDC_MODE     LEDC_LOW_SPEED_MODE
#define LAMP_LEDC_TIMER    LEDC_TIMER_0
#define LAMP_LEDC_COOL_CH  LEDC_CHANNEL_0
#define LAMP_LEDC_WARM_CH  LEDC_CHANNEL_1

static bool s_initialized;

static uint32_t percent_to_duty(uint8_t percent)
{
    if (percent > 100) percent = 100;
    const uint32_t max_duty = (1U << APP_LEDC_DUTY_BITS) - 1U;
    return (max_duty * percent + 50U) / 100U;
}

esp_err_t lamp_pwm_init(void)
{
    if (s_initialized) return ESP_OK;

    const ledc_timer_config_t timer = {
        .speed_mode = LAMP_LEDC_MODE,
        .duty_resolution = (ledc_timer_bit_t)APP_LEDC_DUTY_BITS,
        .timer_num = LAMP_LEDC_TIMER,
        .freq_hz = APP_LEDC_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "timer config failed");

    ledc_channel_config_t channel = {
        .gpio_num = APP_GPIO_LED_COOL,
        .speed_mode = LAMP_LEDC_MODE,
        .channel = LAMP_LEDC_COOL_CH,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LAMP_LEDC_TIMER,
        .duty = 0,
        .hpoint = 0,
        .flags.output_invert = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel), TAG, "cool channel config failed");

    channel.gpio_num = APP_GPIO_LED_WARM;
    channel.channel = LAMP_LEDC_WARM_CH;
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel), TAG, "warm channel config failed");
    ESP_RETURN_ON_ERROR(ledc_fade_func_install(0), TAG, "fade service install failed");

    s_initialized = true;
    ESP_LOGI(TAG, "Hi6000B PWM ready: warm GPIO%d, cool GPIO%d, %dHz/%dbit",
             APP_GPIO_LED_WARM, APP_GPIO_LED_COOL,
             APP_LEDC_FREQ_HZ, APP_LEDC_DUTY_BITS);
    return ESP_OK;
}

esp_err_t lamp_pwm_set(uint8_t duty_cool, uint8_t duty_warm, uint32_t ramp_ms)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    const uint32_t cool = percent_to_duty(duty_cool);
    const uint32_t warm = percent_to_duty(duty_warm);

    ESP_RETURN_ON_ERROR(ledc_fade_stop(LAMP_LEDC_MODE, LAMP_LEDC_COOL_CH), TAG,
                        "stop cool fade failed");
    ESP_RETURN_ON_ERROR(ledc_fade_stop(LAMP_LEDC_MODE, LAMP_LEDC_WARM_CH), TAG,
                        "stop warm fade failed");

    if (ramp_ms == 0) {
        ESP_RETURN_ON_ERROR(ledc_set_duty_and_update(LAMP_LEDC_MODE, LAMP_LEDC_COOL_CH,
                                                     cool, 0), TAG, "set cool duty failed");
        return ledc_set_duty_and_update(LAMP_LEDC_MODE, LAMP_LEDC_WARM_CH, warm, 0);
    }

    ESP_RETURN_ON_ERROR(ledc_set_fade_with_time(LAMP_LEDC_MODE, LAMP_LEDC_COOL_CH,
                                                cool, ramp_ms), TAG, "set cool fade failed");
    ESP_RETURN_ON_ERROR(ledc_set_fade_with_time(LAMP_LEDC_MODE, LAMP_LEDC_WARM_CH,
                                                warm, ramp_ms), TAG, "set warm fade failed");
    ESP_RETURN_ON_ERROR(ledc_fade_start(LAMP_LEDC_MODE, LAMP_LEDC_COOL_CH,
                                        LEDC_FADE_NO_WAIT), TAG, "start cool fade failed");
    return ledc_fade_start(LAMP_LEDC_MODE, LAMP_LEDC_WARM_CH, LEDC_FADE_NO_WAIT);
}
