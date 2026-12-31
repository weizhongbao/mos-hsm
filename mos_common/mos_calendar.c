/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_calendar.h"

#include <stddef.h>

#if MOS_COMMON_ENABLE_CALENDAR

/* ---- 公历日序（Howard Hinnant 公开算法，无浮点） ---- */

static bool priv_is_leap(int y)
{
    return ((y % 4) == 0) && (((y % 100) != 0) || ((y % 400) == 0));
}

static int priv_days_in_month(int y, int m)
{
    static const uint8_t mdays[12] =
        {31u, 28u, 31u, 30u, 31u, 30u, 31u, 31u, 30u, 31u, 30u, 31u};
    int d;

    if((m < 1) || (m > 12))
    {
        return 0;
    }
    d = (int)mdays[m - 1];
    if((m == 2) && priv_is_leap(y))
    {
        d = 29;
    }
    return d;
}

/* 日序：1970-01-01 → 0；可表示更大范围年。 */
static int64_t priv_days_from_civil(int y, unsigned m, unsigned d)
{
    y -= (m <= 2u) ? 1 : 0;
    {
        const int era = (y >= 0 ? y : y - 399) / 400;
        const unsigned yoe = (unsigned)(y - era * 400);
        const unsigned doy =
            (153u * (m > 2u ? (m - 3u) : (m + 9u)) + 2u) / 5u + d - 1u;
        const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
        return (int64_t)era * 146097 + (int64_t)doe - 719468;
    }
}

