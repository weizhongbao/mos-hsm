/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_power_service_template.h"

#include <stdbool.h>
#include <stdint.h>

/*
 * 电源/休眠服务模板
 *
 * 适用场景：
 * - 多模块 hold/release 否决休眠
 * - 空闲时进 STOP/Sleep，事件唤醒后恢复
 * - 与 mos_power_gate 配合（本 AO 独占 gate）
 *
 */

enum
{
    PWR_TPL_EVT_HOLD = 1u,
    PWR_TPL_EVT_RELEASE,
    PWR_TPL_EVT_TRY_SLEEP,
    PWR_TPL_EVT_WAKE,
    PWR_TPL_EVT_POLL
};

enum
{
    PWR_TPL_S_TOP = 0u,
    PWR_TPL_S_AWAKE,
    PWR_TPL_S_SLEEP,
    PWR_TPL_S_COUNT
};

/* 由应用端口进入低功耗，返回时可能已因中断醒来。 */
static void pwr_tpl_hw_enter_sleep(mos_power_service_template_t *ctx)
{
    mos_power_service_template_port_enter_sleep(ctx);
}

/* 由应用端口恢复时钟和外设，避免模板绑定平台实现。 */
static void pwr_tpl_hw_leave_sleep(mos_power_service_template_t *ctx)
{
    mos_power_service_template_port_leave_sleep(ctx);
}

static void pwr_tpl_cancel_poll(mos_power_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }
    ctx->poll_generation++;
    if(ctx->poll_timer != 0u)
    {
        (void)mos_time_cancel(ctx->poll_timer);
        ctx->poll_timer = 0u;
    }
}

static void pwr_tpl_arm_poll(mos_ao_t *ao, mos_power_service_template_t *ctx)
{
    if((ao == NULL) || (ctx == NULL) || (ctx->poll_ms == 0u))
    {
        return;
    }
    pwr_tpl_cancel_poll(ctx);
    ctx->poll_timer = mos_post_later(ao, ctx->poll_ms, PWR_TPL_EVT_POLL,
                                     ctx->poll_generation, NULL);
    if((ctx->poll_timer == 0u) && (ctx->timer_fail_count != UINT32_MAX))
    {
        ctx->timer_fail_count++;
    }
}

static mos_evt_rc_t pwr_tpl_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t pwr_tpl_awake(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_power_service_template_t *ctx = (mos_power_service_template_t *)ao->user;
    uint8_t id;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            pwr_tpl_arm_poll(ao, ctx);
            return MOS_EVT_OK;

        case MOS_SIG_EXIT:
            pwr_tpl_cancel_poll(ctx);
            return MOS_EVT_OK;

        case PWR_TPL_EVT_RELEASE:
            id = (uint8_t)(evt->arg & 0xFFu);
            {
                mos_crit_token_t key = mos_critical_enter_save();
                (void)mos_power_gate_release(&ctx->gate, id);
                mos_critical_exit_restore(key);
            }
            if(mos_power_gate_can_sleep(&ctx->gate))
            {
                (void)mos_post_latest(ao, PWR_TPL_EVT_TRY_SLEEP, 0u, NULL);
            }
            return MOS_EVT_OK;

        case PWR_TPL_EVT_POLL:
            if(evt->arg != ctx->poll_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->poll_timer = 0u;
            if(!mos_power_gate_can_sleep(&ctx->gate) ||
               !mos_post_latest(ao, PWR_TPL_EVT_TRY_SLEEP, 0u, NULL))
            {
                pwr_tpl_arm_poll(ao, ctx);
            }
            return MOS_EVT_OK;

        case PWR_TPL_EVT_TRY_SLEEP:
            if(!mos_power_gate_can_sleep(&ctx->gate))
            {
                pwr_tpl_arm_poll(ao, ctx);
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, PWR_TPL_S_SLEEP);

        case PWR_TPL_EVT_WAKE:
            return MOS_EVT_OK;

        default:
            return MOS_EVT_IGNORED;
    }
}

