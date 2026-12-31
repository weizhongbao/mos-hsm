/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* PREEMPT 专属：ISR 外层包装、处理程序在中断恢复后运行、notify_once 与队列更新的临界区约束。
 * 本文件提供强符号临界区，构建时需 -DMOS_PORT_ALLOW_NOOP_CRITICAL=0：
 *   gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests -DMOS_PORT_ALLOW_NOOP_CRITICAL=0 \
 *       -DMOS_KERNEL=MOS_KERNEL_PREEMPT mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c \
 *       mos/tests/mos_preempt_irq_selftest.c
 */
#include "mos.h"

#include <stdio.h>

#if MOS_KERNEL != MOS_KERNEL_PREEMPT
#error "mos_preempt_irq_selftest.c only supports MOS_KERNEL_PREEMPT"
#endif

static uint8_t s_irq_masked;       /* 模拟的“中断已屏蔽”状态，由强符号临界区维护 */
static uint8_t s_handler_masked;   /* handler 运行时中断仍被屏蔽的次数，必须为 0 */
static uint8_t s_handled;
static uint8_t s_assert_count;
static uint8_t s_update_masked;
static uint8_t s_update_calls;
static uint32_t s_updated_arg;
static void *s_updated_ptr;
static mos_ao_id_t s_updated_src;
static mos_ao_id_t s_updated_dst;
static int s_payload;

static mos_ao_t s_ao;
static mos_evt_t s_queue[2];

/* 模拟临界区进入：记录并置位中断屏蔽标志，返回旧状态供恢复。 */
mos_crit_token_t mos_critical_enter_save(void)
{
    mos_crit_token_t old = s_irq_masked;

    s_irq_masked = 1u;
    return old;
}

/* 模拟临界区退出：把中断屏蔽标志恢复为进入前保存的状态。 */
void mos_critical_exit_restore(mos_crit_token_t key)
{
    s_irq_masked = (uint8_t)key;
}

/* 断言钩子：统计断言次数，用于验证未经 ISR 包装的非法调用被断言。 */
void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    s_assert_count++;
}

/* 测试状态处理：计数已处理事件，记录 sig 2 事件的 arg/ptr/src/dst，
 * 并检测处理程序运行时中断屏蔽是否已解除。 */
static mos_evt_rc_t state_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    if(evt->sig == 1u)
    {
        s_handled++;
        if(s_irq_masked != 0u)
        {
            s_handler_masked++;
        }
    }
    else if(evt->sig == 2u)
    {
        s_handled++;
        s_updated_arg = evt->arg;
        s_updated_ptr = evt->ptr;
        s_updated_src = evt->src;
        s_updated_dst = evt->dst;
    }
    else if(evt->sig == 3u)
    {
        s_handled++;
    }
    return MOS_EVT_OK;
}

/* 队列事件更新回调：检测是否在临界区内执行，累加 arg、改写 ptr，
 * 并尝试改写信封字段以验证框架会忽略信封修改。 */
static void update_pending(mos_evt_t *evt, void *ctx)
{
    if(s_irq_masked == 0u)
    {
        s_update_masked = 1u;
    }
    s_update_calls++;
    evt->arg += *(const uint32_t *)ctx;
    evt->ptr = &s_payload;

    /* 信封字段不允许通过更新回调修改。 */
    evt->sig = 99u;
    evt->src = 99u;
    evt->dst = 99u;
}

static const mos_state_t s_states[] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, state_handler)
};

/* 主测试（PREEMPT）：验证 post_isr/notify_isr_once 必须在 isr_enter/exit
 * 包装内否则断言、ISR 退出后才运行处理程序且中断已恢复、
 * 同信号 notify 合并与队列更新回调在临界区内执行、队列满时行为差异。 */
int main(void)
{
    const uint32_t increment = 7u;
    mos_ao_cfg_t cfg = { 0 };

    cfg.name = "irq";
    cfg.queue_buf = s_queue;
    cfg.queue_size = 2u;
    cfg.states = s_states;
    cfg.state_count = 1u;
    cfg.prio = 1u;
    if(!mos_init() || !mos_ao_init(&s_ao, &cfg) || !mos_start())
    {
        return 1;
    }

    if(!mos_post(&s_ao, 1u, 0u, NULL))
    {
        return 2;
    }

    /* 未经过 ISR 外层包装的 post_isr 必须拒绝，不能中途激活 AO。 */
    if(mos_post_isr(&s_ao, 1u, 0u, NULL) || s_assert_count != 1u)
    {
        return 3;
    }

    mos_isr_enter();
    if(!mos_post_isr(&s_ao, 1u, 0u, NULL))
    {
        mos_isr_exit();
        return 4;
    }
    mos_isr_exit();

    if(s_handled != 2u || s_handler_masked != 0u || s_irq_masked != 0u)
    {
        return 5;
    }

    /* notify_once 同一信号只占一个槽；更新回调必须在临界区内执行。 */
    if(mos_notify_isr_once(&s_ao, 2u, 0u, NULL) || s_assert_count != 2u)
    {
        return 6;
    }

    mos_isr_enter();
    if(!mos_notify_isr_once(&s_ao, 2u, 10u, NULL) ||
       !mos_notify_isr_once(&s_ao, 2u, 99u, NULL) ||
       s_handled != 2u || mos_queue_high_water(&s_ao) != 1u)
    {
        mos_isr_exit();
        return 7;
    }
    if(!mos_queue_update_first(&s_ao, 2u, update_pending, (void *)&increment) ||
       s_update_calls != 1u || s_update_masked != 0u)
    {
        mos_isr_exit();
        return 8;
    }
    if(!mos_post_isr(&s_ao, 3u, 0u, NULL) ||
       !mos_notify_isr_once(&s_ao, 2u, 100u, NULL) ||
       mos_notify_isr_once(&s_ao, 4u, 0u, NULL) ||
       mos_queue_high_water(&s_ao) != 2u)
    {
        mos_isr_exit();
        return 9;
    }
    mos_isr_exit();

    if(s_handled != 4u || s_updated_arg != 17u || s_updated_ptr != &s_payload ||
       s_updated_src != MOS_AO_ISR || s_updated_dst != s_ao.prio ||
       mos_queue_high_water(&s_ao) != 2u || s_irq_masked != 0u)
    {
        return 10;
    }

    puts("mos_preempt_irq_selftest PASS");
    return 0;
}
