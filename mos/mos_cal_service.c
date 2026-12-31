/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_cal_service.h"

#if MOS_ENABLE_CAL_SERVICE

#include <stddef.h>

static bool priv_post_slot(const mos_cal_slot_t *slot)
{
    if((slot == NULL) || (slot->ao == NULL))
    {
        return false;
    }
    if(slot->post_mode == MOS_CAL_POST_LATEST)
    {
        return mos_post_latest(slot->ao, slot->sig, slot->arg, NULL);
    }
    return mos_post(slot->ao, slot->sig, slot->arg, NULL);
}

static void priv_recompute_earliest(mos_cal_service_t *svc)
{
    uint8_t i;
    uint8_t any = 0u;
    uint64_t best = 0u;

    for(i = 0u; i < svc->slot_count; i++)
    {
        const mos_cal_slot_t *s = &svc->slots[i];
        if((s->enabled == 0u) || (s->next_valid == 0u))
        {
            continue;
        }
        if((any == 0u) || (s->next_utc < best))
        {
            best = s->next_utc;
            any = 1u;
        }
    }
    svc->earliest_valid = any;
    svc->earliest_next_utc = best;
}

static void priv_cancel_soft(mos_cal_service_t *svc)
{
    if(svc->soft_armed != 0u)
    {
        (void)mos_time_cancel(svc->soft_id);
        svc->soft_id = 0u;
        svc->soft_armed = 0u;
    }
}

static void priv_arm_soft(mos_cal_service_t *svc, uint64_t now_utc)
{
    uint64_t delta_sec;
    uint32_t delay_ms;
    mos_timer_id_t id;

    priv_cancel_soft(svc);
    if((svc->kick_ao == NULL) || (svc->earliest_valid == 0u))
    {
        return;
    }
    if(svc->earliest_next_utc <= now_utc)
    {
        return;
    }
    delta_sec = svc->earliest_next_utc - now_utc;
    /* 软定时只覆盖半环内；更远交给 RTC。 */
    if(delta_sec > ((uint64_t)MOS_MAX_DELAY_MS / 1000u))
    {
        return;
    }
    delay_ms = (uint32_t)(delta_sec * 1000u);
    id = mos_post_later(svc->kick_ao, delay_ms, svc->kick_sig, 0u, NULL);
    if(id != 0u)
    {
        svc->soft_id = id;
        svc->soft_armed = 1u;
    }
}

static void priv_arm_rtc(mos_cal_service_t *svc)
{
    if(svc->port == NULL)
    {
        return;
    }
    if(svc->earliest_valid == 0u)
    {
        if(svc->port->disarm_rtc_alarm != NULL)
        {
            svc->port->disarm_rtc_alarm();
        }
        return;
    }
    if(svc->port->arm_rtc_alarm != NULL)
    {
        (void)svc->port->arm_rtc_alarm(svc->earliest_next_utc);
    }
}

static bool priv_refresh_next(mos_cal_slot_t *slot, uint64_t now_utc,
                              int32_t offset_sec)
{
    uint64_t next;
    if(!mos_cal_next_utc(&slot->rule, now_utc, offset_sec, &next))
    {
        slot->next_valid = 0u;
        return false;
    }
    slot->next_utc = next;
    slot->next_valid = 1u;
    return true;
}

bool mos_cal_service_init(mos_cal_service_t *svc, mos_cal_slot_t *slots,
                          uint8_t slot_count, const mos_cal_port_t *port)
{
    uint8_t i;

    if((svc == NULL) || (slots == NULL) || (slot_count == 0u) ||
       (port == NULL) || (port->now_utc == NULL) ||
       (port->utc_offset_sec == NULL))
    {
        return false;
    }
    svc->slots = slots;
    svc->slot_count = slot_count;
    svc->port = port;
    svc->earliest_valid = 0u;
    svc->earliest_next_utc = 0u;
    svc->kick_ao = NULL;
    svc->kick_sig = 0u;
    svc->soft_id = 0u;
    svc->soft_armed = 0u;
    for(i = 0u; i < slot_count; i++)
    {
        slots[i].next_valid = 0u;
        slots[i].next_utc = 0u;
    }
    return true;
}

