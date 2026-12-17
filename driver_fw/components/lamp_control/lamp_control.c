#include "lamp_control.h"
#include "lamp_pwm.h"
#include "color_temp.h"
#include "app_config.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "lamp_control";
static lamp_state_t s_state = {
    .on = false,
    .brightness = 50,
    .color_temp_k = APP_COLOR_TEMP_DEFAULT_K,
};
static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_flush_timer;
static QueueHandle_t s_command_queue;
static TaskHandle_t s_lamp_task;
static bool s_initialized;

static const char *CMD_NAMES[] = {
    "TURN_ON", "TURN_OFF", "BRIGHTNESS_UP", "BRIGHTNESS_DOWN",
    "TEMP_WARMER", "TEMP_COOLER", "TEMP_WARMER_CONT", "TEMP_COOLER_CONT",
    "TEMP_STOP", "SET_ABSOLUTE", "SET_COLOR_TEMP",
};

static uint8_t clamp_u8(int value, int low, int high)
{
    if (value < low) return (uint8_t)low;
    if (value > high) return (uint8_t)high;
    return (uint8_t)value;
}

static uint16_t clamp_u16(int value, int low, int high)
{
    if (value < low) return (uint16_t)low;
    if (value > high) return (uint16_t)high;
    return (uint16_t)value;
}

lamp_state_t lamp_default_state(void)
{
    return (lamp_state_t) {
        .on = false,
        .brightness = 50,
        .color_temp_k = APP_COLOR_TEMP_DEFAULT_K,
    };
}

lamp_state_t lamp_apply(lamp_state_t state, lamp_command_t cmd, int16_t param)
{
    state.brightness = clamp_u8(state.brightness, 0, 100);
    state.color_temp_k = clamp_u16(state.color_temp_k,
                                   APP_COLOR_TEMP_WARM_K, APP_COLOR_TEMP_COOL_K);

    switch (cmd) {
        case LAMP_CMD_TURN_ON:
            state.on = true;
            break;
        case LAMP_CMD_TURN_OFF:
            state.on = false;
            break;
        case LAMP_CMD_BRIGHTNESS_UP:
            state.brightness = clamp_u8(state.brightness + APP_BRIGHTNESS_STEP, 0, 100);
            break;
        case LAMP_CMD_BRIGHTNESS_DOWN:
            state.brightness = clamp_u8(state.brightness - APP_BRIGHTNESS_STEP, 0, 100);
            break;
        case LAMP_CMD_TEMP_WARMER:
            state.color_temp_k = clamp_u16(state.color_temp_k - APP_COLOR_TEMP_STEP_K,
                                           APP_COLOR_TEMP_WARM_K, APP_COLOR_TEMP_COOL_K);
            break;
        case LAMP_CMD_TEMP_COOLER:
            state.color_temp_k = clamp_u16(state.color_temp_k + APP_COLOR_TEMP_STEP_K,
                                           APP_COLOR_TEMP_WARM_K, APP_COLOR_TEMP_COOL_K);
            break;
        case LAMP_CMD_TEMP_WARMER_CONT:
            state.color_temp_k = clamp_u16(state.color_temp_k - APP_COLOR_TEMP_CONT_K,
                                           APP_COLOR_TEMP_WARM_K, APP_COLOR_TEMP_COOL_K);
            break;
        case LAMP_CMD_TEMP_COOLER_CONT:
            state.color_temp_k = clamp_u16(state.color_temp_k + APP_COLOR_TEMP_CONT_K,
                                           APP_COLOR_TEMP_WARM_K, APP_COLOR_TEMP_COOL_K);
            break;
        case LAMP_CMD_TEMP_STOP:
            break;
        case LAMP_CMD_SET_ABSOLUTE:
            state.brightness = clamp_u8(param, 0, 100);
            break;
        case LAMP_CMD_SET_COLOR_TEMP:
            state.color_temp_k = clamp_u16(param,
                                           APP_COLOR_TEMP_WARM_K, APP_COLOR_TEMP_COOL_K);
            break;
        default:
            break;
    }
    return state;
}

const char *lamp_cmd_name(lamp_command_t cmd)
{
    int i = (int)cmd;
    if (i < 0 || i >= (int)(sizeof(CMD_NAMES) / sizeof(CMD_NAMES[0]))) return "?";
    return CMD_NAMES[i];
}

static lamp_state_t state_snapshot(void)
{
    lamp_state_t state;
    portENTER_CRITICAL(&s_state_lock);
    state = s_state;
    portEXIT_CRITICAL(&s_state_lock);
    return state;
}

static void state_store(lamp_state_t state)
{
    portENTER_CRITICAL(&s_state_lock);
    s_state = state;
    portEXIT_CRITICAL(&s_state_lock);
}

