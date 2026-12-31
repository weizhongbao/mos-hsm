/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * Watchdog 聚合喂狗示例
 *
 * 设计重点：
 * - 多个业务模块只负责上报“我还活着”，不直接操作硬件看门狗
 * - AO 在固定窗口检查 required_mask 是否全部到齐
 * - 连续缺报达到阈值后进入 HOLD 状态，停止继续喂狗，让硬件复位系统
 * - 支持 suspend / resume，便于调试、升级或特殊维护流程
 */

enum {
    WDT_TOPIC_REPORT = 0u
};

enum {
    WDT_EVT_WINDOW = 1u,
    WDT_EVT_MODULE_ALIVE,
    WDT_EVT_SUSPEND,
    WDT_EVT_RESUME,
    WDT_EVT_CLEAR_FAULT,
    WDT_EVT_REPORT_OK,
    WDT_EVT_REPORT_MISS,
    WDT_EVT_REPORT_HOLD
};

enum {
    WDT_S_TOP = 0u,
    WDT_S_ACTIVE,
    WDT_S_SUSPENDED,
    WDT_S_HOLD,
    WDT_S_COUNT
};

typedef struct {
    mos_ao_t       ao;
    mos_timer_id_t window_timer;      /* 当前报活窗口句柄 */
    uint32_t       required_mask;     /* 必须报活的参与者位图 */
    uint32_t       seen_mask;         /* 当前窗口已报活位图；AO 写入 */
    uint32_t       last_missing_mask; /* 最近一次缺失位图；AO 写入 */
    uint32_t       window_ms;         /* 报活窗口时长，单位毫秒 */
    uint32_t       feed_count;        /* 成功喂狗次数；AO 饱和累计 */
    uint32_t       miss_window_count; /* 缺失窗口数；AO 饱和累计 */
    uint32_t       hold_count;        /* 因缺失暂停喂狗次数；AO 饱和累计 */
    uint32_t       suspend_count;     /* 暂停期间窗口数；AO 饱和累计 */
    uint32_t       timer_fail_count;  /* 定时器装载失败数；AO 饱和累计 */
    uint32_t       window_generation; /* 区分暂停前已入队的窗口事件 */
    uint8_t        max_miss;           /* 允许连续缺失窗口数 */
    uint8_t        miss_streak;        /* 当前连续缺失数；AO 写入 */
} mos_watchdog_demo_t;

/* 执行一次硬件喂狗；示例中为空实现，实际工程对接看门狗寄存器。 */
static void wdt_hw_feed(void)
{
    /* 真正工程里这里调用硬件喂狗寄存器。 */
}

/* 调试期暂停硬件喂狗；不支持的平台可留空。 */
static void wdt_hw_debug_pause(void)
{
    /* 某些平台支持调试暂停喂狗；不支持时可留空。 */
}

/* 向订阅者广播喂狗/缺失/保持报告事件。 */
static void wdt_publish(mos_watchdog_demo_t *ctx, mos_sig_t sig, uint32_t arg)
{
    if(ctx == NULL)
    {
        return;
    }

    (void)mos_publish(WDT_TOPIC_REPORT, sig, arg, NULL);
}

/* 取消当前报活窗口定时器并清空句柄。 */
static void wdt_cancel_window(mos_watchdog_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    ctx->window_generation++;
    if(ctx->window_timer == 0u)
    {
        return;
    }
    (void)mos_time_cancel(ctx->window_timer);
    ctx->window_timer = 0u;
}

/* 装载报活窗口定时器；装载失败时饱和累计 timer_fail_count。 */
static bool wdt_arm_window(mos_ao_t *ao, mos_watchdog_demo_t *ctx)
{
    if(ao == NULL || ctx == NULL || ctx->window_ms == 0u)
    {
        return false;
    }

    ctx->window_generation++;
    ctx->window_timer = mos_post_later(ao, ctx->window_ms, WDT_EVT_WINDOW,
                                       ctx->window_generation, NULL);
    if(ctx->window_timer == 0u)
    {
        if(ctx->timer_fail_count != UINT32_MAX)
        {
            ctx->timer_fail_count++;
        }
        return false;
    }
    return true;
}

