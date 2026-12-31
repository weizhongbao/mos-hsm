/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_deadline.h"

#if MOS_COMMON_ENABLE_DEADLINE

#include <stddef.h>
#include <limits.h>

bool mos_deadline_init(mos_deadline_t *d, mos_deadline_slot_t *slots,
                       uint8_t capacity)
{
    uint8_t i;

    if((d == NULL) || (slots == NULL) || (capacity == 0u) ||
       (capacity > MOS_DEADLINE_MAX_SLOTS))
    {
        return false;
    }
    d->slots = slots;
    d->capacity = capacity;
    for(i = 0u; i < capacity; i++)
    {
        slots[i].armed = 0u;
        slots[i].deadline_ms = 0u;
    }
    return true;
}

bool mos_deadline_start(mos_deadline_t *d, uint8_t id, uint32_t now_ms,
                        uint32_t timeout_ms)
{
    if((d == NULL) || (d->slots == NULL) || (id >= d->capacity) ||
       (timeout_ms == 0u) || (timeout_ms > (uint32_t)INT32_MAX))
    {
        return false;
    }
    d->slots[id].deadline_ms = now_ms + timeout_ms;
    d->slots[id].armed = 1u;
    return true;
}

bool mos_deadline_cancel(mos_deadline_t *d, uint8_t id)
{
    if((d == NULL) || (d->slots == NULL) || (id >= d->capacity))
    {
        return false;
    }
    d->slots[id].armed = 0u;
    return true;
}

uint8_t mos_deadline_check(mos_deadline_t *d, uint32_t now_ms,
                           uint32_t *expired_mask)
{
    uint8_t i;
    uint8_t n = 0u;
    uint32_t mask = 0u;

    if((d == NULL) || (d->slots == NULL))
    {
        if(expired_mask != NULL)
        {
            *expired_mask = 0u;
        }
        return 0u;
    }
    for(i = 0u; i < d->capacity; i++)
    {
        if(d->slots[i].armed == 0u)
        {
            continue;
        }
        if((int32_t)(now_ms - d->slots[i].deadline_ms) >= 0)
        {
            d->slots[i].armed = 0u;
            mask |= (1u << i);
            n++;
        }
    }
    if(expired_mask != NULL)
    {
        *expired_mask = mask;
    }
    return n;
}

bool mos_deadline_is_armed(const mos_deadline_t *d, uint8_t id)
{
    if((d == NULL) || (d->slots == NULL) || (id >= d->capacity))
    {
        return false;
    }
    return d->slots[id].armed != 0u;
}

#else

typedef int mos_deadline_unused_t;

#endif /* MOS_COMMON_ENABLE_DEADLINE */
