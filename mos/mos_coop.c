/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * ============================================================
 * MOS 协作式调度器（COOP，mos_coop.c）
 * ============================================================
 *
 * 每次 mos_run_once() 选出最高优先级就绪 AO，取一个事件并完整分发（RTC）；
 * 事件之间不抢占，post 只入队。就绪位图由 mos_core.c 维护。
 * ============================================================
 */
#include "mos.h"
#include "mos_internal.h"

#if MOS_KERNEL == MOS_KERNEL_COOP

static volatile uint8_t s_isr_nest;

/* COOP 不调度 ISR 投递，但记录上下文供任务专用 API 拒绝中断调用。 */
void mos_priv_sched_init(void)
{
    s_isr_nest = 0u;
}

bool mos_priv_isr_context(void)
{
    return s_isr_nest != 0u;
}

void mos_isr_enter(void)
{
    mos_crit_token_t key = mos_critical_enter_save();

    if(s_isr_nest != UINT8_MAX)
    {
        s_isr_nest++;
    }
    else
    {
        MOS_ASSERT(false);
    }
    mos_critical_exit_restore(key);
}

void mos_isr_exit(void)
{
    mos_crit_token_t key = mos_critical_enter_save();

    if(s_isr_nest == 0u)
    {
        MOS_ASSERT(false);
    }
    else
    {
        s_isr_nest--;
    }
    mos_critical_exit_restore(key);
}

/* 单步调度：持锁取最高就绪 AO 的一个事件，退锁后完整分发（RTC）。 */
bool mos_run_once(void)
{
    mos_crit_token_t key;
    mos_evt_t evt;
    mos_ao_t *ao = NULL;

    key = mos_critical_enter_save();
    /* 防御性循环：正常情况下就绪位与队列内容一致；万一残留的位对应
     * 空队列，take 失败时已顺手清位，继续找下一个就绪 AO。 */
    while((ao == NULL) && (mos_priv_ready_set != 0u))
    {
        mos_ao_t *candidate = mos_priv_aos[MOS_PORT_MSB32(mos_priv_ready_set) + 1u];

        if(mos_priv_take(candidate, &evt))
        {
            ao = candidate;
        }
    }
    mos_critical_exit_restore(key);

    if(ao == NULL)
    {
        return false;
    }

    mos_hsm_dispatch(ao, &ao->hsm, &evt);
    /* 仅在 RTC handler 已完整返回后报告进度。 */
    mos_progress_hook(ao, &evt);
    return true;
}

/* 常驻主循环：无事件时在临界区内复查并进入 idle/tickless hook。 */
void mos_run(void)
{
    for(;;)
    {
        if(!mos_run_once())
        {
            mos_crit_token_t key = mos_critical_enter_save();

            /* 与 ISR 投递原子地再次确认空闲。idle hook 在进入前的中断
             * 状态恢复之前执行；Cortex-M hook 可安全使用 WFI，待处理中断
             * 会先唤醒，随后由 exit_restore 恢复并响应。 */
            if(mos_priv_ready_set == 0u)
            {
                MOS_STATS_INC(idle_count);
#if MOS_ENABLE_TICKLESS
                mos_tickless_idle_hook();
#else
                mos_idle_hook();
#endif
            }
            mos_critical_exit_restore(key);
        }
    }
}

#else
typedef int mos_coop_unused_t; /* 未选中 COOP 时占位，避免空翻译单元告警 */
#endif
