#include "color_temp.h"
#include "app_config.h"

void color_temp_to_duty(uint16_t target_k, uint8_t brightness,
                        uint8_t *duty_cool, uint8_t *duty_warm)
{
    if (brightness > 100) brightness = 100;
    if (target_k < APP_COLOR_TEMP_WARM_K) target_k = APP_COLOR_TEMP_WARM_K;
    if (target_k > APP_COLOR_TEMP_COOL_K) target_k = APP_COLOR_TEMP_COOL_K;

    const uint32_t span = APP_COLOR_TEMP_COOL_K - APP_COLOR_TEMP_WARM_K;
    const uint32_t cool_weight = target_k - APP_COLOR_TEMP_WARM_K;
    const uint32_t cool = ((uint32_t)brightness * cool_weight + span / 2) / span;
    const uint32_t warm = brightness - cool;

    if (duty_cool) *duty_cool = (uint8_t)cool;
    if (duty_warm) *duty_warm = (uint8_t)warm;
}
