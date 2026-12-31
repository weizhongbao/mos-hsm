/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_battery.h"

#if MOS_COMMON_ENABLE_BATTERY

#include <stddef.h>

static bool priv_table_ok(const mos_batt_point_t *points, uint8_t count)
{
    uint8_t i;

    if((points == NULL) || (count < 2u))
    {
        return false;
    }
    for(i = 0u; i < count; i++)
    {
        if(points[i].percent > 100u)
        {
            return false;
        }
    }
    for(i = 1u; i < count; i++)
    {
        if(points[i].mv >= points[i - 1u].mv)
        {
            return false;
        }
        if(points[i].percent >= points[i - 1u].percent)
        {
            return false;
        }
    }
    return true;
}

uint8_t mos_battery_lookup(const mos_batt_point_t *points, uint8_t count,
                           uint16_t mv)
{
    uint8_t i;
    uint32_t span_mv;
    uint32_t span_pct;
    uint32_t num;

    if(!priv_table_ok(points, count))
    {
        return 0xFFu;
    }
    if(mv >= points[0].mv)
    {
        return points[0].percent;
    }
    if(mv <= points[count - 1u].mv)
    {
        return points[count - 1u].percent;
    }
    for(i = 1u; i < count; i++)
    {
        if(mv >= points[i].mv)
        {
            span_mv = (uint32_t)points[i - 1u].mv - (uint32_t)points[i].mv;
            span_pct =
                (uint32_t)points[i - 1u].percent - (uint32_t)points[i].percent;
            if(span_mv == 0u)
            {
                return points[i].percent;
            }
            num = (uint32_t)mv - (uint32_t)points[i].mv;
            return (uint8_t)((uint32_t)points[i].percent +
                             ((num * span_pct) / span_mv));
        }
    }
    return points[count - 1u].percent;
}

/* 向 target 靠近，速率 max_ppt_per_s；accum 保留不足 1 百分点的时间余量。 */
static uint8_t priv_slew_toward(uint8_t cur, uint8_t target, uint8_t max_ppt_per_s,
                                uint32_t dt_ms, uint16_t *accum_ms)
{
    uint32_t credit;
    uint32_t allow;
    uint32_t gap;

    /* cur/target 均不超过 100%，dt_ms >= 100s 时步长必已覆盖全量程，提前防乘法回绕。 */
    if((max_ppt_per_s == 0u) || (cur == target) || (dt_ms >= 100000u))
    {
        *accum_ms = 0u;
        return target;
    }

    credit = ((uint32_t)max_ppt_per_s * dt_ms) + (uint32_t)(*accum_ms);
    allow = credit / 1000u;
    *accum_ms = (uint16_t)(credit % 1000u);
    if(allow == 0u)
    {
        return cur;
    }

    if(target > cur)
    {
        gap = (uint32_t)target - (uint32_t)cur;
        if(allow >= gap)
        {
            *accum_ms = 0u;
            return target;
        }
        return (uint8_t)(cur + (uint8_t)allow);
    }

    gap = (uint32_t)cur - (uint32_t)target;
    if(allow >= gap)
    {
        *accum_ms = 0u;
        return target;
    }
    return (uint8_t)(cur - (uint8_t)allow);
}

bool mos_battery_init(mos_battery_t *b, const mos_batt_cfg_t *cfg)
{
    if((b == NULL) || (cfg == NULL) || !priv_table_ok(cfg->points, cfg->count) ||
       (cfg->filter_shift > 15u))
    {
        return false;
    }
    b->cfg = *cfg;
    mos_battery_reset(b);
    return true;
}

void mos_battery_reset(mos_battery_t *b)
{
    if(b == NULL)
    {
        return;
    }
    b->filt_mv = 0;
    b->last_ms = 0u;
    b->rise_accum_ms = 0u;
    b->fall_accum_ms = 0u;
    b->percent = 0u;
    b->has_filt = 0u;
    b->has_pct = 0u;
}

uint8_t mos_battery_feed(mos_battery_t *b, uint16_t mv, bool charging,
                         uint32_t now_ms)
{
    int32_t x;
    int32_t y;
    uint8_t raw;
    uint8_t target;
    uint32_t dt_ms;

    if(b == NULL)
    {
        return 0xFFu;
    }

    x = (int32_t)mv;
    if(b->has_filt == 0u)
    {
        b->filt_mv = x;
        b->has_filt = 1u;
    }
    else if(b->cfg.filter_shift == 0u)
    {
        b->filt_mv = x;
    }
    else
    {
        y = b->filt_mv;
        b->filt_mv = y + ((x - y) >> b->cfg.filter_shift);
    }

    if(b->filt_mv < 0)
    {
        b->filt_mv = 0;
    }
    if(b->filt_mv > 65535)
    {
        b->filt_mv = 65535;
    }

    raw = mos_battery_lookup(b->cfg.points, b->cfg.count, (uint16_t)b->filt_mv);
    if(raw == 0xFFu)
    {
        return 0xFFu;
    }

    if(b->has_pct == 0u)
    {
        b->percent = raw;
        b->has_pct = 1u;
        b->last_ms = now_ms;
        b->rise_accum_ms = 0u;
        b->fall_accum_ms = 0u;
        return b->percent;
    }

    dt_ms = now_ms - b->last_ms; /* 无符号，允许回绕 */
    b->last_ms = now_ms;

    if(charging)
    {
        target = (raw > b->percent) ? raw : b->percent;
        b->fall_accum_ms = 0u;
        b->percent = priv_slew_toward(b->percent, target,
                                      b->cfg.max_rise_ppt_per_s, dt_ms,
                                      &b->rise_accum_ms);
    }
    else
    {
        target = (raw < b->percent) ? raw : b->percent;
        b->rise_accum_ms = 0u;
        b->percent = priv_slew_toward(b->percent, target,
                                      b->cfg.max_fall_ppt_per_s, dt_ms,
                                      &b->fall_accum_ms);
    }
    return b->percent;
}

uint8_t mos_battery_percent(const mos_battery_t *b)
{
    return (b != NULL) ? b->percent : 0u;
}

int32_t mos_battery_filt_mv(const mos_battery_t *b)
{
    return (b != NULL) ? b->filt_mv : 0;
}

#else

typedef int mos_battery_unused_t;

#endif /* MOS_COMMON_ENABLE_BATTERY */
