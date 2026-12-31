/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * SPI 传感器轮询示例
 *
 * 模式：
 * - IDLE 状态用定时器周期触发一次采样
 * - BUSY 状态等待 SPI 完成中断或超时
 * - 完成后把结果留在上下文中，供上层读取
 */

enum {
    SPI_EVT_POLL = 1u,
    SPI_EVT_DONE,
    SPI_EVT_ERROR,
    SPI_EVT_TIMEOUT
};

enum {
    SPI_S_TOP = 0u,
    SPI_S_IDLE,
    SPI_S_BUSY,
    SPI_S_COUNT
};

typedef struct {
    mos_ao_t      ao;
    mos_timer_id_t poll_timer;       /* 周期采样定时器句柄 */
    mos_timer_id_t timeout_timer;    /* SPI 事务超时句柄 */
    uint32_t      poll_generation;    /* 区分取消前已入队的采样事件 */
    uint32_t      timeout_generation;/* 区分取消前已入队的超时事件 */
    uint32_t      txn_seq;            /* 当前事务序号；ISR 完成事件使用 */
    volatile uint32_t isr_result;     /* ISR 发布的状态与样本，AO 读取 */
    uint32_t      poll_period_ms;    /* 采样周期，单位毫秒 */
    uint32_t      timeout_ms;        /* SPI 超时，单位毫秒 */
    uint8_t       last_status;       /* 最近一次设备状态；AO 写入 */
    uint16_t      last_value;        /* 最近一次传感器值；AO 写入 */
    uint32_t      sample_count;      /* 成功采样数；AO 饱和累计 */
    uint32_t      error_count;       /* SPI 错误数；AO 饱和累计 */
    uint32_t      timer_fail_count;  /* 定时器装载失败数；AO 饱和累计 */
    bool          bus_busy;          /* SPI 总线占用标记；AO 写入 */
} mos_spi_sensor_demo_t;

static void spi_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

/* 启动一次 SPI 传输；示例中为空实现，实际工程对接外设。 */
static void spi_hw_begin_transfer(mos_spi_sensor_demo_t *ctx)
{
    (void)ctx;
}

/* 中止当前 SPI 传输；示例中为空实现。 */
static void spi_hw_abort(mos_spi_sensor_demo_t *ctx)
{
    (void)ctx;
}

/* 装载周期采样定时器；装载失败时饱和累计 timer_fail_count。 */
static bool spi_arm_poll(mos_spi_sensor_demo_t *ctx)
{
    if(ctx == NULL || ctx->poll_period_ms == 0u)
    {
        return false;
    }

    ctx->poll_generation++;
    ctx->poll_timer = mos_post_later(&ctx->ao, ctx->poll_period_ms, SPI_EVT_POLL,
                                     ctx->poll_generation, NULL);
    return ctx->poll_timer != 0u;
}

/* 取消周期采样定时器并清空句柄。 */
static void spi_cancel_poll(mos_spi_sensor_demo_t *ctx)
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

/* 为当前 SPI 事务装载超时；由 AO 在 busy 状态调用。 */
static bool spi_arm_timeout(mos_spi_sensor_demo_t *ctx)
{
    if(ctx == NULL || ctx->timeout_ms == 0u)
    {
        return false;
    }

    ctx->timeout_generation++;
    ctx->timeout_timer = mos_post_later(&ctx->ao, ctx->timeout_ms, SPI_EVT_TIMEOUT,
                                        ctx->timeout_generation, NULL);
    return ctx->timeout_timer != 0u;
}

