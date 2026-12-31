/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * ADC 周期采样示例
 *
 * 模式：
 * - 周期定时器触发采样
 * - ADC 完成中断回报结果
 * - AO 内部维护原始值、平均值和错误计数
 */

enum {
    ADC_EVT_SAMPLE = 1u,
    ADC_EVT_DONE,
    ADC_EVT_ERROR,
    ADC_EVT_TIMEOUT,
    ADC_EVT_REPORT
};

enum {
    ADC_S_TOP = 0u,
    ADC_S_IDLE,
    ADC_S_BUSY,
    ADC_S_COUNT
};

#define ADC_TOPIC_REPORT 0u
#ifndef ADC_DEMO_AVG_WINDOW
#define ADC_DEMO_AVG_WINDOW 256u
#endif

typedef char adc_avg_window_must_be_power_of_two[
    ((ADC_DEMO_AVG_WINDOW > 0u) &&
     ((ADC_DEMO_AVG_WINDOW & (ADC_DEMO_AVG_WINDOW - 1u)) == 0u) &&
     (ADC_DEMO_AVG_WINDOW <= (UINT32_MAX / UINT16_MAX))) ? 1 : -1];

typedef struct {
    mos_ao_t      ao;
    mos_timer_id_t poll_timer;       /* 周期采样定时器句柄 */
    mos_timer_id_t timeout_timer;    /* 当前转换超时句柄 */
    uint32_t      poll_generation;    /* 区分取消前已入队的采样事件 */
    uint32_t      timeout_generation;/* 区分取消前已入队的超时事件 */
    uint32_t      conv_seq;           /* 当前转换序号；ISR 完成事件使用 */
    volatile uint32_t isr_sample;     /* ISR 发布的样本值，AO 读取 */
    uint32_t      poll_period_ms;    /* 采样周期，单位毫秒 */
    uint32_t      timeout_ms;        /* 转换超时，单位毫秒 */
    uint16_t      last_value;        /* 最近一次采样值；AO 写入 */
    uint16_t      average_value;     /* 最近一次计算均值；AO 写入 */
    uint32_t      sum;               /* 当前均值窗口累计和；AO 写入 */
    uint32_t      sample_count;      /* 当前均值窗口样本数；AO 写入 */
    uint32_t      error_count;       /* 采样错误数；AO 饱和累计 */
    uint32_t      timer_fail_count;  /* 定时器装载失败数；AO 饱和累计 */
    bool          bus_busy;          /* ADC 总线占用标记；AO 写入 */
} mos_adc_sample_demo_t;

static void adc_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

/* 启动一次 ADC 转换；示例中为空实现，实际工程对接外设。 */
static void adc_hw_start_conversion(mos_adc_sample_demo_t *ctx)
{
    (void)ctx;
}

/* 停止当前 ADC 转换并释放总线；示例中为空实现。 */
static void adc_hw_stop(mos_adc_sample_demo_t *ctx)
{
    (void)ctx;
}

/* 装载周期采样定时器；装载失败时饱和累计 timer_fail_count。 */
static bool adc_arm_poll(mos_adc_sample_demo_t *ctx)
{
    if(ctx == NULL || ctx->poll_period_ms == 0u)
    {
        return false;
    }

    ctx->poll_generation++;
    ctx->poll_timer = mos_post_later(&ctx->ao, ctx->poll_period_ms, ADC_EVT_SAMPLE,
                                     ctx->poll_generation, NULL);
    return ctx->poll_timer != 0u;
}

/* 取消周期采样定时器并清空句柄。 */
static void adc_cancel_poll(mos_adc_sample_demo_t *ctx)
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

/* 为当前转换装载超时；失败由忙态事件路径统计并收尾。 */
static bool adc_arm_timeout(mos_adc_sample_demo_t *ctx)
{
    if(ctx == NULL || ctx->timeout_ms == 0u)
    {
        return false;
    }

    ctx->timeout_generation++;
    ctx->timeout_timer = mos_post_later(&ctx->ao, ctx->timeout_ms, ADC_EVT_TIMEOUT,
                                        ctx->timeout_generation, NULL);
    return ctx->timeout_timer != 0u;
}

/* 取消当前转换超时定时器并清空句柄。 */
static void adc_cancel_timeout(mos_adc_sample_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    ctx->timeout_generation++;
    if(ctx->timeout_timer != 0u)
    {
        (void)mos_time_cancel(ctx->timeout_timer);
        ctx->timeout_timer = 0u;
    }
}

