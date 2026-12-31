/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * ============================================================
 * MOS 抢占式调度器（PREEMPT，mos_preempt.c）
 * ============================================================
 *
 * 核心对象 s_preempt（act_prio + act_thre + lock_ceil + int_nest + act_nest）：
 *   - priv_sched / priv_activate：选最高就绪 prio 并同步嵌套运行 AO
 *   - 任务上下文 post 成功后可立即激活（mos_priv_sched_kick）
 *   - ISR 内 post_isr 只入队；激活推迟到最外层 mos_isr_exit
 *
 * “抢占”不是线程切换，而是在同一执行流内按优先级嵌套激活更高优先级 AO，
 * 直到没有足够高的就绪对象；每个事件仍是 RTC。因此应用要接受：
 * 某些 API 返回时，系统状态可能已经因为刚才投递的事件而发生变化。
 * 就绪位图与 AO 表由 mos_core.c 维护。
 * ============================================================
 */
#include "mos.h"
#include "mos_internal.h"

#include <string.h>

#if MOS_KERNEL == MOS_KERNEL_PREEMPT

typedef struct {
    uint8_t act_prio;   /* 当前正在运行的 AO 优先级；0 表示 idle */
    uint8_t next_prio;  /* priv_sched() 选中、等待 priv_activate() 运行的 AO */
    uint8_t act_thre;   /* 当前运行 AO 的抢占阈值 */
    uint8_t lock_ceil;  /* 调度锁 ceiling：优先级 <= 该值的 AO 暂不运行 */
    uint8_t int_nest;   /* ISR 嵌套计数；非 0 时推迟激活 */
    uint8_t act_nest;   /* 同步抢占嵌套层数，含当前激活帧 */
} mos_preempt_t;

static mos_preempt_t s_preempt; /* 调度器运行状态 */

/* 见 mos_internal.h：清空调度器运行状态（激活/阈值/锁/嵌套计数）。 */
void mos_priv_sched_init(void)
{
    memset(&s_preempt, 0, sizeof(s_preempt));
}

/* 见 mos_internal.h：是否处在 ISR 嵌套内，即 post_isr 类接口是否可用。 */
bool mos_priv_isr_post_ok(void)
{
    return s_preempt.int_nest != 0u;
}

/* 当前最高就绪优先级；调用方保证 mos_priv_ready_set 非 0。 */
static uint8_t priv_ready_max(void)
{
    return (uint8_t)(MOS_PORT_MSB32(mos_priv_ready_set) + 1u);
}

/* 调度判断（持锁调用）：
 * - 选最高优先级就绪 AO；只有高于当前阈值 act_thre 且高于 lock_ceil 时才允许抢占
 * - 返回非 0 表示可以运行该优先级，同时写入 next_prio；只做判断，不分发事件
 */
static uint8_t priv_sched(void)
{
    uint8_t p;

    if(mos_priv_ready_set == 0u)
    {
        return 0u;
    }
    p = priv_ready_max();
    if((p <= s_preempt.act_thre) || (p <= s_preempt.lock_ceil))
    {
        return 0u;
    }
    s_preempt.next_prio = p;
    return p;
}

/* 单次事件分发结束后的后续调度判断（持锁调用）：
 * pthre_in 是进入本层激活前的阈值，用于恢复到外层语境继续判断；
 * 返回高于 pthre_in 与 lock_ceil 的下一候选 prio，没有则返回 0。 */
static uint8_t priv_sched_after_dispatch(uint8_t pthre_in)
{
    uint8_t p;

    if(mos_priv_ready_set == 0u)
    {
        return 0u;
    }
    p = priv_ready_max();
    return ((p <= pthre_in) || (p <= s_preempt.lock_ceil)) ? 0u : p;
}

/* 抢占式激活内核（持锁调用，返回时仍持锁，key 为进入时的中断状态）：
 * - 入口前要求 next_prio 已由 priv_sched() 选出
 * - 连续处理一串足够高优先级的就绪 AO：每次给某个 AO 分发一个事件，
 *   返回后可继续切换到别的更高优先级 AO
 * - 最后恢复进入本层激活前的 act_prio/act_thre，外层 RTC 语义继续成立
 */