/* 取消当前事务超时定时器并清空句柄。 */
static void spi_cancel_timeout(mos_spi_sensor_demo_t *ctx)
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
static mos_evt_rc_t spi_top_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 空闲态启动读取事务，并避免总线忙时重入外设。 */
static mos_evt_rc_t spi_idle_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_spi_sensor_demo_t *ctx = (mos_spi_sensor_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            spi_cancel_poll((mos_spi_sensor_demo_t *)ao->user);
            return MOS_EVT_OK;
        }

        case SPI_EVT_POLL:
            if(evt->arg != ctx->poll_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->poll_timer = 0u;
            ctx->txn_seq++;
            if(!spi_arm_timeout(ctx))
            {
                spi_sat_inc(&ctx->timer_fail_count);
                spi_sat_inc(&ctx->error_count);
                if(!spi_arm_poll(ctx))
                {
                    spi_sat_inc(&ctx->timer_fail_count);
                }
                return MOS_EVT_OK;
            }
            ctx->bus_busy = true;
            MOS_TRAN(ao, SPI_S_BUSY);

        case SPI_EVT_ERROR:
            return MOS_EVT_OK;

        case MOS_SIG_INIT:
            if(!spi_arm_poll(ctx))
            {
                spi_sat_inc(&ctx->timer_fail_count);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 忙态收敛完成/超时结果，清理事务并恢复采样周期。 */
static mos_evt_rc_t spi_busy_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_spi_sensor_demo_t *ctx = (mos_spi_sensor_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            spi_hw_begin_transfer((mos_spi_sensor_demo_t *)ao->user);
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            mos_spi_sensor_demo_t *ctx = (mos_spi_sensor_demo_t *)ao->user;

            spi_cancel_timeout(ctx);
            ctx->bus_busy = false;
            return MOS_EVT_OK;
        }

        case SPI_EVT_DONE:
            if(evt->arg != ctx->txn_seq)
            {
                return MOS_EVT_OK;
            }
            ctx->last_status = (uint8_t)((ctx->isr_result >> 16u) & 0xFFu);
            ctx->last_value = (uint16_t)(ctx->isr_result & 0xFFFFu);
            spi_sat_inc(&ctx->sample_count);
            if(!spi_arm_poll(ctx))
            {
                spi_sat_inc(&ctx->timer_fail_count);
            }
            MOS_TRAN(ao, SPI_S_IDLE);

        case SPI_EVT_ERROR:
            if(evt->arg != ctx->txn_seq)
            {
                return MOS_EVT_OK;
            }
            spi_hw_abort(ctx);
            spi_sat_inc(&ctx->error_count);
            if(!spi_arm_poll(ctx))
            {
                spi_sat_inc(&ctx->timer_fail_count);
            }
            MOS_TRAN(ao, SPI_S_IDLE);

        case SPI_EVT_TIMEOUT:
            if(evt->arg != ctx->timeout_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->timeout_timer = 0u;
            spi_hw_abort(ctx);
            spi_sat_inc(&ctx->error_count);
            if(!spi_arm_poll(ctx))
            {
                spi_sat_inc(&ctx->timer_fail_count);
            }
            MOS_TRAN(ao, SPI_S_IDLE);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_spi_states[SPI_S_COUNT] = {
    [SPI_S_TOP]  = MOS_STATE(MOS_STATE_NONE, spi_top_handler),
    [SPI_S_IDLE] = MOS_STATE(SPI_S_TOP, spi_idle_handler),
    [SPI_S_BUSY] = MOS_STATE(SPI_S_TOP, spi_busy_handler)
};

/* 初始化并注册 SPI 传感器 AO；仅注册不启动，由 mos_start 启动运行。 */
bool mos_spi_sensor_demo_init(mos_spi_sensor_demo_t *ctx, mos_evt_t *queue_storage,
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
        .name = "spi_sensor",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_spi_states,
        .state_count = SPI_S_COUNT,
        .initial = SPI_S_IDLE,
        .prio = 5u
    });
}

/* 立即投递一次轮询事件，手动触发一笔 SPI 事务。 */
bool mos_spi_sensor_demo_kick(mos_spi_sensor_demo_t *ctx)
{
    if(ctx == NULL || ctx->bus_busy)
    {
        return false;
    }

    /* 取消已挂起的周期 poll，避免 kick 与旧定时器双触发。 */
    spi_cancel_poll(ctx);
    return mos_post(&ctx->ao, SPI_EVT_POLL, ctx->poll_generation, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_spi_sensor_demo_complete_isr(mos_spi_sensor_demo_t *ctx, uint8_t status, uint16_t value)
{
    uint32_t packed;

    if(ctx == NULL)
    {
        return false;
    }

    packed = ((uint32_t)status << 16u) | (uint32_t)value;
    ctx->isr_result = packed;
    return mos_post_isr(&ctx->ao, SPI_EVT_DONE, ctx->txn_seq, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_spi_sensor_demo_error_isr(mos_spi_sensor_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, SPI_EVT_ERROR, ctx->txn_seq, NULL);
}

/* 读取最近一次传感器值。 */
uint16_t mos_spi_sensor_demo_last_value(const mos_spi_sensor_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->last_value;
}

/* 读取最近一次设备状态字节。 */
uint8_t mos_spi_sensor_demo_last_status(const mos_spi_sensor_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->last_status;
}

/* 读取成功采样累计数。 */
uint32_t mos_spi_sensor_demo_sample_count(const mos_spi_sensor_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->sample_count;
}

/* 读取 SPI 错误累计数。 */
uint32_t mos_spi_sensor_demo_error_count(const mos_spi_sensor_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->error_count;
}
