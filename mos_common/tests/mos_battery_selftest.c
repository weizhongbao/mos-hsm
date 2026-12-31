/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_battery.h"

#include <stdio.h>

#define CHECK(cond)                                                            \
    do                                                                         \
    {                                                                          \
        if(!(cond))                                                            \
        {                                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            return 1;                                                          \
        }                                                                      \
    } while(0)

static const mos_batt_point_t s_lut[] = {
    { 4200u, 100u },
    { 4000u, 80u },
    { 3800u, 50u },
    { 3600u, 20u },
    { 3300u, 0u },
};

int main(void)
{
    mos_battery_t b;
    mos_batt_cfg_t cfg;
    uint8_t p;

    CHECK(mos_battery_lookup(s_lut, 5u, 4200u) == 100u);
    CHECK(mos_battery_lookup(s_lut, 5u, 3300u) == 0u);
    CHECK(mos_battery_lookup(s_lut, 5u, 3900u) == 65u);

    cfg.points = s_lut;
    cfg.count = 5u;
    cfg.filter_shift = 0u;
    cfg.max_rise_ppt_per_s = 0u; /* 不限速 */
    cfg.max_fall_ppt_per_s = 0u;
    CHECK(mos_battery_init(&b, &cfg));

    p = mos_battery_feed(&b, 3900u, false, 0u);
    CHECK(p == 65u);
    CHECK(mos_battery_feed(&b, 3950u, false, 100u) == 65u);
    CHECK(mos_battery_feed(&b, 3800u, false, 200u) == 50u);

    CHECK(mos_battery_feed(&b, 3900u, true, 300u) == 65u);
    CHECK(mos_battery_feed(&b, 3850u, true, 400u) == 65u);
    CHECK(mos_battery_feed(&b, 4000u, true, 500u) == 80u);

    /* 充电限速：电压已到满表，1%/s，1 秒只涨 1 点 */
    mos_battery_reset(&b);
    cfg.max_rise_ppt_per_s = 1u;
    cfg.max_fall_ppt_per_s = 0u;
    CHECK(mos_battery_init(&b, &cfg));
    CHECK(mos_battery_feed(&b, 3600u, false, 0u) == 20u);
    CHECK(mos_battery_feed(&b, 4200u, true, 1000u) == 21u);
    CHECK(mos_battery_feed(&b, 4200u, true, 2000u) == 22u);
    /* 半秒不够 1 点 */
    CHECK(mos_battery_feed(&b, 4200u, true, 2500u) == 22u);
    CHECK(mos_battery_feed(&b, 4200u, true, 3000u) == 23u);

    /* 滤波 */
    mos_battery_reset(&b);
    cfg.filter_shift = 2u;
    cfg.max_rise_ppt_per_s = 0u;
    CHECK(mos_battery_init(&b, &cfg));
    CHECK(mos_battery_feed(&b, 3300u, false, 0u) == 0u);
    p = mos_battery_feed(&b, 4200u, true, 10u);
    CHECK(p < 100u);
    CHECK(mos_battery_filt_mv(&b) < 4200);

    {
        static const mos_batt_point_t bad[] = { { 3000u, 0u }, { 4000u, 100u } };
        cfg.points = bad;
        cfg.count = 2u;
        CHECK(!mos_battery_init(&b, &cfg));
    }

    printf("PASS mos_battery_selftest\n");
    return 0;
}
