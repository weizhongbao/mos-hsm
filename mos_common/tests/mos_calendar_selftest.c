/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 日历纯计算自测（无内核）。
 *   gcc -std=c99 -Wall -Wextra -Werror -I . mos_calendar.c tests/mos_calendar_selftest.c \
 *       -o mos_calendar_selftest && ./mos_calendar_selftest
 */
#include "mos_calendar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c_) do { if(!(c_)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c_); \
    exit(1); \
} } while(0)

#if !MOS_COMMON_ENABLE_CALENDAR
int main(void)
{
    puts("mos_calendar_selftest PASS (disabled)");
    return 0;
}
#else

static void test_epoch_roundtrip(void)
{
    mos_cal_civil_t c;
    mos_cal_civil_t back;
    uint64_t utc;

    memset(&c, 0, sizeof(c));
    c.year = 1970u;
    c.month = 1u;
    c.day = 1u;
    CHECK(mos_cal_civil_to_utc(&c, 0, &utc));
    CHECK(utc == 0u);
    CHECK(mos_cal_utc_to_civil(0u, 0, &back));
    CHECK(back.year == 1970u && back.month == 1u && back.day == 1u);

    /* 2024-02-29 12:00:00 UTC */
    c.year = 2024u;
    c.month = 2u;
    c.day = 29u;
    c.hour = 12u;
    CHECK(mos_cal_civil_to_utc(&c, 0, &utc));
    CHECK(mos_cal_utc_to_civil(utc, 0, &back));
    CHECK(back.year == 2024u && back.month == 2u && back.day == 29u &&
          back.hour == 12u);

    /* offset +8h：本地 08:00 → UTC 00:00 同日 */
    c.year = 2024u;
    c.month = 1u;
    c.day = 2u;
    c.hour = 8u;
    c.min = 0u;
    c.sec = 0u;
    CHECK(mos_cal_civil_to_utc(&c, 8 * 3600, &utc));
    CHECK(mos_cal_utc_to_civil(utc, 8 * 3600, &back));
    CHECK(back.hour == 8u && back.day == 2u);
}

static void test_once_every(void)
{
    mos_cal_rule_t r;
    uint64_t next;

    memset(&r, 0, sizeof(r));
    r.kind = MOS_CAL_ONCE;
    r.once_utc = 1000u;
    CHECK(mos_cal_next_utc(&r, 999u, 0, &next) && next == 1000u);
    CHECK(!mos_cal_next_utc(&r, 1000u, 0, &next));

    r.kind = MOS_CAL_EVERY;
    r.anchor_utc = 100u;
    r.interval_sec = 10u;
    CHECK(mos_cal_next_utc(&r, 50u, 0, &next) && next == 100u);
    CHECK(mos_cal_next_utc(&r, 100u, 0, &next) && next == 110u);
    CHECK(mos_cal_next_utc(&r, 109u, 0, &next) && next == 110u);
    CHECK(mos_cal_next_utc(&r, 110u, 0, &next) && next == 120u);
    r.interval_sec = 0u;
    CHECK(!mos_cal_rule_valid(&r));
}

static void test_daily_weekly(void)
{
    mos_cal_rule_t r;
    mos_cal_civil_t c;
    uint64_t now;
    uint64_t next;
    mos_cal_civil_t got;

    memset(&r, 0, sizeof(r));
    r.kind = MOS_CAL_DAILY;
    r.hour = 9u;
    r.min = 30u;
    r.sec = 0u;

    /* 本地 2024-06-01 09:00 → 下次应为同日 09:30 */
    c.year = 2024u;
    c.month = 6u;
    c.day = 1u;
    c.hour = 9u;
    c.min = 0u;
    c.sec = 0u;
    CHECK(mos_cal_civil_to_utc(&c, 0, &now));
    CHECK(mos_cal_next_utc(&r, now, 0, &next));
    CHECK(mos_cal_utc_to_civil(next, 0, &got));
    CHECK(got.day == 1u && got.hour == 9u && got.min == 30u);

    /* 本地 09:30:00 整点已过（严格 >）→ 次日 */
    c.min = 30u;
    CHECK(mos_cal_civil_to_utc(&c, 0, &now));
    CHECK(mos_cal_next_utc(&r, now, 0, &next));
    CHECK(mos_cal_utc_to_civil(next, 0, &got));
    CHECK(got.day == 2u && got.hour == 9u && got.min == 30u);

    /* 2024-06-03 是周一；只要周一 10:00 */
    r.kind = MOS_CAL_WEEKLY;
    r.hour = 10u;
    r.min = 0u;
    r.wday_mask = 0x01u; /* 周一 */
    c.day = 3u;
    c.hour = 8u;
    c.min = 0u;
    CHECK(mos_cal_civil_to_utc(&c, 0, &now));
    CHECK(mos_cal_next_utc(&r, now, 0, &next));
    CHECK(mos_cal_utc_to_civil(next, 0, &got));
    CHECK(got.day == 3u && got.hour == 10u);

    c.hour = 10u;
    CHECK(mos_cal_civil_to_utc(&c, 0, &now));
    CHECK(mos_cal_next_utc(&r, now, 0, &next));
    CHECK(mos_cal_utc_to_civil(next, 0, &got));
    CHECK(got.day == 10u && got.hour == 10u); /* 下周一 */
}

static void test_monthly_yearly_clamp(void)
{
    mos_cal_rule_t r;
    mos_cal_civil_t c;
    uint64_t now;
    uint64_t next;
    mos_cal_civil_t got;

    memset(&r, 0, sizeof(r));
    r.kind = MOS_CAL_MONTHLY;
    r.day = 31u;
    r.hour = 12u;

    /* 2024-01-31 12:00 已过 → 2 月钳到 29（闰年） */
    c.year = 2024u;
    c.month = 1u;
    c.day = 31u;
    c.hour = 12u;
    c.min = 0u;
    c.sec = 0u;
    CHECK(mos_cal_civil_to_utc(&c, 0, &now));
    CHECK(mos_cal_next_utc(&r, now, 0, &next));
    CHECK(mos_cal_utc_to_civil(next, 0, &got));
    CHECK(got.month == 2u && got.day == 29u && got.hour == 12u);

    r.kind = MOS_CAL_YEARLY;
    r.month = 2u;
    r.day = 29u;
    r.hour = 0u;
    /* 2025-01-01 → 下次非闰，钳到 2025-02-28；再往后才是 2028-02-29 */
    c.year = 2025u;
    c.month = 1u;
    c.day = 1u;
    c.hour = 0u;
    CHECK(mos_cal_civil_to_utc(&c, 0, &now));
    CHECK(mos_cal_next_utc(&r, now, 0, &next));
    CHECK(mos_cal_utc_to_civil(next, 0, &got));
    CHECK(got.year == 2025u && got.month == 2u && got.day == 28u);
}

int main(void)
{
    test_epoch_roundtrip();
    test_once_every();
    test_daily_weekly();
    test_monthly_yearly_clamp();
    puts("mos_calendar_selftest PASS");
    return 0;
}

#endif /* MOS_COMMON_ENABLE_CALENDAR */