static mos_crit_token_t priv_activate(mos_crit_token_t key)
{
    uint8_t const prio_in = s_preempt.act_prio;
    uint8_t p = s_preempt.next_prio;
    uint8_t pthre_in = (prio_in > 0u) ? mos_priv_aos[prio_in]->pthre : 0u;

    s_preempt.next_prio = 0u;
    if((p == 0u) || (p > MOS_MAX_AO) || (prio_in >= p) ||
       (s_preempt.act_nest >= MOS_MAX_ACT_NEST))
    {
        MOS_ASSERT(false); /* 断言钩子返回时保留就绪事件，禁止继续压栈。 */
        return key;
    }

    MOS_STATS_INC(activate_count);
    s_preempt.act_nest++;
    do
    {
        mos_ao_t *ao = mos_priv_aos[p];
        mos_evt_t evt;

        s_preempt.act_prio = p;
        s_preempt.act_thre = ao->pthre;
        if(mos_priv_take(ao, &evt))
        {
            /* AO 的 RTC handler 必须在进入本次激活前的中断状态下运行；
             * 共享队列/就绪状态只在两侧短临界区中访问。 */
            mos_critical_exit_restore(key);
            mos_hsm_dispatch(ao, &ao->hsm, &evt);
            mos_progress_hook(ao, &evt);
            key = mos_critical_enter_save();
        }
        /* 一个 RTC 步结束后，再看是否还有更高优先级对象值得继续抢占。 */
        p = priv_sched_after_dispatch(pthre_in);
    } while(p != 0u);

    s_preempt.act_prio = prio_in;
    s_preempt.act_thre = pthre_in;
    s_preempt.act_nest--;
    return key;
}

/* 见 mos_internal.h：任务上下文入队后重新调度，必要时同步激活。 */
void mos_priv_sched_kick(void)
{
    mos_crit_token_t key = mos_critical_enter_save();

    /* 入队临界区已退出，期间 ISR 可能消费或新增就绪事件，因此在这里重新调度。 */
    if((s_preempt.int_nest == 0u) && (priv_sched() != 0u))
    {
        key = priv_activate(key);
    }
    mos_critical_exit_restore(key);
}

/* ISR 进入/退出：只在短临界区内维护嵌套计数。
 * 不得从 enter 一直关中断到 exit，否则会屏蔽全部硬件中断嵌套。 */
void mos_isr_enter(void)
{
    mos_crit_token_t key = mos_critical_enter_save();

    if(s_preempt.int_nest < MOS_MAX_ISR_NEST)
    {
        s_preempt.int_nest++;
    }
    else
    {
        MOS_ASSERT(false);
    }
    mos_critical_exit_restore(key);
}

/* ISR 退出：嵌套计数减一；最外层退出时激活期间入队的事件。 */
void mos_isr_exit(void)
{
    mos_crit_token_t key = mos_critical_enter_save();

    if(s_preempt.int_nest == 0u)
    {
        MOS_ASSERT(false);
    }
    else
    {
        s_preempt.int_nest--;
        if((s_preempt.int_nest == 0u) && (priv_sched() != 0u))
        {
            key = priv_activate(key);
        }
    }
    mos_critical_exit_restore(key);
}

/* 提升调度 ceiling：只影响调度器是否允许切换，不屏蔽硬件中断；ISR 中不生效。 */
mos_sched_status_t mos_sched_lock(uint8_t ceiling)
{
    mos_sched_status_t stat = 0xFFu;
    mos_crit_token_t key = mos_critical_enter_save();

    if((s_preempt.int_nest == 0u) && (ceiling > s_preempt.lock_ceil))
    {
        stat = s_preempt.lock_ceil;
        s_preempt.lock_ceil = ceiling;
        MOS_STATS_INC(sched_lock_count);
    }
    mos_critical_exit_restore(key);
    return stat;
}

/* 恢复之前的调度 ceiling；解锁后若存在可运行的 AO，会立即触发一次激活。 */
void mos_sched_unlock(mos_sched_status_t prev)
{
    mos_crit_token_t key;

    if(prev == 0xFFu)
    {
        return;
    }

    key = mos_critical_enter_save();
    MOS_ASSERT(s_preempt.int_nest == 0u);
    MOS_ASSERT(s_preempt.lock_ceil > prev);
    s_preempt.lock_ceil = prev;
    if(priv_sched() != 0u)
    {
        key = priv_activate(key);
    }
    mos_critical_exit_restore(key);
}

/* 单步调度：尝试执行一次激活序列；false 表示就绪集合为空或都被阈值/ceiling 屏蔽。 */
bool mos_run_once(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    bool ran = (priv_sched() != 0u);

    if(ran)
    {
        key = priv_activate(key);
    }
    mos_critical_exit_restore(key);
    return ran;
}

/* 常驻主循环：无可运行 AO 时在临界区内复查并进入 idle/tickless hook。 */
void mos_run(void)
{
    for(;;)
    {
        if(!mos_run_once())
        {
            mos_crit_token_t key = mos_critical_enter_save();

            /* 与 ISR 入队原子地复查就绪集合，避免“检查为空”到 WFI 之间丢失唤醒。
             * idle hook 按端口契约在临界状态下执行。 */
            if(priv_sched() == 0u)
            {
                MOS_STATS_INC(idle_count);
#if MOS_ENABLE_TICKLESS
                /* 同步时钟可能投递：先禁止激活，返回主循环后再分发 AO。 */
                s_preempt.int_nest++;
                mos_tickless_idle_hook();
                s_preempt.int_nest--;
#else
                mos_idle_hook();
#endif
            }
            mos_critical_exit_restore(key);
        }
    }
}

#else
typedef int mos_preempt_unused_t; /* 未选中 PREEMPT 时占位，避免空翻译单元告警 */
#endif
