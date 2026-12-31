/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * DMA 双半区：状态机 FREE→READY→HELD→FREE；序号保证按发布序交付。
 * 原子封装见下方 pp_*；无原子编译器时退化为 volatile + 内存屏障。
 */
#include "mos_ping_pong.h"

#if MOS_COMMON_ENABLE_PING_PONG

#include <string.h>

#if defined(MOS_PP_CRIT_ENTER) && defined(MOS_PP_CRIT_EXIT)
#define MOS_PP_HAVE_ATOMIC 0
#elif (defined(__GNUC__) || defined(__clang__) || \
       (defined(__ARMCC_VERSION) && (__ARMCC_VERSION >= 6010050))) && \
      !defined(__ARM_ARCH_6M__) && !defined(__ARM_ARCH_8M_BASE__)
#define MOS_PP_HAVE_ATOMIC 1
#else
#define MOS_PP_HAVE_ATOMIC 0
#define MOS_PP_CRIT_ENTER(key_) uint32_t key_ = 0u; (void)(key_); MOS_COMMON_MEMORY_BARRIER()
#define MOS_PP_CRIT_EXIT(key_)  do { (void)(key_); MOS_COMMON_MEMORY_BARRIER(); } while(0)
#endif

/* ---- 半区状态原子读写 ---- */

static uint32_t pp_load_u32(const volatile uint32_t *p)
{
#if MOS_PP_HAVE_ATOMIC
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#else
    uint32_t v = *p;
    MOS_COMMON_MEMORY_BARRIER();
    return v;
#endif
}

static uint32_t pp_load_relaxed_u32(const volatile uint32_t *p)
{
#if MOS_PP_HAVE_ATOMIC
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#else
    return *p;
#endif
}

static void pp_store_relaxed_u32(volatile uint32_t *p, uint32_t v)
{
#if MOS_PP_HAVE_ATOMIC
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#else
    *p = v;
#endif
}

static uint32_t pp_exchange_u32(volatile uint32_t *p, uint32_t v)
{
#if MOS_PP_HAVE_ATOMIC
    return __atomic_exchange_n(p, v, __ATOMIC_ACQ_REL);
#else
    uint32_t old;
    MOS_PP_CRIT_ENTER(pp_key_);
    old = *p;
    *p = v;
    MOS_PP_CRIT_EXIT(pp_key_);
    return old;
#endif
}

