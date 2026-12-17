#pragma once

#include <stdint.h>

/* 将目标亮度/色温线性混合为 5000K 冷白与 2700K 暖白两路占空比。 */
void color_temp_to_duty(uint16_t target_k, uint8_t brightness,
                        uint8_t *duty_cool, uint8_t *duty_warm);