bool mos_cal_service_set_enabled(mos_cal_service_t *svc, uint8_t index,
                                 bool enabled)
{
    mos_cal_slot_t *slot;
    uint64_t now;
    int32_t off;

    if((svc == NULL) || (index >= svc->slot_count))
    {
        return false;
    }
    slot = &svc->slots[index];
    slot->enabled = enabled ? 1u : 0u;
    if(!enabled)
    {
        slot->next_valid = 0u;
        priv_recompute_earliest(svc);
        return true;
    }
    if(!mos_cal_rule_valid(&slot->rule))
    {
        slot->enabled = 0u;
        return false;
    }
    now = svc->port->now_utc();
    off = svc->port->utc_offset_sec();
    (void)priv_refresh_next(slot, now, off);
    priv_recompute_earliest(svc);
    return true;
}

void mos_cal_service_sync(mos_cal_service_t *svc)
{
    uint8_t i;
    uint64_t now;
    int32_t off;

    if((svc == NULL) || (svc->port == NULL))
    {
        return;
    }
    now = svc->port->now_utc();
    off = svc->port->utc_offset_sec();

    for(i = 0u; i < svc->slot_count; i++)
    {
        mos_cal_slot_t *slot = &svc->slots[i];

        if(slot->enabled == 0u)
        {
            continue;
        }
        if(slot->next_valid == 0u)
        {
            (void)priv_refresh_next(slot, now, off);
            continue;
        }
        if(now < slot->next_utc)
        {
            uint64_t expect;

            /*
             * 墙钟被拨回/乱跳时，缓存的 next 可能已不是“相对 now 的下一次”。
             * 只重算、不投递，避免把合法未来闹钟误触发。
             */
            if(!mos_cal_next_utc(&slot->rule, now, off, &expect))
            {
                slot->next_valid = 0u;
            }
            else if(expect != slot->next_utc)
            {
                slot->next_utc = expect;
                slot->next_valid = 1u;
            }
            continue;
        }
        /* 已到期 */
        if((now == slot->next_utc) ||
           (slot->miss_policy == MOS_CAL_MISS_FIRE_ONCE))
        {
            (void)priv_post_slot(slot);
        }
        (void)priv_refresh_next(slot, now, off);
    }

    priv_recompute_earliest(svc);
    priv_arm_soft(svc, now);
    priv_arm_rtc(svc);
}

bool mos_cal_service_set_soft_kick(mos_cal_service_t *svc, mos_ao_t *ao,
                                   mos_sig_t sig)
{
    if(svc == NULL)
    {
        return false;
    }
    priv_cancel_soft(svc);
    svc->kick_ao = ao;
    svc->kick_sig = sig;
    if((ao != NULL) && (svc->port != NULL))
    {
        priv_arm_soft(svc, svc->port->now_utc());
    }
    return true;
}

bool mos_cal_service_next_wake_utc(const mos_cal_service_t *svc,
                                   uint64_t *out_utc)
{
    if((svc == NULL) || (out_utc == NULL) || (svc->earliest_valid == 0u))
    {
        return false;
    }
    *out_utc = svc->earliest_next_utc;
    return true;
}

uint32_t mos_cal_service_seconds_until(const mos_cal_service_t *svc,
                                       uint64_t now_utc)
{
    uint64_t delta;

    if((svc == NULL) || (svc->earliest_valid == 0u))
    {
        return UINT32_MAX;
    }
    if(svc->earliest_next_utc <= now_utc)
    {
        return 0u;
    }
    delta = svc->earliest_next_utc - now_utc;
    if(delta > (uint64_t)UINT32_MAX)
    {
        return UINT32_MAX;
    }
    return (uint32_t)delta;
}

#else /* !MOS_ENABLE_CAL_SERVICE */

typedef int mos_cal_service_unused_t;

#endif /* MOS_ENABLE_CAL_SERVICE */