static esp_err_t apply_pwm(const lamp_state_t *state, uint32_t ramp_ms)
{
    uint8_t cool = 0;
    uint8_t warm = 0;
    if (state->on) {
        color_temp_to_duty(state->color_temp_k, state->brightness, &cool, &warm);
    }
    return lamp_pwm_set(cool, warm, ramp_ms);
}

static void nvs_save_cb(void *arg)
{
    (void)arg;
    const lamp_state_t state = state_snapshot();
    nvs_handle_t h;
    if (nvs_open(APP_LAMP_NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "ver", APP_LAMP_NVS_VERSION);
    nvs_set_u8(h, "on", state.on ? 1 : 0);
    nvs_set_u8(h, "br", state.brightness);
    nvs_set_u16(h, "k", state.color_temp_k);
    esp_err_t err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "state persisted (on=%d br=%d k=%d) %s",
             (int)state.on, state.brightness, state.color_temp_k, esp_err_to_name(err));
}

static void schedule_save(void)
{
    if (!s_flush_timer) return;
    esp_timer_stop(s_flush_timer);
    esp_timer_start_once(s_flush_timer, (uint64_t)APP_LAMP_NVS_FLUSH_MS * 1000);
}

static void nvs_load(void)
{
    lamp_state_t state = lamp_default_state();
    nvs_handle_t h;
    if (nvs_open(APP_LAMP_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        state_store(state);
        return;
    }

    uint8_t ver = 0;
    if (nvs_get_u8(h, "ver", &ver) == ESP_OK && ver == APP_LAMP_NVS_VERSION) {
        uint8_t on = 0;
        nvs_get_u8(h, "on", &on);
        nvs_get_u8(h, "br", &state.brightness);
        nvs_get_u16(h, "k", &state.color_temp_k);
        state.on = on != 0;
        state = lamp_apply(state, LAMP_CMD_TEMP_STOP, 0);  // 统一夹紧持久化数据
        ESP_LOGI(TAG, "state restored: on=%d br=%d k=%d",
                 (int)state.on, state.brightness, state.color_temp_k);
    } else {
        ESP_LOGW(TAG, "no/incompatible NVS state (ver=%d), using defaults", ver);
    }
    nvs_close(h);
    state_store(state);
}

static void lamp_task(void *arg)
{
    (void)arg;
    lamp_event_t event;
    while (true) {
        if (xQueueReceive(s_command_queue, &event, portMAX_DELAY) != pdTRUE) continue;
        lamp_state_t state = lamp_apply(state_snapshot(), event.cmd, event.param);
        state_store(state);

        esp_err_t err = apply_pwm(&state, APP_RAMP_MS);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "PWM update failed: %s", esp_err_to_name(err));
        }
        ESP_LOGI(TAG, "==> %-18s src=%d now: on=%d br=%d k=%d",
                 lamp_cmd_name(event.cmd), event.source,
                 (int)state.on, state.brightness, state.color_temp_k);
        if (event.cmd != LAMP_CMD_TEMP_STOP) schedule_save();
    }
}

esp_err_t lamp_control_init(void)
{
    if (s_initialized) return ESP_OK;

    const esp_timer_create_args_t timer_args = {
        .callback = nvs_save_cb,
        .name = "lamp_nvs_flush",
    };
    esp_err_t err = esp_timer_create(&timer_args, &s_flush_timer);
    if (err != ESP_OK) return err;

    nvs_load();
    err = lamp_pwm_init();
    if (err != ESP_OK) return err;
    const lamp_state_t initial_state = state_snapshot();
    err = apply_pwm(&initial_state, 0);
    if (err != ESP_OK) return err;

    s_command_queue = xQueueCreate(APP_LAMP_QUEUE_LENGTH, sizeof(lamp_event_t));
    if (!s_command_queue) return ESP_ERR_NO_MEM;
    if (xTaskCreatePinnedToCore(lamp_task, "lamp_control", 4096, NULL,
                                APP_TASK_PRIO_LAMP, &s_lamp_task,
                                APP_CORE_NET) != pdPASS) {
        vQueueDelete(s_command_queue);
        s_command_queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "ready on Core %d: on=%d br=%d k=%d",
             APP_CORE_NET, (int)initial_state.on,
             initial_state.brightness, initial_state.color_temp_k);
    return ESP_OK;
}

esp_err_t lamp_control_post(const lamp_event_t *event)
{
    if (!event) return ESP_ERR_INVALID_ARG;
    if (!s_initialized || !s_command_queue) return ESP_ERR_INVALID_STATE;
    return xQueueSend(s_command_queue, event, 0) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t lamp_control_get_state(uint8_t *brightness, uint16_t *color_temp_k)
{
    const lamp_state_t state = state_snapshot();
    if (brightness) *brightness = state.brightness;
    if (color_temp_k) *color_temp_k = state.color_temp_k;
    return ESP_OK;
}

bool lamp_control_is_on(void)
{
    return state_snapshot().on;
}
