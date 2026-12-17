#include "prov_state.h"

prov_state_t prov_next(prov_state_t s, prov_event_t e)
{
    switch (s) {
        case PROV_BOOT:
            if (e == PROV_EV_HAS_CREDS) return PROV_TRY_STA;
            if (e == PROV_EV_NO_CREDS)  return PROV_PROVISIONING;
            break;
        case PROV_TRY_STA:
            if (e == PROV_EV_STA_OK)      return PROV_CONNECTED;
            if (e == PROV_EV_STA_TIMEOUT) return PROV_FALLBACK_AP;
            break;
        case PROV_PROVISIONING:
            if (e == PROV_EV_CREDS_RECEIVED) return PROV_TRY_STA;
            break;
        case PROV_FALLBACK_AP:
            if (e == PROV_EV_CREDS_RECEIVED) return PROV_TRY_STA;
            break;
        case PROV_CONNECTED:
            if (e == PROV_EV_STA_TIMEOUT) return PROV_TRY_STA;  // 断线重连
            break;
        default:
            break;
    }
    return s;  // 无关事件：状态不变
}

const char *prov_state_name(prov_state_t s)
{
    switch (s) {
        case PROV_BOOT:         return "BOOT";
        case PROV_TRY_STA:      return "TRY_STA";
        case PROV_PROVISIONING: return "PROVISIONING";
        case PROV_CONNECTED:    return "CONNECTED";
        case PROV_FALLBACK_AP:  return "FALLBACK_AP";
        default:                return "?";
    }
}