static void wdt_enter_hold(mos_watchdog_demo_t *ctx)
{
    if(ctx != NULL)
    {
        if(ctx->hold_count != UINT32_MAX)
        {
            ctx->hold_count++;
        }
        wdt_publish(ctx, WDT_EVT_REPORT_HOLD, ctx->last_missing_mask);
    }
}

/* 顶层兜底状态：忽略全部事件，仅作状态树根父态（返回 MOS_EVT_IGNORED）。 */
static mos_evt_rc_t wdt_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 窗口内汇总报活；缺少必需参与者时不喂狗并记录缺失位图。 */
static mos_evt_rc_t wdt_active(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_watchdog_demo_t *ctx = (mos_watchdog_demo_t *)ao->user;
    uint32_t missing_mask;

    switch(evt->sig)
    {
        case MOS_SIG_EXIT:
        {
            wdt_cancel_window((mos_watchdog_demo_t *)ao->user);
            return MOS_EVT_OK;
        }

        case WDT_EVT_MODULE_ALIVE:
            ctx->seen_mask |= evt->arg;
            return MOS_EVT_OK;

        case WDT_EVT_WINDOW:
            if(evt->arg != ctx->window_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->window_timer = 0u;
            missing_mask = ctx->required_mask & ~ctx->seen_mask;
            ctx->seen_mask = 0u;
            if(missing_mask == 0u)
            {
                ctx->miss_streak = 0u;
                ctx->last_missing_mask = 0u;
                if(!wdt_arm_window(ao, ctx))
                {
                    wdt_enter_hold(ctx);
                    MOS_TRAN(ao, WDT_S_HOLD);
                }
                if(ctx->feed_count != UINT32_MAX)
                {
                    ctx->feed_count++;
                }
                wdt_hw_feed();
                wdt_publish(ctx, WDT_EVT_REPORT_OK, ctx->feed_count);
            }
            else
            {
                if(ctx->miss_streak != UINT8_MAX)
                {
                    ctx->miss_streak++;
                }
                if(ctx->miss_window_count != UINT32_MAX)
                {
                    ctx->miss_window_count++;
                }
                ctx->last_missing_mask = missing_mask;
                wdt_publish(ctx, WDT_EVT_REPORT_MISS, missing_mask);
                if(ctx->miss_streak >= ctx->max_miss)
                {
                    wdt_enter_hold(ctx);
                    MOS_TRAN(ao, WDT_S_HOLD);
                }
                else
                {
                    if(!wdt_arm_window(ao, ctx))
                    {
                        wdt_enter_hold(ctx);
                        MOS_TRAN(ao, WDT_S_HOLD);
                    }
                }
            }
            return MOS_EVT_OK;

        case WDT_EVT_SUSPEND:
            if(ctx->suspend_count != UINT32_MAX)
            {
                ctx->suspend_count++;
            }
            MOS_TRAN(ao, WDT_S_SUSPENDED);

        case MOS_SIG_INIT:
            if(!wdt_arm_window(ao, ctx))
            {
                wdt_enter_hold(ctx);
                MOS_TRAN(ao, WDT_S_HOLD);
            }
            return MOS_EVT_OK;

        case WDT_EVT_CLEAR_FAULT:
            ctx->miss_streak = 0u;
            ctx->last_missing_mask = 0u;
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 暂停期间维持健康但不参与缺失判定，收到恢复事件后重启窗口。 */
static mos_evt_rc_t wdt_suspended(mos_ao_t *ao, const mos_evt_t *evt)
{
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            wdt_hw_debug_pause();
            return MOS_EVT_OK;
        }

        case WDT_EVT_RESUME:
            /* 窗口仅在 ACTIVE 的 INIT 装载，避免恢复路径双重 arm。 */
            ((mos_watchdog_demo_t *)ao->user)->seen_mask = 0u;
            ((mos_watchdog_demo_t *)ao->user)->miss_streak = 0u;
            ((mos_watchdog_demo_t *)ao->user)->last_missing_mask = 0u;
            MOS_TRAN(ao, WDT_S_ACTIVE);

        case WDT_EVT_SUSPEND:
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 保持态等待缺失恢复，不喂狗直到重新满足报活条件。 */
static mos_evt_rc_t wdt_hold(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_watchdog_demo_t *ctx = (mos_watchdog_demo_t *)ao->user;

    switch(evt->sig)
    {
        case WDT_EVT_CLEAR_FAULT:
        case WDT_EVT_RESUME:
            /* 窗口仅在 ACTIVE 的 INIT 装载，避免恢复路径双重 arm。 */
            ctx->seen_mask = 0u;
            ctx->miss_streak = 0u;
            ctx->last_missing_mask = 0u;
            MOS_TRAN(ao, WDT_S_ACTIVE);

        case WDT_EVT_SUSPEND:
            if(ctx->suspend_count != UINT32_MAX)
            {
                ctx->suspend_count++;
            }
            MOS_TRAN(ao, WDT_S_SUSPENDED);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_wdt_states[WDT_S_COUNT] = {
    [WDT_S_TOP]       = MOS_STATE(MOS_STATE_NONE, wdt_top),
    [WDT_S_ACTIVE]    = MOS_STATE(WDT_S_TOP, wdt_active),
    [WDT_S_SUSPENDED] = MOS_STATE(WDT_S_TOP, wdt_suspended),
    [WDT_S_HOLD]      = MOS_STATE(WDT_S_TOP, wdt_hold)
};

/* 初始化并注册看门狗聚合 AO；仅注册不启动，由 mos_start 启动运行。 */
bool mos_watchdog_demo_init(mos_watchdog_demo_t *ctx, mos_evt_t *queue_storage,
                            uint8_t qsize, uint32_t required_mask,
                            uint32_t window_ms, uint8_t max_miss)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u || window_ms == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->required_mask = required_mask;
    ctx->window_ms = window_ms;
    ctx->max_miss = (max_miss == 0u) ? 1u : max_miss;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "watchdog",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_wdt_states,
        .state_count = WDT_S_COUNT,
        .initial = WDT_S_ACTIVE,
        .prio = 3u
    });
}

/* 投递一次模块报活，参数为参与者位图。 */
bool mos_watchdog_demo_mark_alive(mos_watchdog_demo_t *ctx, uint32_t module_mask)
{
    if(ctx == NULL || module_mask == 0u)
    {
        return false;
    }

    return mos_post(&ctx->ao, WDT_EVT_MODULE_ALIVE, module_mask, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_watchdog_demo_mark_alive_isr(mos_watchdog_demo_t *ctx, uint32_t module_mask)
{
    if(ctx == NULL || module_mask == 0u)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, WDT_EVT_MODULE_ALIVE, module_mask, NULL);
}

/* 投递暂停请求，停止窗口判定与喂狗。 */
bool mos_watchdog_demo_suspend(mos_watchdog_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, WDT_EVT_SUSPEND, 0u, NULL);
}

/* 投递恢复请求，重新进入活跃判定。 */
bool mos_watchdog_demo_resume(mos_watchdog_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, WDT_EVT_RESUME, 0u, NULL);
}

/* 投递清故障请求，复位连续缺失计数。 */
bool mos_watchdog_demo_clear_fault(mos_watchdog_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, WDT_EVT_CLEAR_FAULT, 0u, NULL);
}

/* 读取成功喂狗累计数。 */
uint32_t mos_watchdog_demo_feed_count(const mos_watchdog_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->feed_count;
}

/* 读取缺失窗口累计数。 */
uint32_t mos_watchdog_demo_miss_count(const mos_watchdog_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->miss_window_count;
}

/* 读取最近一次缺失参与者位图。 */
uint32_t mos_watchdog_demo_last_missing_mask(const mos_watchdog_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->last_missing_mask;
}
