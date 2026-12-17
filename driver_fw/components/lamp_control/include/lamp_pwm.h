#pragma once

#include "esp_err.h"
#include <stdint.h>

esp_err_t lamp_pwm_init(void);
esp_err_t lamp_pwm_set(uint8_t duty_cool, uint8_t duty_warm, uint32_t ramp_ms);
