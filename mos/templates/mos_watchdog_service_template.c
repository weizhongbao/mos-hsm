/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_watchdog_service_template.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * Watchdog 聚合服务模板
 *
 * 适用场景：
 * - 多模块汇总喂狗
 * - 缺报统计
 * - HOLD 保护
 *
 * 硬件狗超时必须 >= (max_miss + 1) * window_ms，否则 max_miss > 1 无法容忍连续缺报。
 * SUSPENDED 期间不喂狗，挂起时间必须短于硬件狗周期，否则会被硬件复位。
 */

enum {
    WDT_TPL_EVT_WINDOW = 1u,
    WDT_TPL_EVT_MODULE_ALIVE,
    WDT_TPL_EVT_SUSPEND,
    WDT_TPL_EVT_RESUME,
    WDT_TPL_EVT_CLEAR_FAULT
};

enum {
    WDT_TPL_S_TOP = 0u,
    WDT_TPL_S_ACTIVE,
    WDT_TPL_S_SUSPENDED,
    WDT_TPL_S_HOLD,
    WDT_TPL_S_COUNT
};

/* 通过应用端口喂狗，避免模板绑定具体看门狗外设。 */
static void wdt_tpl_hw_feed(mos_watchdog_service_template_t *ctx)
{
    mos_watchdog_service_template_port_feed(ctx);
}

/* 取消本轮喂狗窗口定时器并清零句柄；无挂起定时器时不动作。 */
static void wdt_tpl_cancel_window(mos_watchdog_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }
    ctx->window_generation++;
    if(ctx->window_timer != 0u)
    {
        (void)mos_time_cancel(ctx->window_timer);
        ctx->window_timer = 0u;
    }
}

/* 装载本轮喂狗窗口定时器；装载失败时保持不喂狗由硬件兜底。 */
static void wdt_tpl_arm_window(mos_ao_t *ao, mos_watchdog_service_template_t *ctx)
{
    if(ao == NULL || ctx == NULL || ctx->window_ms == 0u)
    {
        return;
    }

    ctx->window_generation++;
    ctx->window_timer = mos_post_later(ao, ctx->window_ms, WDT_TPL_EVT_WINDOW,
                                       ctx->window_generation, NULL);
    if(ctx->window_timer == 0u && ctx->timer_fail_count != UINT32_MAX)
    {
        /* 保持不喂狗，让硬件监督器按安全策略复位。 */
        ctx->timer_fail_count++;
    }
}

static uint32_t wdt_tpl_drain_alive(mos_watchdog_service_template_t *ctx)
{
    mos_crit_token_t key = mos_critical_enter_save();
    uint32_t mask = ctx->pending_alive_mask;
    ctx->pending_alive_mask = 0u;
    mos_critical_exit_restore(key);
    return mask;
}

