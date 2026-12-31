/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * I2C 异步事务示例
 *
 * 目标：
 * - 演示“发起读请求 -> 等待 ISR 完成 -> 发布结果”的常见驱动写法
 * - 演示周期定时器如何驱动 AO 周期性轮询
 * - 适合传感器、ADC、EEPROM 等常见 I2C 设备
 */

enum {
    I2C_EVT_POLL = 1u,
    I2C_EVT_DONE,
    I2C_EVT_ERROR,
    I2C_EVT_TIMEOUT,
    I2C_EVT_REPORT
};

enum {
    I2C_S_TOP = 0u,
    I2C_S_IDLE,
    I2C_S_BUSY,
    I2C_S_COUNT
};

#define I2C_TOPIC_REPORT 0u

typedef struct {
    mos_ao_t      ao;
    mos_timer_id_t poll_timer;       /* 周期读取定时器句柄 */
    mos_timer_id_t timeout_timer;    /* 当前总线事务超时句柄 */
    uint32_t      poll_generation;    /* 区分取消前已入队的轮询事件 */
    uint32_t      timeout_generation;/* 区分取消前已入队的超时事件 */
    uint32_t      txn_seq;            /* 当前事务序号；ISR 完成事件使用 */
    volatile uint32_t isr_value;      /* ISR 发布的读数，AO 读取 */
    uint32_t      poll_period_ms;    /* 轮询周期，单位毫秒 */
    uint32_t      timeout_ms;        /* I2C 超时，单位毫秒 */
    uint16_t      last_value;        /* 最近一次读取值；AO 写入 */
    uint32_t      sample_count;      /* 成功读取数；AO 饱和累计 */
    uint32_t      error_count;       /* 总线错误数；AO 饱和累计 */
    uint32_t      timer_fail_count;  /* 定时器装载失败数；AO 饱和累计 */
    bool          bus_busy;          /* I2C 总线占用标记；AO 写入 */
} mos_i2c_async_demo_t;

static void i2c_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

/* 启动一次异步 I2C 读事务；示例中为空实现，实际工程对接外设。 */
static void i2c_hw_begin_read(mos_i2c_async_demo_t *ctx)
{
    (void)ctx;
    /* 真正工程里这里启动 I2C DMA/中断读；示例中只保留接口位置。 */
}

/* 中止当前 I2C 事务并恢复总线；示例中为空实现。 */
static void i2c_hw_abort(mos_i2c_async_demo_t *ctx)
{
    (void)ctx;
    /* 真正工程里这里停止事务并恢复总线状态。 */
}

/* 装载周期轮询定时器；装载失败时饱和累计 timer_fail_count。 */
static bool i2c_arm_poll(mos_i2c_async_demo_t *ctx)
{
    if(ctx == NULL || ctx->poll_period_ms == 0u)
    {
        return false;
    }

    ctx->poll_generation++;
    ctx->poll_timer = mos_post_later(&ctx->ao, ctx->poll_period_ms, I2C_EVT_POLL,
                                     ctx->poll_generation, NULL);
    return ctx->poll_timer != 0u;
}

/* 取消轮询定时器并清空句柄。 */
static void i2c_cancel_poll(mos_i2c_async_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    ctx->poll_generation++;
    if(ctx->poll_timer == 0u)
    {
        return;
    }
    (void)mos_time_cancel(ctx->poll_timer);
    ctx->poll_timer = 0u;
}

/* 为当前 I2C 事务装载超时；busy 状态下由 AO 调用。 */
static bool i2c_arm_timeout(mos_i2c_async_demo_t *ctx)
{
    if(ctx == NULL || ctx->timeout_ms == 0u)
    {
        return false;
    }

    ctx->timeout_generation++;
    ctx->timeout_timer = mos_post_later(&ctx->ao, ctx->timeout_ms, I2C_EVT_TIMEOUT,
                                        ctx->timeout_generation, NULL);
    return ctx->timeout_timer != 0u;
}

/* 取消当前事务超时定时器并清空句柄。 */
static void i2c_cancel_timeout(mos_i2c_async_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    ctx->timeout_generation++;
    if(ctx->timeout_timer == 0u)
    {
        return;
    }
    (void)mos_time_cancel(ctx->timeout_timer);
    ctx->timeout_timer = 0u;
}

