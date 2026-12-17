#pragma once
// ============================================================
// prov_state —— WiFi 配网状态机（纯逻辑，spec §9.1）
// 与硬件无关，可 Host/QEMU 单测。wifi_prov.c 负责把事件喂给它并执行副作用。
// 转移：无凭据→配网；有凭据→连STA；连不上→回退SoftAP；配网页收到凭据→重连。
// ============================================================

typedef enum {
    PROV_BOOT = 0,      // 上电初始
    PROV_TRY_STA,       // 用已存凭据尝试连接路由器
    PROV_PROVISIONING,  // 开 SoftAP + captive portal 等用户填凭据
    PROV_CONNECTED,     // STA 已连接
    PROV_FALLBACK_AP,   // 连不上已存网络 → 回退 SoftAP 重新配网
} prov_state_t;

typedef enum {
    PROV_EV_HAS_CREDS,       // NVS 里有凭据
    PROV_EV_NO_CREDS,        // NVS 里没凭据
    PROV_EV_STA_OK,          // STA 连接成功（拿到 IP）
    PROV_EV_STA_TIMEOUT,     // STA 连接超时/断开
    PROV_EV_CREDS_RECEIVED,  // 配网页提交了新凭据
} prov_event_t;

/** 纯状态转移函数：给定当前状态+事件，返回下一状态。无副作用。 */
prov_state_t prov_next(prov_state_t s, prov_event_t e);

/** 状态名（日志用）。 */
const char *prov_state_name(prov_state_t s);
