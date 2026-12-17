#include "ntc_monitor.h"
#include <stddef.h>

// HNTC0603-103F3450 R_Typ，单位 ohm，索引 0 对应 -40°C，165 对应 125°C。
// 来源：datasheet/HNTC0603-103F3450/HNTC0603-103F3450.md。
static const uint32_t s_rt_ohm[] = {
    197390U, 186540U, 176350U, 166800U, 157820U, 149390U, 141510U, 134090U, 127110U, 120530U, 114340U, 108530U,
    103040U, 97870U, 92989U, 88381U, 84036U, 79931U, 76052U, 72384U, 68915U, 65634U, 62529U, 59589U,
    56804U, 54166U, 51665U, 49294U, 47046U, 44913U, 42889U, 40967U, 39142U, 37408U, 35761U, 34196U,
    32707U, 31291U, 29945U, 28664U, 27445U, 26283U, 25177U, 24124U, 23121U, 22165U, 21253U, 20384U,
    19555U, 18764U, 18010U, 17290U, 16602U, 15946U, 15319U, 14720U, 14148U, 13601U, 13078U, 12578U,
    12099U, 11642U, 11204U, 10785U, 10384U, 10000U, 9632U, 9280U, 8943U, 8619U, 8309U, 8012U,
    7727U, 7453U, 7191U, 6939U, 6698U, 6466U, 6243U, 6029U, 5824U, 5627U, 5437U, 5255U,
    5080U, 4911U, 4749U, 4593U, 4443U, 4299U, 4160U, 4027U, 3898U, 3774U, 3654U, 3539U,
    3429U, 3322U, 3219U, 3119U, 3024U, 2931U, 2842U, 2756U, 2673U, 2593U, 2516U, 2441U,
    2369U, 2300U, 2233U, 2168U, 2105U, 2044U, 1986U, 1929U, 1874U, 1821U, 1770U, 1720U,
    1673U, 1626U, 1581U, 1538U, 1496U, 1455U, 1416U, 1377U, 1340U, 1304U, 1270U, 1236U,
    1204U, 1172U, 1141U, 1112U, 1083U, 1055U, 1028U, 1002U, 976U, 951U, 927U, 904U,
    882U, 860U, 838U, 818U, 798U, 778U, 759U, 741U, 723U, 706U, 689U, 673U,
    657U, 641U, 626U, 612U, 598U, 584U, 570U, 557U, 545U, 532U,
};

#define NTC_TABLE_MIN_C (-40)

bool ntc_lookup_temperature(uint32_t resistance_ohm, float *temperature_c)
{
    if (!temperature_c || resistance_ohm > s_rt_ohm[0] ||
        resistance_ohm < s_rt_ohm[(sizeof(s_rt_ohm) / sizeof(s_rt_ohm[0])) - 1]) {
        return false;
    }

    const size_t count = sizeof(s_rt_ohm) / sizeof(s_rt_ohm[0]);
    for (size_t i = 0; i + 1 < count; ++i) {
        const uint32_t high_r = s_rt_ohm[i];
        const uint32_t low_r = s_rt_ohm[i + 1];
        if (resistance_ohm <= high_r && resistance_ohm >= low_r) {
            const float fraction = (float)(high_r - resistance_ohm) /
                                   (float)(high_r - low_r);
            *temperature_c = (float)(NTC_TABLE_MIN_C + (int)i) + fraction;
            return true;
        }
    }

    // 精确命中表的最后一点（125°C）。
    *temperature_c = (float)(NTC_TABLE_MIN_C + (int)count - 1);
    return true;
}

bool ntc_resistance_from_divider_mv(uint32_t voltage_mv,
                                    uint32_t supply_mv,
                                    uint32_t pullup_ohm,
                                    uint32_t *resistance_ohm)
{
    if (!resistance_ohm || supply_mv == 0 || pullup_ohm == 0 ||
        voltage_mv == 0 || voltage_mv >= supply_mv) {
        return false;
    }

    const uint64_t numerator = (uint64_t)pullup_ohm * voltage_mv;
    *resistance_ohm = (uint32_t)((numerator + (supply_mv - voltage_mv) / 2U) /
                                 (supply_mv - voltage_mv));
    return true;
}

const char *ntc_status_name(ntc_status_t status)
{
    switch (status) {
        case NTC_STATUS_OK: return "ok";
        case NTC_STATUS_NOT_READY: return "not_ready";
        case NTC_STATUS_ADC_ERROR: return "adc_error";
        case NTC_STATUS_SHORT_CIRCUIT: return "short";
        case NTC_STATUS_OPEN_CIRCUIT: return "open";
        case NTC_STATUS_OUT_OF_RANGE: return "out_of_range";
        default: return "unknown";
    }
}
