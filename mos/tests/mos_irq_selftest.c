/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖 ISR 发布、临界区重入和队列满时的中断保护行为；COOP、PREEMPT 共用。
 * 本文件提供强符号临界区，构建时需 -DMOS_PORT_ALLOW_NOOP_CRITICAL=0：
 *   gcc -std=c99 -Wall -Wextra -Werror -I mos -DMOS_PORT_ALLOW_NOOP_CRITICAL=0  *       -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c  *       mos/tests/mos_irq_selftest.c
 * AO 不启动，事件留在队列里由 mos_priv_get 取出，调度器不会介入。
 */
#include "mos.h"
#include "mos_internal.h"

#include <stdio.h>

static uint8_t s_irq_masked;
static uint8_t s_update_masked;
static uint8_t s_update_calls;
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

/* 空状态处理函数：AO 不启动，仅为满足注册需要。 */
static mos_evt_rc_t noop_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_OK;
}

static const mos_state_t s_states[1] = { MOS_STATE(MOS_HSM_ROOT_PARENT, noop_handler) };

/* 主测试：覆盖 ISR 上下文 notify/post、同信号事件合并更新（在临界区内
 * 执行且信封字段不可改）、队列水位以及队列满时 notify/post 的行为差异。 */
int main(void)
{
    const uint32_t increment = 7u;
    mos_evt_t evt;
    mos_ao_cfg_t cfg = { 0 };

    cfg.name = "irq";
    cfg.queue_buf = s_queue;
    cfg.queue_size = 2u;
    cfg.states = s_states;
    cfg.state_count = 1u;
    cfg.prio = 1u;
    if(!mos_init() || !mos_ao_init(&s_ao, &cfg))
    {
        return 1;
    }
    mos_priv_ao_accept(&s_ao);
    if(mos_queue_high_water(&s_ao) != 0u)
    {
        return 2;
    }

    mos_isr_enter();
    if(!mos_notify_isr_once(&s_ao, 1u, 10u, NULL) ||
       !mos_notify_isr_once(&s_ao, 1u, 99u, NULL))
    {
        return 3;
    }
    mos_isr_exit();
    if(mos_queue_high_water(&s_ao) != 1u ||
       !mos_queue_update_first(&s_ao, 1u, update_pending, (void *)&increment))
    {
        return 4;
    }
    if(s_update_calls != 1u || s_update_masked != 0u || s_irq_masked != 0u)
    {
        return 5;
    }

    mos_isr_enter();
    if(!mos_post_isr(&s_ao, 2u, 20u, NULL) ||
       mos_queue_high_water(&s_ao) != 2u ||
       !mos_notify_isr_once(&s_ao, 1u, 100u, NULL) ||
       mos_notify_isr_once(&s_ao, 3u, 30u, NULL))
    {
        return 6;
    }
    mos_isr_exit();

    if(!mos_priv_get(&s_ao, &evt) || evt.sig != 1u || evt.src != MOS_AO_ISR ||
       evt.dst != s_ao.prio || evt.arg != 17u || evt.ptr != &s_payload)
    {
        return 7;
    }
    if(!mos_priv_get(&s_ao, &evt) || evt.sig != 2u || evt.arg != 20u)
    {
        return 8;
    }
    if(mos_queue_update_first(&s_ao, 1u, update_pending, (void *)&increment) ||
       mos_queue_update_first(&s_ao, 1u, NULL, NULL) ||
       mos_queue_high_water(&s_ao) != 2u || s_irq_masked != 0u)
    {
        return 9;
    }

    puts("mos irq/queue selftest ok");
    return 0;
}
