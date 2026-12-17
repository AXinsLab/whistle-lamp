#pragma once
// Hi6000B 双通道实体灯控。所有来源只投递命令，Core 1 灯控任务串行更新 PWM/NVS。
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

typedef enum {
    LAMP_CMD_TURN_ON,
    LAMP_CMD_TURN_OFF,
    LAMP_CMD_BRIGHTNESS_UP,
    LAMP_CMD_BRIGHTNESS_DOWN,
    LAMP_CMD_TEMP_WARMER,
    LAMP_CMD_TEMP_COOLER,
    LAMP_CMD_TEMP_WARMER_CONT,   // 实时路: 持续暖色温 (开始/继续)
    LAMP_CMD_TEMP_COOLER_CONT,
    LAMP_CMD_TEMP_STOP,
    LAMP_CMD_SET_ABSOLUTE,       // param = 绝对亮度 0..100（Web/遥控滑块）
    LAMP_CMD_SET_COLOR_TEMP,     // param = 绝对色温 K（Web/遥控滑块，spec §5.1 细化）
} lamp_command_t;

typedef struct {
    lamp_command_t cmd;
    int16_t  param;
    uint32_t timestamp_ms;
    uint8_t  source;   // 0=whistle, 1=remote, 2=web
} lamp_event_t;

typedef struct {
    bool on;
    uint8_t brightness;
    uint16_t color_temp_k;
} lamp_state_t;

lamp_state_t lamp_default_state(void);
lamp_state_t lamp_apply(lamp_state_t state, lamp_command_t cmd, int16_t param);

esp_err_t lamp_control_init(void);
esp_err_t lamp_control_post(const lamp_event_t *evt);
esp_err_t lamp_control_get_state(uint8_t *brightness, uint16_t *color_temp_k);
bool lamp_control_is_on(void);   // 当前开关状态（Web /api/state 用）
const char *lamp_cmd_name(lamp_command_t cmd);