static bool pp_cas_u32(volatile uint32_t *p, uint32_t *expected, uint32_t desired)
{
#if MOS_PP_HAVE_ATOMIC
    return __atomic_compare_exchange_n(p, expected, desired, false,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
#else
    bool ok = false;
    MOS_PP_CRIT_ENTER(pp_key_);
    if(*p != *expected)
    {
        *expected = *p;
    }
    else
    {
        *p = desired;
        ok = true;
    }
    MOS_PP_CRIT_EXIT(pp_key_);
    return ok;
#endif
}

static void pp_fetch_add_u32(volatile uint32_t *p, uint32_t add)
{
#if MOS_PP_HAVE_ATOMIC
    (void)__atomic_fetch_add(p, add, __ATOMIC_RELAXED);
#else
    {
        uint32_t cur;
        MOS_PP_CRIT_ENTER(pp_key_);
        cur = *p;
        if(cur <= (UINT32_MAX - add))
        {
            *p = cur + add;
        }
        else
        {
            *p = UINT32_MAX;
        }
        MOS_PP_CRIT_EXIT(pp_key_);
    }
#endif
}

bool mos_ping_pong_init(mos_ping_pong_t *pp, void *memory,
                        uint32_t half_size_bytes)
{
    if((pp == NULL) || (memory == NULL) || (half_size_bytes == 0u))
    {
        return false;
    }
    memset(pp, 0, sizeof(*pp));
    pp->memory = (uint8_t *)memory;
    pp->half_size_bytes = half_size_bytes;
    pp->half_state[0] = MOS_PING_PONG_FREE;
    pp->half_state[1] = MOS_PING_PONG_FREE;
    return true;
}

void mos_ping_pong_reset(mos_ping_pong_t *pp)
{
    if(pp == NULL)
    {
        return;
    }
    pp->half_state[0] = MOS_PING_PONG_FREE;
    pp->half_state[1] = MOS_PING_PONG_FREE;
    pp->ready_sequence[0] = 0u;
    pp->ready_sequence[1] = 0u;
    pp->next_sequence = 0u;
    pp->overrun_count = 0u;
    pp->held_half = 0u;
    pp->dma_half = 0u;
}

void *mos_ping_pong_dma_area(mos_ping_pong_t *pp)
{
    return (pp == NULL) ? NULL : (void *)pp->memory;
}

uint32_t mos_ping_pong_half_size_bytes(const mos_ping_pong_t *pp)
{
    return (pp == NULL) ? 0u : pp->half_size_bytes;
}

void *mos_ping_pong_current_dma_target(mos_ping_pong_t *pp)
{
    if((pp == NULL) || (pp->memory == NULL))
    {
        return NULL;
    }
    return pp->memory + (size_t)pp->dma_half * (size_t)pp->half_size_bytes;
}

void mos_ping_pong_mark_ready(mos_ping_pong_t *pp, uint32_t half_index)
{
    uint32_t old_state;
    uint32_t seq;

    if((pp == NULL) || (half_index >= 2u))
    {
        return;
    }

    seq = pp->next_sequence++;
    /* 先写序号，再 exchange 发布 READY，消费者 acquire 后可读完整元数据。 */
    pp_store_relaxed_u32(&pp->ready_sequence[half_index], seq);
    MOS_COMMON_MEMORY_BARRIER();
    old_state = pp_exchange_u32(&pp->half_state[half_index], MOS_PING_PONG_READY);
    if(old_state != MOS_PING_PONG_FREE)
    {
        pp_fetch_add_u32(&pp->overrun_count, 1u);
    }
}

void *mos_ping_pong_swap_from_isr(mos_ping_pong_t *pp)
{
    uint32_t finished;
    uint32_t next;

    if((pp == NULL) || (pp->memory == NULL))
    {
        return NULL;
    }
    finished = pp->dma_half;
    next = finished ^ 1u;
    mos_ping_pong_mark_ready(pp, finished);
    pp->dma_half = next;
    return pp->memory + (size_t)next * (size_t)pp->half_size_bytes;
}

bool mos_ping_pong_acquire_ready(mos_ping_pong_t *pp, void **data)
{
    uint32_t first;
    uint32_t second;
    uint32_t selected;
    uint32_t expected;
    uint32_t seq0;
    uint32_t seq1;

    if((pp == NULL) || (pp->memory == NULL))
    {
        return false;
    }

    first = pp_load_u32(&pp->half_state[0]);
    second = pp_load_u32(&pp->half_state[1]);
    if((first != MOS_PING_PONG_READY) && (second != MOS_PING_PONG_READY))
    {
        return false;
    }

    if((first == MOS_PING_PONG_READY) && (second == MOS_PING_PONG_READY))
    {
        seq0 = pp_load_relaxed_u32(&pp->ready_sequence[0]);
        seq1 = pp_load_relaxed_u32(&pp->ready_sequence[1]);
        /* 无符号差：较小序号更早发布。 */
        selected = ((int32_t)(seq0 - seq1) < 0) ? 0u : 1u;
    }
    else
    {
        selected = (first == MOS_PING_PONG_READY) ? 0u : 1u;
    }

    expected = MOS_PING_PONG_READY;
    if(!pp_cas_u32(&pp->half_state[selected], &expected, MOS_PING_PONG_HELD))
    {
        return false;
    }

    pp->held_half = selected;
    if(data != NULL)
    {
        *data = pp->memory + (size_t)selected * (size_t)pp->half_size_bytes;
    }
    return true;
}

void mos_ping_pong_release(mos_ping_pong_t *pp)
{
    uint32_t expected;

    if(pp == NULL)
    {
        return;
    }
    expected = MOS_PING_PONG_HELD;
    (void)pp_cas_u32(&pp->half_state[pp->held_half], &expected,
                     MOS_PING_PONG_FREE);
}

uint32_t mos_ping_pong_overrun_count(const mos_ping_pong_t *pp)
{
    if(pp == NULL)
    {
        return 0u;
    }
    return pp_load_relaxed_u32(&pp->overrun_count);
}

#endif /* MOS_COMMON_ENABLE_PING_PONG */
