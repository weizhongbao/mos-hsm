/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_power_gate.h"

#if MOS_COMMON_ENABLE_POWER_GATE

#include <stddef.h>

bool mos_power_gate_init(mos_power_gate_t *g, uint8_t capacity)
{
    if((g == NULL) || (capacity == 0u) ||
       (capacity > MOS_POWER_GATE_MAX_SLOTS))
    {
        return false;
    }
    g->hold_mask = 0u;
    g->sticky_mask = 0u;
    g->capacity = capacity;
    return true;
}

bool mos_power_gate_hold(mos_power_gate_t *g, uint8_t id)
{
    uint32_t bit;

    if((g == NULL) || (id >= g->capacity))
    {
        return false;
    }
    bit = (1u << id);
    g->hold_mask |= bit;
    g->sticky_mask |= bit;
    return true;
}

bool mos_power_gate_release(mos_power_gate_t *g, uint8_t id)
{
    if((g == NULL) || (id >= g->capacity))
    {
        return false;
    }
    g->hold_mask &= ~(1u << id);
    return true;
}

bool mos_power_gate_can_sleep(const mos_power_gate_t *g)
{
    if(g == NULL)
    {
        return false;
    }
    return g->hold_mask == 0u;
}

uint32_t mos_power_gate_hold_mask(const mos_power_gate_t *g)
{
    return (g != NULL) ? g->hold_mask : 0u;
}

uint32_t mos_power_gate_sticky_mask(const mos_power_gate_t *g)
{
    return (g != NULL) ? g->sticky_mask : 0u;
}

void mos_power_gate_clear_sticky(mos_power_gate_t *g)
{
    if(g != NULL)
    {
        g->sticky_mask = 0u;
    }
}

#else

typedef int mos_power_gate_unused_t;

#endif /* MOS_COMMON_ENABLE_POWER_GATE */
