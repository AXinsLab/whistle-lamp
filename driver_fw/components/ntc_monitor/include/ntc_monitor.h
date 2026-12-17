#pragma once

// REQ-NTC-001 / NTC-001 — 双路 MOS NTC 只读监测。
// 本组件不包含告警、降额或关断策略；后续保护逻辑只能通过 observer 接入。

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    NTC_STATUS_OK = 0,
    NTC_STATUS_NOT_READY,
    NTC_STATUS_ADC_ERROR,
    NTC_STATUS_SHORT_CIRCUIT,
    NTC_STATUS_OPEN_CIRCUIT,
    NTC_STATUS_OUT_OF_RANGE,
} ntc_status_t;

typedef struct {
    float cool_c;               // GPIO8 / 5000K 通道 MOS
    float warm_c;               // GPIO9 / 2700K 通道 MOS
    uint16_t cool_mv;
    uint16_t warm_mv;
    ntc_status_t cool_status;
    ntc_status_t warm_status;
    uint32_t sample_ms;
} ntc_sample_t;

typedef void (*ntc_monitor_observer_t)(const ntc_sample_t *sample, void *ctx);

/** 初始化 ADC1、校准和固定在 Core 1 的 1Hz 采样任务。 */
esp_err_t ntc_monitor_init(void);

/** 线程安全地复制最近一次采样；初始化后首个周期前状态为 NOT_READY。 */
void ntc_monitor_get_latest(ntc_sample_t *out);

/**
 * 预留给后续保护层的只读观察接口。回调在 NTC 任务中执行，必须快速且不可阻塞。
 * 传 NULL 可取消。当前版本不注册任何保护动作。
 */
void ntc_monitor_set_observer(ntc_monitor_observer_t observer, void *ctx);

/** HNTC0603-103F3450 完整典型 R-T 表（-40..125°C）线性插值。 */
bool ntc_lookup_temperature(uint32_t resistance_ohm, float *temperature_c);

/** 按 Vout=Vs*Rntc/(Rpullup+Rntc) 反算 NTC 阻值。 */
bool ntc_resistance_from_divider_mv(uint32_t voltage_mv,
                                    uint32_t supply_mv,
                                    uint32_t pullup_ohm,
                                    uint32_t *resistance_ohm);

const char *ntc_status_name(ntc_status_t status);