static mos_evt_rc_t pwr_tpl_sleep(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_power_service_template_t *ctx = (mos_power_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            mos_crit_token_t key = mos_critical_enter_save();
            bool can_sleep = mos_power_gate_can_sleep(&ctx->gate);

#if MOS_ENABLE_PM_LOCK
            can_sleep = can_sleep && !mos_pm_is_locked();
#endif
            ctx->slept = false;
            if(can_sleep)
            {
                ctx->slept = true;
                if(ctx->sleep_enter_count != UINT32_MAX)
                {
                    ctx->sleep_enter_count++;
                }
                /* 关中断下进入休眠：Cortex-M 启用 BASEPRI 时端口应使用 mos_port_wfi() 而非裸 __WFI()。 */
                pwr_tpl_hw_enter_sleep(ctx);
            }
            mos_critical_exit_restore(key);
            /* 若已立即被挂起中断唤醒（或因并发 hold/pm_lock 跳过休眠），合并投递 WAKE 转回 AWAKE。 */
            (void)mos_post_latest(ao, PWR_TPL_EVT_WAKE, 0u, NULL);
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
            if(ctx->slept)
            {
                ctx->slept = false;
                pwr_tpl_hw_leave_sleep(ctx);
                if(ctx->wake_count != UINT32_MAX)
                {
                    ctx->wake_count++;
                }
            }
            return MOS_EVT_OK;

        case PWR_TPL_EVT_WAKE:
            MOS_TRAN(ao, PWR_TPL_S_AWAKE);

        case PWR_TPL_EVT_RELEASE:
        {
            mos_crit_token_t key = mos_critical_enter_save();
            (void)mos_power_gate_release(&ctx->gate,
                                         (uint8_t)(evt->arg & 0xFFu));
            mos_critical_exit_restore(key);
            return MOS_EVT_OK;
        }

        default:
            return MOS_EVT_IGNORED;
    }
}

static const mos_state_t s_pwr_tpl_states[PWR_TPL_S_COUNT] = {
    [PWR_TPL_S_TOP] = MOS_STATE(MOS_STATE_NONE, pwr_tpl_top),
    [PWR_TPL_S_AWAKE] = MOS_STATE(PWR_TPL_S_TOP, pwr_tpl_awake),
    [PWR_TPL_S_SLEEP] = MOS_STATE(PWR_TPL_S_TOP, pwr_tpl_sleep)
};

bool mos_power_service_template_init(mos_power_service_template_t *ctx,
                                     mos_evt_t *queue, uint8_t queue_size,
                                     uint8_t prio, uint32_t poll_ms,
                                     uint8_t gate_capacity)
{
    if((ctx == NULL) || (queue == NULL) || (queue_size == 0u) ||
       (gate_capacity == 0u) || (gate_capacity > MOS_POWER_GATE_MAX_SLOTS))
    {
        return false;
    }

    ctx->poll_timer = 0u;
    ctx->poll_generation = 0u;
    ctx->poll_ms = poll_ms;
    ctx->sleep_enter_count = 0u;
    ctx->wake_count = 0u;
    ctx->timer_fail_count = 0u;
    ctx->gate_capacity = gate_capacity;
    ctx->slept = false;

    if(!mos_power_gate_init(&ctx->gate, gate_capacity))
    {
        return false;
    }

    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
                                     .name = "pwr_tpl",
                                     .user = ctx,
                                     .queue_buf = queue,
                                     .queue_size = queue_size,
                                     .states = s_pwr_tpl_states,
                                     .state_count = PWR_TPL_S_COUNT,
                                     .initial = PWR_TPL_S_AWAKE,
                                     .prio = prio});
}

bool mos_power_service_template_hold(mos_power_service_template_t *ctx,
                                     uint8_t id)
{
    mos_crit_token_t key;
    bool held;

    if(ctx == NULL)
    {
        return false;
    }
    key = mos_critical_enter_save();
    held = mos_power_gate_hold(&ctx->gate, id);
    mos_critical_exit_restore(key);
    return held;
}

bool mos_power_service_template_release(mos_power_service_template_t *ctx,
                                        uint8_t id)
{
    mos_crit_token_t key;
    bool released;
    bool can_sleep;

    if(ctx == NULL)
    {
        return false;
    }
    /* 同步释放位图，避免事件队列满时永久泄漏休眠否决锁。 */
    key = mos_critical_enter_save();
    released = mos_power_gate_release(&ctx->gate, id);
    can_sleep = released && mos_power_gate_can_sleep(&ctx->gate);
    mos_critical_exit_restore(key);
    if(can_sleep)
    {
        (void)mos_post_latest(&ctx->ao, PWR_TPL_EVT_TRY_SLEEP, 0u, NULL);
    }
    return released;
}

bool mos_power_service_template_wake(mos_power_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_latest(&ctx->ao, PWR_TPL_EVT_WAKE, 0u, NULL);
}