/* 顶层兜底状态：忽略全部事件，仅作状态树根父态（返回 MOS_EVT_IGNORED）。 */
static mos_evt_rc_t i2c_top_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 空闲态启动异步读取；总线占用时不接受第二笔事务。 */
static mos_evt_rc_t i2c_idle_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_i2c_async_demo_t *ctx = (mos_i2c_async_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            i2c_cancel_poll((mos_i2c_async_demo_t *)ao->user);
            return MOS_EVT_OK;
        }

        case I2C_EVT_POLL:
            if(evt->arg != ctx->poll_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->poll_timer = 0u;
            ctx->txn_seq++;
            if(!i2c_arm_timeout(ctx))
            {
                i2c_sat_inc(&ctx->timer_fail_count);
                i2c_sat_inc(&ctx->error_count);
                if(!i2c_arm_poll(ctx))
                {
                    i2c_sat_inc(&ctx->timer_fail_count);
                }
                return MOS_EVT_OK;
            }
            ctx->bus_busy = true;
            MOS_TRAN(ao, I2C_S_BUSY);

        case I2C_EVT_ERROR:
            return MOS_EVT_OK;

        case MOS_SIG_INIT:
            if(!i2c_arm_poll(ctx))
            {
                i2c_sat_inc(&ctx->timer_fail_count);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 忙态处理完成或超时，释放总线占用并安排下一次轮询。 */
static mos_evt_rc_t i2c_busy_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_i2c_async_demo_t *ctx = (mos_i2c_async_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            i2c_hw_begin_read((mos_i2c_async_demo_t *)ao->user);
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            mos_i2c_async_demo_t *ctx = (mos_i2c_async_demo_t *)ao->user;

            i2c_cancel_timeout(ctx);
            ctx->bus_busy = false;
            return MOS_EVT_OK;
        }

        case I2C_EVT_DONE:
            if(evt->arg != ctx->txn_seq)
            {
                return MOS_EVT_OK;
            }
            ctx->last_value = (uint16_t)ctx->isr_value;
            i2c_sat_inc(&ctx->sample_count);
            (void)mos_publish(I2C_TOPIC_REPORT, I2C_EVT_REPORT, ctx->last_value, NULL);
            if(!i2c_arm_poll(ctx))
            {
                i2c_sat_inc(&ctx->timer_fail_count);
            }
            MOS_TRAN(ao, I2C_S_IDLE);

        case I2C_EVT_ERROR:
            if(evt->arg != ctx->txn_seq)
            {
                return MOS_EVT_OK;
            }
            i2c_hw_abort(ctx);
            i2c_sat_inc(&ctx->error_count);
            if(!i2c_arm_poll(ctx))
            {
                i2c_sat_inc(&ctx->timer_fail_count);
            }
            MOS_TRAN(ao, I2C_S_IDLE);

        case I2C_EVT_TIMEOUT:
            if(evt->arg != ctx->timeout_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->timeout_timer = 0u;
            i2c_hw_abort(ctx);
            i2c_sat_inc(&ctx->error_count);
            if(!i2c_arm_poll(ctx))
            {
                i2c_sat_inc(&ctx->timer_fail_count);
            }
            MOS_TRAN(ao, I2C_S_IDLE);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_i2c_states[I2C_S_COUNT] = {
    [I2C_S_TOP]  = MOS_STATE(MOS_STATE_NONE, i2c_top_handler),
    [I2C_S_IDLE] = MOS_STATE(I2C_S_TOP, i2c_idle_handler),
    [I2C_S_BUSY] = MOS_STATE(I2C_S_TOP, i2c_busy_handler)
};

/* 初始化并注册 I2C 异步事务 AO；仅注册不启动，由 mos_start 启动运行。 */
bool mos_i2c_async_demo_init(mos_i2c_async_demo_t *ctx, mos_evt_t *queue_storage,
                             uint8_t qsize, uint32_t poll_period_ms, uint32_t timeout_ms)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->poll_period_ms = poll_period_ms;
    ctx->timeout_ms = timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "i2c_async",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_i2c_states,
        .state_count = I2C_S_COUNT,
        .initial = I2C_S_IDLE,
        .prio = 5u
    });
}

/* 立即投递一次轮询事件，手动触发一笔读事务。 */
bool mos_i2c_async_demo_kick(mos_i2c_async_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, I2C_EVT_POLL, ctx->poll_generation, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_i2c_async_demo_complete_isr(mos_i2c_async_demo_t *ctx, bool ok, uint16_t value)
{
    if(ctx == NULL)
    {
        return false;
    }

    if(ok)
    {
        ctx->isr_value = value;
    }
    return mos_post_isr(&ctx->ao, ok ? I2C_EVT_DONE : I2C_EVT_ERROR,
                        ctx->txn_seq, NULL);
}

/* 读取最近一次读取值。 */
uint16_t mos_i2c_async_demo_last_value(const mos_i2c_async_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->last_value;
}

/* 读取成功读取累计数。 */
uint32_t mos_i2c_async_demo_sample_count(const mos_i2c_async_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->sample_count;
}

/* 读取总线错误累计数。 */
uint32_t mos_i2c_async_demo_error_count(const mos_i2c_async_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->error_count;
}
