/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_sampler.h"

#if MOS_COMMON_ENABLE_SAMPLER

#include <stddef.h>
#include <limits.h>

bool mos_sampler_init(mos_sampler_t *s, mos_sampler_slot_t *slots,
                      uint8_t capacity)
{
    uint8_t i;

    if((s == NULL) || (slots == NULL) || (capacity == 0u) ||
       (capacity > MOS_SAMPLER_MAX_SLOTS))
    {
        return false;
    }
    s->slots = slots;
    s->capacity = capacity;
    for(i = 0u; i < capacity; i++)
    {
        slots[i].period_ms = 0u;
        slots[i].next_due_ms = 0u;
        slots[i].enabled = 0u;
    }
    return true;
}

bool mos_sampler_set_period(mos_sampler_t *s, uint8_t id, uint32_t period_ms,
                            uint32_t now_ms)
{
    if((s == NULL) || (s->slots == NULL) || (id >= s->capacity) ||
       ((period_ms != 0u) && (period_ms > (uint32_t)INT32_MAX)))
    {
        return false;
    }
    s->slots[id].period_ms = period_ms;
    if(period_ms == 0u)
    {
        s->slots[id].enabled = 0u;
        return true;
    }
    s->slots[id].enabled = 1u;
    s->slots[id].next_due_ms = now_ms; /* 立即到期一次 */
    return true;
}

bool mos_sampler_enable(mos_sampler_t *s, uint8_t id, bool on, uint32_t now_ms)
{
    if((s == NULL) || (s->slots == NULL) || (id >= s->capacity))
    {
        return false;
    }
    if(!on)
    {
        s->slots[id].enabled = 0u;
        return true;
    }
    if(s->slots[id].period_ms == 0u)
    {
        return false;
    }
    s->slots[id].enabled = 1u;
    s->slots[id].next_due_ms = now_ms;
    return true;
}

uint8_t mos_sampler_poll(mos_sampler_t *s, uint32_t now_ms, uint32_t *due_mask)
{
    uint8_t i;
    uint8_t n = 0u;
    uint32_t mask = 0u;

    if((s == NULL) || (s->slots == NULL))
    {
        if(due_mask != NULL)
        {
            *due_mask = 0u;
        }
        return 0u;
    }
    for(i = 0u; i < s->capacity; i++)
    {
        mos_sampler_slot_t *slot = &s->slots[i];
        if((slot->enabled == 0u) || (slot->period_ms == 0u))
        {
            continue;
        }
        if((int32_t)(now_ms - slot->next_due_ms) >= 0)
        {
            /* 按计划 O(1) 对齐推进，避免长时间阻塞后逐周期循环卡顿 */
            uint32_t elapsed = (uint32_t)(now_ms - slot->next_due_ms);
            uint32_t steps = (elapsed / slot->period_ms) + 1u;
            slot->next_due_ms += steps * slot->period_ms;
            mask |= (1u << i);
            n++;
        }
    }
    if(due_mask != NULL)
    {
        *due_mask = mask;
    }
    return n;
}

#else

typedef int mos_sampler_unused_t;

#endif /* MOS_COMMON_ENABLE_SAMPLER */
