/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"
#include "mos_prof.h"

#if MOS_ENABLE_PROF

#include "mos_port.h"

#include <string.h>

static mos_prof_ao_stats_t s_ao[MOS_MAX_AO + 1u];
static mos_prof_sample_t s_ring[MOS_PROF_OVERRUN_DEPTH];
static uint8_t s_ring_w;
static uint8_t s_ring_n;
static uint32_t s_threshold_us = MOS_PROF_THRESHOLD_US;
static uint32_t s_epoch;

MOS_PORT_WEAK void mos_prof_on_overrun(const mos_prof_sample_t *sample)
{
    (void)sample;
}

void mos_prof_set_threshold_us(uint32_t threshold_us)
{
    mos_crit_token_t key = mos_critical_enter_save();
    s_threshold_us = threshold_us;
    mos_critical_exit_restore(key);
}

uint32_t mos_prof_get_threshold_us(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    uint32_t th = s_threshold_us;
    mos_critical_exit_restore(key);
    return th;
}

uint32_t mos_prof_epoch(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    uint32_t epoch = s_epoch;
    mos_critical_exit_restore(key);
    return epoch;
}

void mos_prof_reset(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    memset(s_ao, 0, sizeof(s_ao));
    memset(s_ring, 0, sizeof(s_ring));
    s_ring_w = 0u;
    s_ring_n = 0u;
    s_epoch++;
    mos_critical_exit_restore(key);
}

void mos_prof_ao_snapshot(mos_prof_ao_stats_t *out)
{
    mos_crit_token_t key;

    if(out == NULL)
    {
        return;
    }
    key = mos_critical_enter_save();
    memcpy(out, s_ao, sizeof(s_ao));
    mos_critical_exit_restore(key);
}

uint8_t mos_prof_overrun_copy(mos_prof_sample_t *out, uint8_t cap)
{
    mos_crit_token_t key;
    uint8_t n;
    uint8_t start;
    uint8_t i;

    if((out == NULL) || (cap == 0u))
    {
        return 0u;
    }

    key = mos_critical_enter_save();
    n = s_ring_n;
    if(n > cap)
    {
        n = cap;
    }
    start = (uint8_t)((s_ring_w + MOS_PROF_OVERRUN_DEPTH - s_ring_n) %
                      MOS_PROF_OVERRUN_DEPTH);
    for(i = 0u; i < n; i++)
    {
        uint8_t idx = (uint8_t)((start + i) % MOS_PROF_OVERRUN_DEPTH);
        out[i] = s_ring[idx];
    }
    mos_critical_exit_restore(key);
    return n;
}

static void sat_add_u32(uint32_t *value, uint32_t add)
{
    if(*value > (UINT32_MAX - add))
    {
        *value = UINT32_MAX;
    }
    else
    {
        *value += add;
    }
}

void mos_prof_record_epoch(const mos_ao_t *ao, const mos_evt_t *evt,
                           uint32_t t0, uint32_t epoch)
{
    uint32_t t1;
    uint32_t cycles;
    uint32_t per_us;
    uint32_t us;
    mos_ao_id_t id;
    mos_sig_t sig;
    mos_crit_token_t key;
    mos_prof_sample_t overrun;
    uint8_t fire_overrun = 0u;

    if((ao == NULL) || (evt == NULL))
    {
        return;
    }

    t1 = mos_port_prof_now();
    cycles = t1 - t0;
    per_us = mos_port_prof_cycles_per_us();
    if(per_us == 0u)
    {
        return;
    }
    us = cycles / per_us;

    id = ao->prio;
    sig = evt->sig;
    if((id == 0u) || (id > MOS_MAX_AO))
    {
        return;
    }

    key = mos_critical_enter_save();
    if(s_epoch != epoch)
    {
        mos_critical_exit_restore(key);
        return;
    }
    {
        mos_prof_ao_stats_t *st = &s_ao[id];

        if(st->count != UINT32_MAX)
        {
            st->count++;
        }
        sat_add_u32(&st->sum_us, us);
        if(us >= st->max_us)
        {
            st->max_us = us;
            st->max_sig = sig;
        }

        if((s_threshold_us != 0u) && (us >= s_threshold_us))
        {
            overrun.ao = id;
            overrun.sig = sig;
            overrun.us = us;
            s_ring[s_ring_w] = overrun;
            s_ring_w = (uint8_t)((s_ring_w + 1u) % MOS_PROF_OVERRUN_DEPTH);
            if(s_ring_n < MOS_PROF_OVERRUN_DEPTH)
            {
                s_ring_n++;
            }
            fire_overrun = 1u;
        }
    }
    mos_critical_exit_restore(key);

    if(fire_overrun != 0u)
    {
        mos_prof_on_overrun(&overrun);
    }
}

void mos_prof_record(const mos_ao_t *ao, const mos_evt_t *evt, uint32_t t0)
{
    mos_prof_record_epoch(ao, evt, t0, mos_prof_epoch());
}

#endif /* MOS_ENABLE_PROF */