/* 顶层兜底状态：忽略全部事件，仅作状态树根父态（返回 MOS_EVT_IGNORED）。 */
static mos_evt_rc_t adc_top_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 空闲态按周期启动采样，并在完成后发布结果或转入错误处理。 */
static mos_evt_rc_t adc_idle_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_adc_sample_demo_t *ctx = (mos_adc_sample_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_EXIT:
        {
            adc_cancel_poll((mos_adc_sample_demo_t *)ao->user);
            return MOS_EVT_OK;
        }

        case ADC_EVT_SAMPLE:
            if(evt->arg != ctx->poll_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->poll_timer = 0u;
            ctx->conv_seq++;
            if(!adc_arm_timeout(ctx))
            {
                adc_sat_inc(&ctx->timer_fail_count);
                adc_sat_inc(&ctx->error_count);
                if(!adc_arm_poll(ctx))
                {
                    adc_sat_inc(&ctx->timer_fail_count);
                }
                return MOS_EVT_OK;
            }
            ctx->bus_busy = true;
            MOS_TRAN(ao, ADC_S_BUSY);

        case ADC_EVT_ERROR:
            return MOS_EVT_OK;

        case MOS_SIG_INIT:
            if(!adc_arm_poll(ctx))
            {
                adc_sat_inc(&ctx->timer_fail_count);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 转换期间匹配完成/超时事件，清理定时器并恢复下一轮采样。 */
static mos_evt_rc_t adc_busy_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_adc_sample_demo_t *ctx = (mos_adc_sample_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            adc_hw_start_conversion((mos_adc_sample_demo_t *)ao->user);
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            mos_adc_sample_demo_t *ctx = (mos_adc_sample_demo_t *)ao->user;

            adc_cancel_timeout(ctx);
            ctx->bus_busy = false;
            return MOS_EVT_OK;
        }

        case ADC_EVT_DONE:
            if(evt->arg != ctx->conv_seq)
            {
                return MOS_EVT_OK;
            }
            ctx->last_value = (uint16_t)ctx->isr_sample;
            ctx->sample_count++;
            ctx->sum += ctx->last_value;
            if(ctx->sample_count == ADC_DEMO_AVG_WINDOW)
            {
                ctx->average_value = (uint16_t)(ctx->sum / ADC_DEMO_AVG_WINDOW);
                ctx->sum = 0u;
                ctx->sample_count = 0u;
                (void)mos_publish(ADC_TOPIC_REPORT, ADC_EVT_REPORT, ctx->average_value, NULL);
            }
            if(!adc_arm_poll(ctx))
            {
                adc_sat_inc(&ctx->timer_fail_count);
            }
            MOS_TRAN(ao, ADC_S_IDLE);

        case ADC_EVT_ERROR:
            if(evt->arg != ctx->conv_seq)
            {
                return MOS_EVT_OK;
            }
            adc_hw_stop(ctx);
            adc_sat_inc(&ctx->error_count);
            if(!adc_arm_poll(ctx))
            {
                adc_sat_inc(&ctx->timer_fail_count);
            }
            MOS_TRAN(ao, ADC_S_IDLE);

        case ADC_EVT_TIMEOUT:
            if(evt->arg != ctx->timeout_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->timeout_timer = 0u;
            adc_hw_stop(ctx);
            adc_sat_inc(&ctx->error_count);
            if(!adc_arm_poll(ctx))
            {
                adc_sat_inc(&ctx->timer_fail_count);
            }
            MOS_TRAN(ao, ADC_S_IDLE);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_adc_states[ADC_S_COUNT] = {
    [ADC_S_TOP]  = MOS_STATE(MOS_STATE_NONE, adc_top_handler),
    [ADC_S_IDLE] = MOS_STATE(ADC_S_TOP, adc_idle_handler),
    [ADC_S_BUSY] = MOS_STATE(ADC_S_TOP, adc_busy_handler)
};

/* 初始化并注册 ADC 采样 AO；仅注册不启动，由 mos_start 启动运行。 */
bool mos_adc_sample_demo_init(mos_adc_sample_demo_t *ctx, mos_evt_t *queue_storage,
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
        .name = "adc_sample",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_adc_states,
        .state_count = ADC_S_COUNT,
        .initial = ADC_S_IDLE,
        .prio = 4u
    });
}

/* 立即投递一次采样事件，手动触发一轮转换。 */
bool mos_adc_sample_demo_kick(mos_adc_sample_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, ADC_EVT_SAMPLE, ctx->poll_generation, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_adc_sample_demo_complete_isr(mos_adc_sample_demo_t *ctx, uint16_t value)
{
    if(ctx == NULL)
    {
        return false;
    }

    ctx->isr_sample = value;
    return mos_post_isr(&ctx->ao, ADC_EVT_DONE, ctx->conv_seq, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_adc_sample_demo_error_isr(mos_adc_sample_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, ADC_EVT_ERROR, ctx->conv_seq, NULL);
}

/* 读取最近一次采样值。 */
uint16_t mos_adc_sample_demo_last_value(const mos_adc_sample_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->last_value;
}

/* 读取当前均值窗口的平均值。 */
uint16_t mos_adc_sample_demo_average_value(const mos_adc_sample_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->average_value;
}

/* 读取当前均值窗口的样本数。 */
uint32_t mos_adc_sample_demo_sample_count(const mos_adc_sample_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->sample_count;
}

/* 读取采样错误累计数。 */
uint32_t mos_adc_sample_demo_error_count(const mos_adc_sample_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->error_count;
}
