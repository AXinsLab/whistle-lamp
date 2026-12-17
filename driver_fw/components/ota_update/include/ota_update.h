#pragma once
// ============================================================
// ota_update —— OTA A/B 升级 + 启动自检 + 失败自动回滚（spec §13）
// 分区 P0 已预留 ota_0/ota_1/otadata（执行手册 H6），不重分区不擦数据。
// 回滚由 CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE 兜底：升级后首次启动若未
// 调用 ota_update_mark_valid()，下次启动 bootloader 自动回退上一个固件。
// ============================================================
#include "esp_err.h"
#include <stdbool.h>

/**
 * 从 url 下载固件 → 写入备用 OTA 分区 → 校验 → 设为启动分区(state=NEW)。
 * 成功返回 ESP_OK（调用方应 esp_restart() 进入新固件做自检）。
 * 失败返回错误码且不改变启动分区（不变砖）。
 */
esp_err_t ota_update_start(const char *url);

/** 当前运行固件是否处于 PENDING_VERIFY（OTA 后首次启动，待自检确认）。 */
bool ota_update_pending_verify(void);

/** 自检通过 → 标记固件有效、取消回滚。非 PENDING_VERIFY 时为空操作。 */
esp_err_t ota_update_mark_valid(void);

/** 自检失败 → 标记当前固件无效并回滚重启（不返回）。 */
void ota_update_rollback(void);