static void priv_civil_from_days(int64_t z, int *y, unsigned *m, unsigned *d)
{
    z += 719468;
    {
        const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
        const unsigned doe = (unsigned)(z - era * 146097);
        const unsigned yoe =
            (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
        const int64_t y_tmp = (int64_t)yoe + era * 400;
        const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
        const unsigned mp = (5u * doy + 2u) / 153u;
        int64_t y_full;
        *d = (unsigned)(doy - (153u * mp + 2u) / 5u + 1u);
        *m = mp < 10u ? mp + 3u : mp - 9u;
        y_full = (*m <= 2u) ? (y_tmp + 1) : y_tmp;
        *y = (y_full < -1) ? -1 : ((y_full > 65536) ? 65536 : (int)y_full);
    }
}

/* ISO 星期：周一=0 .. 周日=6。1970-01-01 是周四 → 与日序关系：(z+3)%7。 */
static unsigned priv_iso_wday_from_days(int64_t z)
{
    int64_t w = (z + 3) % 7;
    if(w < 0)
    {
        w += 7;
    }
    return (unsigned)w;
}

static bool priv_civil_fields_ok(const mos_cal_civil_t *c)
{
    int dim;

    if(c == NULL)
    {
        return false;
    }
    if((c->month < 1u) || (c->month > 12u) || (c->hour > 23u) ||
       (c->min > 59u) || (c->sec > 59u))
    {
        return false;
    }
    dim = priv_days_in_month((int)c->year, (int)c->month);
    if((dim <= 0) || (c->day < 1u) || ((int)c->day > dim))
    {
        return false;
    }
    return true;
}

static uint8_t priv_clamp_day(int y, int m, uint8_t day)
{
    int dim = priv_days_in_month(y, m);
    if(day < 1u)
    {
        return 1u;
    }
    if((int)day > dim)
    {
        return (uint8_t)dim;
    }
    return day;
}

bool mos_cal_civil_to_utc(const mos_cal_civil_t *local, int32_t offset_sec,
                          uint64_t *out_utc)
{
    int64_t days;
    int64_t local_sec;
    int64_t utc_sec;

    if((out_utc == NULL) || !priv_civil_fields_ok(local))
    {
        return false;
    }
    days = priv_days_from_civil((int)local->year, local->month, local->day);
    local_sec = days * 86400 +
                (int64_t)local->hour * 3600 +
                (int64_t)local->min * 60 +
                (int64_t)local->sec;
    utc_sec = local_sec - (int64_t)offset_sec;
    if(utc_sec < 0)
    {
        return false;
    }
    *out_utc = (uint64_t)utc_sec;
    return true;
}

bool mos_cal_utc_to_civil(uint64_t utc, int32_t offset_sec,
                          mos_cal_civil_t *out_local)
{
    int64_t local_sec;
    int64_t days;
    int64_t sod;
    int y;
    unsigned m;
    unsigned d;

    /* 65535-12-31T23:59:59Z = 23217003 * 86400 + 86399 = 2005949145599。 */
    const uint64_t max_local_sec = UINT64_C(2005949145599);
    uint64_t max_utc;

    if(out_local == NULL)
    {
        return false;
    }
    max_utc = (offset_sec < 0)
                  ? (max_local_sec + (uint64_t)(-(int64_t)offset_sec))
                  : ((max_local_sec >= (uint64_t)offset_sec)
                         ? (max_local_sec - (uint64_t)offset_sec)
                         : 0u);
    if(utc > max_utc)
    {
        return false;
    }
    local_sec = (int64_t)utc + (int64_t)offset_sec;
    if(local_sec < 0)
    {
        return false;
    }
    days = local_sec / 86400;
    sod = local_sec % 86400;
    priv_civil_from_days(days, &y, &m, &d);
    if((y < 0) || (y > 65535))
    {
        return false;
    }
    out_local->year = (uint16_t)y;
    out_local->month = (uint8_t)m;
    out_local->day = (uint8_t)d;
    out_local->hour = (uint8_t)(sod / 3600);
    out_local->min = (uint8_t)((sod % 3600) / 60);
    out_local->sec = (uint8_t)(sod % 60);
    return true;
}

bool mos_cal_rule_valid(const mos_cal_rule_t *rule)
{
    if(rule == NULL)
    {
        return false;
    }
    switch(rule->kind)
    {
    case MOS_CAL_ONCE:
        return true;
    case MOS_CAL_DAILY:
        return (rule->hour <= 23u) && (rule->min <= 59u) && (rule->sec <= 59u);
    case MOS_CAL_WEEKLY:
        return (rule->hour <= 23u) && (rule->min <= 59u) && (rule->sec <= 59u) &&
               ((rule->wday_mask & 0x7Fu) != 0u);
    case MOS_CAL_MONTHLY:
        return (rule->hour <= 23u) && (rule->min <= 59u) && (rule->sec <= 59u) &&
               (rule->day >= 1u) && (rule->day <= 31u);
    case MOS_CAL_YEARLY:
        return (rule->hour <= 23u) && (rule->min <= 59u) && (rule->sec <= 59u) &&
               (rule->month >= 1u) && (rule->month <= 12u) &&
               (rule->day >= 1u) && (rule->day <= 31u);
    case MOS_CAL_EVERY:
        return rule->interval_sec >= 1u;
    default:
        return false;
    }
}

static bool priv_local_hms_to_utc_on_day(int y, unsigned m, unsigned d,
                                         uint8_t hour, uint8_t min, uint8_t sec,
                                         int32_t offset_sec, uint64_t *out)
{
    mos_cal_civil_t c;

    c.year = (uint16_t)y;
    c.month = (uint8_t)m;
    c.day = (uint8_t)d;
    c.hour = hour;
    c.min = min;
    c.sec = sec;
    return mos_cal_civil_to_utc(&c, offset_sec, out);
}

static bool priv_next_daily(const mos_cal_rule_t *rule, uint64_t now_utc,
                            int32_t offset_sec, uint64_t *out_next)
{
    mos_cal_civil_t loc;
    uint64_t cand;
    int64_t z;
    int y;
    unsigned m;
    unsigned d;
    int i;

    if(!mos_cal_utc_to_civil(now_utc, offset_sec, &loc))
    {
        return false;
    }
    if(!priv_local_hms_to_utc_on_day((int)loc.year, loc.month, loc.day,
                                     rule->hour, rule->min, rule->sec,
                                     offset_sec, &cand))
    {
        return false;
    }
    if(cand > now_utc)
    {
        *out_next = cand;
        return true;
    }
    z = priv_days_from_civil((int)loc.year, loc.month, loc.day) + 1;
    for(i = 0; i < 2; i++)
    {
        priv_civil_from_days(z + i, &y, &m, &d);
        if(!priv_local_hms_to_utc_on_day(y, m, d, rule->hour, rule->min,
                                         rule->sec, offset_sec, &cand))
        {
            return false;
        }
        if(cand > now_utc)
        {
            *out_next = cand;
            return true;
        }
    }
    return false;
}

static bool priv_next_weekly(const mos_cal_rule_t *rule, uint64_t now_utc,
                             int32_t offset_sec, uint64_t *out_next)
{
    mos_cal_civil_t loc;
    int64_t z0;
    int i;
    uint8_t mask = (uint8_t)(rule->wday_mask & 0x7Fu);

    if(!mos_cal_utc_to_civil(now_utc, offset_sec, &loc))
    {
        return false;
    }
    z0 = priv_days_from_civil((int)loc.year, loc.month, loc.day);
    for(i = 0; i < 8; i++)
    {
        int64_t z = z0 + i;
        unsigned w = priv_iso_wday_from_days(z);
        int y;
        unsigned m;
        unsigned d;
        uint64_t cand;

        if(((mask >> w) & 1u) == 0u)
        {
            continue;
        }
        priv_civil_from_days(z, &y, &m, &d);
        if(!priv_local_hms_to_utc_on_day(y, m, d, rule->hour, rule->min,
                                         rule->sec, offset_sec, &cand))
        {
            return false;
        }
        if(cand > now_utc)
        {
            *out_next = cand;
            return true;
        }
    }
    return false;
}

static bool priv_next_monthly(const mos_cal_rule_t *rule, uint64_t now_utc,
                              int32_t offset_sec, uint64_t *out_next)
{
    mos_cal_civil_t loc;
    int y;
    int m;
    int k;
    uint64_t cand;

    if(!mos_cal_utc_to_civil(now_utc, offset_sec, &loc))
    {
        return false;
    }
    y = (int)loc.year;
    m = (int)loc.month;
    for(k = 0; k < 14; k++)
    {
        uint8_t day = priv_clamp_day(y, m, rule->day);
        if(!priv_local_hms_to_utc_on_day(y, (unsigned)m, day, rule->hour,
                                         rule->min, rule->sec, offset_sec,
                                         &cand))
        {
            return false;
        }
        if(cand > now_utc)
        {
            *out_next = cand;
            return true;
        }
        m++;
        if(m > 12)
        {
            m = 1;
            y++;
        }
    }
    return false;
}

static bool priv_next_yearly(const mos_cal_rule_t *rule, uint64_t now_utc,
                             int32_t offset_sec, uint64_t *out_next)
{
    mos_cal_civil_t loc;
    int y;
    int k;
    uint64_t cand;

    if(!mos_cal_utc_to_civil(now_utc, offset_sec, &loc))
    {
        return false;
    }
    y = (int)loc.year;
    for(k = 0; k < 3; k++)
    {
        uint8_t day = priv_clamp_day(y, (int)rule->month, rule->day);
        if(!priv_local_hms_to_utc_on_day(y, rule->month, day, rule->hour,
                                         rule->min, rule->sec, offset_sec,
                                         &cand))
        {
            return false;
        }
        if(cand > now_utc)
        {
            *out_next = cand;
            return true;
        }
        y++;
    }
    return false;
}

static bool priv_next_every(const mos_cal_rule_t *rule, uint64_t now_utc,
                            uint64_t *out_next)
{
    uint64_t interval = rule->interval_sec;
    uint64_t anchor = rule->anchor_utc;
    uint64_t n;
    uint64_t next;

    if(now_utc < anchor)
    {
        /* 尚未到锚点：下一次即锚点（若 now < anchor，锚点已 > now） */
        *out_next = anchor;
        return true;
    }
    n = (now_utc - anchor) / interval;
    next = anchor + (n + 1u) * interval;
    if(next <= now_utc)
    {
        /* 防御溢出/贴边 */
        if(n == UINT64_MAX / interval)
        {
            return false;
        }
        next = anchor + (n + 2u) * interval;
        if(next <= now_utc)
        {
            return false;
        }
    }
    *out_next = next;
    return true;
}

bool mos_cal_next_utc(const mos_cal_rule_t *rule, uint64_t now_utc,
                      int32_t offset_sec, uint64_t *out_next)
{
    if((out_next == NULL) || !mos_cal_rule_valid(rule))
    {
        return false;
    }
    switch(rule->kind)
    {
    case MOS_CAL_ONCE:
        if(rule->once_utc > now_utc)
        {
            *out_next = rule->once_utc;
            return true;
        }
        return false;
    case MOS_CAL_DAILY:
        return priv_next_daily(rule, now_utc, offset_sec, out_next);
    case MOS_CAL_WEEKLY:
        return priv_next_weekly(rule, now_utc, offset_sec, out_next);
    case MOS_CAL_MONTHLY:
        return priv_next_monthly(rule, now_utc, offset_sec, out_next);
    case MOS_CAL_YEARLY:
        return priv_next_yearly(rule, now_utc, offset_sec, out_next);
    case MOS_CAL_EVERY:
        return priv_next_every(rule, now_utc, out_next);
    default:
        return false;
    }
}

#else /* !MOS_COMMON_ENABLE_CALENDAR */

typedef int mos_calendar_unused_t;

#endif /* MOS_COMMON_ENABLE_CALENDAR */