/* 顶层状态：公共父状态兜底，返回 mos_evt_rc_t，默认忽略未处理事件。 */
static mos_evt_rc_t wdt_tpl_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 每个窗口汇总必需参与者报活；只有全部满足才喂硬件狗。 */
static mos_evt_rc_t wdt_tpl_active(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_watchdog_service_template_t *ctx = (mos_watchdog_service_template_t *)ao->user;
    uint32_t missing_mask;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            ctx->seen_mask = 0u;
            (void)wdt_tpl_drain_alive(ctx);
            wdt_tpl_arm_window(ao, ctx);
            return MOS_EVT_OK;

        case MOS_SIG_EXIT:
            wdt_tpl_cancel_window(ctx);
            return MOS_EVT_OK;

        case WDT_TPL_EVT_MODULE_ALIVE:
            ctx->seen_mask |= evt->arg | wdt_tpl_drain_alive(ctx);
            return MOS_EVT_OK;

        case WDT_TPL_EVT_WINDOW:
            if(evt->arg != ctx->window_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->window_timer = 0u;
            ctx->seen_mask |= wdt_tpl_drain_alive(ctx);
            missing_mask = ctx->required_mask & ~ctx->seen_mask;
            ctx->seen_mask = 0u;
            if(missing_mask == 0u)
            {
                ctx->miss_streak = 0u;
                ctx->feed_count++;
                ctx->last_missing_mask = 0u;
                wdt_tpl_hw_feed(ctx);
                wdt_tpl_arm_window(ao, ctx);
            }
            else
            {
                ctx->miss_streak++;
                ctx->miss_window_count++;
                ctx->last_missing_mask = missing_mask;
                if(ctx->miss_streak >= ctx->max_miss)
                {
                    MOS_TRAN(ao, WDT_TPL_S_HOLD);
                }
                else
                {
                    wdt_tpl_arm_window(ao, ctx);
                }
            }
            return MOS_EVT_OK;

        case WDT_TPL_EVT_SUSPEND:
            MOS_TRAN(ao, WDT_TPL_S_SUSPENDED);

        case WDT_TPL_EVT_CLEAR_FAULT:
            ctx->miss_streak = 0u;
            ctx->last_missing_mask = 0u;
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 挂起态不喂狗不计量窗口，仅等待恢复事件，返回 mos_evt_rc_t。 */
static mos_evt_rc_t wdt_tpl_suspended(mos_ao_t *ao, const mos_evt_t *evt)
{
    switch(evt->sig)
    {
        case WDT_TPL_EVT_RESUME:
            MOS_TRAN(ao, WDT_TPL_S_ACTIVE);

        default:
            return MOS_EVT_SUPER;
    }
}

/* 保持态不喂狗，等待恢复条件满足后重新开启窗口。 */
static mos_evt_rc_t wdt_tpl_hold(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_watchdog_service_template_t *ctx = (mos_watchdog_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case WDT_TPL_EVT_CLEAR_FAULT:
        case WDT_TPL_EVT_RESUME:
            ctx->seen_mask = 0u;
            ctx->miss_streak = 0u;
            ctx->last_missing_mask = 0u;
            MOS_TRAN(ao, WDT_TPL_S_ACTIVE);

        case WDT_TPL_EVT_SUSPEND:
            MOS_TRAN(ao, WDT_TPL_S_SUSPENDED);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_wdt_tpl_states[WDT_TPL_S_COUNT] = {
    [WDT_TPL_S_TOP]       = MOS_STATE(MOS_STATE_NONE, wdt_tpl_top),
    [WDT_TPL_S_ACTIVE]    = MOS_STATE(WDT_TPL_S_TOP, wdt_tpl_active),
    [WDT_TPL_S_SUSPENDED] = MOS_STATE(WDT_TPL_S_TOP, wdt_tpl_suspended),
    [WDT_TPL_S_HOLD]      = MOS_STATE(WDT_TPL_S_TOP, wdt_tpl_hold)
};

/* 初始化报活位图与窗口参数并注册 AO；AO 由 mos_start() 统一启动。 */
bool mos_watchdog_service_template_init(mos_watchdog_service_template_t *ctx, mos_evt_t *queue_storage,
                                        uint8_t qsize, uint8_t prio,
                                        uint32_t required_mask, uint32_t window_ms,
                                        uint8_t max_miss)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u ||
       required_mask == 0u || window_ms == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->required_mask = required_mask;
    ctx->window_ms = window_ms;
    ctx->max_miss = (max_miss == 0u) ? 1u : max_miss;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "wdt_tpl",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_wdt_tpl_states,
        .state_count = WDT_TPL_S_COUNT,
        .initial = WDT_TPL_S_ACTIVE,
        .prio = prio
    });
}

/* 模块报活：合并到待收割位图并折叠唤醒 AO，避免高频报活淹没窗口事件。 */
bool mos_watchdog_service_template_alive(mos_watchdog_service_template_t *ctx, uint32_t module_mask)
{
    mos_crit_token_t key;

    if(ctx == NULL || module_mask == 0u)
    {
        return false;
    }

    key = mos_critical_enter_save();
    ctx->pending_alive_mask |= module_mask;
    mos_critical_exit_restore(key);
    (void)mos_post_latest(&ctx->ao, WDT_TPL_EVT_MODULE_ALIVE, 0u, NULL);
    return true;
}
