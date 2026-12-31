/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "../mos.h"
#include <string.h>

/*
 * 传感器采样中心示例
 *
 * 目标：
 * 1. 演示“周期采样 -> ADC 完成 -> 上报 -> 回到休眠”的分层状态机。
 * 2. 演示 mos_post_later() 与 mos_post_later() 的搭配使用。
 * 3. 演示 publish/subscribe：采样中心只广播结果，不关心消费者是谁。
 */

enum {
    HUB_TOPIC_REPORT = 1u
};

enum {
    HUB_EVT_SAMPLE_TICK = 1,
    HUB_EVT_ADC_DONE,
    HUB_EVT_REPORT_DONE,
    HUB_EVT_POWER_LOW,
    HUB_EVT_POWER_OK,
    HUB_EVT_SAMPLE_REPORT
};

typedef enum {
    HUB_S_TOP = 0,
    HUB_S_ACTIVE,
    HUB_S_SLEEP,
    HUB_S_SAMPLE,
    HUB_S_REPORT,
    HUB_S_COUNT
} hub_state_id_t;

typedef struct {
    mos_ao_t       ao;
    uint32_t       normal_period_ms;    /* 正常采样周期，单位毫秒 */
    uint32_t       low_power_period_ms; /* 低功耗采样周期，单位毫秒 */
    uint32_t       current_period_ms;   /* 当前采用的周期，单位毫秒 */
    uint32_t       next_fake_value;     /* 下次模拟传感器值；AO 写入 */
    uint32_t       last_sample;         /* 最近一次采样值；AO 写入 */
    mos_timer_id_t sample_timer;        /* 下一次采样定时器句柄 */
    uint32_t       sample_generation;   /* 区分切换采样周期前已入队的事件 */
    mos_timer_id_t txn_timer;           /* 模拟转换定时器句柄 */
    uint32_t       txn_generation;      /* 区分取消前已入队的转换事件 */
    uint32_t       pending_sample;      /* 当前待完成的模拟样本 */
    mos_timer_id_t report_timer;        /* 报告完成定时器句柄 */
    uint32_t       report_generation;   /* 区分取消前已入队的报告事件 */
    uint32_t       timer_fail_count;    /* 定时器装载失败数；AO 饱和累计 */
} mos_sensor_hub_t;

typedef struct {
    mos_ao_t   ao;
    uint32_t   report_count;     /* 收到报告数；AO 饱和累计 */
    uint32_t   last_value;       /* 最近报告值 */
    mos_ao_id_t last_src;        /* 最近报告来源 AO */
} mos_sensor_listener_t;

static void hub_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

/* 向订阅者广播最近一次采样结果。 */
static void sensor_publish(mos_sensor_hub_t *ctx)
{
    (void)mos_publish(HUB_TOPIC_REPORT, HUB_EVT_SAMPLE_REPORT, ctx->last_sample, NULL);
}

static void hub_cancel_sample(mos_sensor_hub_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }
    ctx->sample_generation++;
    if(ctx->sample_timer != 0u)
    {
        (void)mos_time_cancel(ctx->sample_timer);
        ctx->sample_timer = 0u;
    }
}

static bool hub_arm_sample(mos_ao_t *ao, mos_sensor_hub_t *ctx)
{
    if(ao == NULL || ctx == NULL || ctx->current_period_ms == 0u)
    {
        if(ctx != NULL)
        {
            hub_sat_inc(&ctx->timer_fail_count);
        }
        return false;
    }
    ctx->sample_generation++;
    ctx->sample_timer = mos_post_later(ao, ctx->current_period_ms, HUB_EVT_SAMPLE_TICK,
                                       ctx->sample_generation, NULL);
    if(ctx->sample_timer == 0u)
    {
        hub_sat_inc(&ctx->timer_fail_count);
        return false;
    }
    return true;
}

static void hub_cancel_txn(mos_sensor_hub_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }
    ctx->txn_generation++;
    if(ctx->txn_timer != 0u)
    {
        (void)mos_time_cancel(ctx->txn_timer);
        ctx->txn_timer = 0u;
    }
}

static void hub_cancel_report(mos_sensor_hub_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }
    ctx->report_generation++;
    if(ctx->report_timer != 0u)
    {
        (void)mos_time_cancel(ctx->report_timer);
        ctx->report_timer = 0u;
    }
}

static bool hub_arm_aux(mos_ao_t *ao, mos_sensor_hub_t *ctx,
                        uint32_t delay, mos_sig_t sig,
                        uint32_t *generation, mos_timer_id_t *timer)
{
    if(ao == NULL || ctx == NULL || delay == 0u ||
       generation == NULL || timer == NULL)
    {
        if(ctx != NULL)
        {
            hub_sat_inc(&ctx->timer_fail_count);
        }
        return false;
    }
    (*generation)++;
    if(*timer != 0u)
    {
        (void)mos_time_cancel(*timer);
        *timer = 0u;
    }
    *timer = mos_post_later(ao, delay, sig, *generation, NULL);
    if(*timer == 0u)
    {
        hub_sat_inc(&ctx->timer_fail_count);
        return false;
    }
    return true;
}

/* ACTIVE：所有工作态的父状态，统一处理电源模式切换。 */
static mos_evt_rc_t hub_active(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_sensor_hub_t *ctx = (mos_sensor_hub_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_INIT:
        {
            (void)hub_arm_sample(ao, ctx);
            MOS_TRAN(ao, HUB_S_SLEEP);
        }

        case HUB_EVT_POWER_LOW:
            ctx->current_period_ms = ctx->low_power_period_ms;
            hub_cancel_txn(ctx);
            hub_cancel_report(ctx);
            hub_cancel_sample(ctx);
            if(mos_ao_state(&ctx->ao) == HUB_S_SLEEP)
            {
                (void)hub_arm_sample(ao, ctx);
            }
            else
            {
                (void)hub_arm_sample(ao, ctx);
                MOS_TRAN(ao, HUB_S_SLEEP);
            }
            return MOS_EVT_OK;

        case HUB_EVT_POWER_OK:
            ctx->current_period_ms = ctx->normal_period_ms;
            hub_cancel_txn(ctx);
            hub_cancel_report(ctx);
            hub_cancel_sample(ctx);
            if(mos_ao_state(&ctx->ao) == HUB_S_SLEEP)
            {
                (void)hub_arm_sample(ao, ctx);
            }
            else
            {
                (void)hub_arm_sample(ao, ctx);
                MOS_TRAN(ao, HUB_S_SLEEP);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* SLEEP：低功耗等待下一次采样窗口。 */
static mos_evt_rc_t hub_sleep(mos_ao_t *ao, const mos_evt_t *evt)
{
    switch(evt->sig)
    {
        case MOS_SIG_EXIT:
        {
            mos_sensor_hub_t *ctx = (mos_sensor_hub_t *)ao->user;

            hub_cancel_sample(ctx);
            return MOS_EVT_OK;
        }

        case HUB_EVT_SAMPLE_TICK:
        {
            mos_sensor_hub_t *ctx = (mos_sensor_hub_t *)ao->user;

            if(evt->arg != ctx->sample_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->sample_timer = 0u;
            ctx->pending_sample = ctx->next_fake_value;
            if(!hub_arm_aux(ao, ctx, 2u, HUB_EVT_ADC_DONE,
                            &ctx->txn_generation, &ctx->txn_timer))
            {
                (void)hub_arm_sample(ao, ctx);
                return MOS_EVT_OK;
            }
            ctx->next_fake_value++;
            MOS_TRAN(ao, HUB_S_SAMPLE);
        }

        default:
            return MOS_EVT_SUPER;
    }
}

/* SAMPLE：等待 ADC 完成事件。 */
static mos_evt_rc_t hub_sample(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_sensor_hub_t *ctx = (mos_sensor_hub_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_EXIT:
            hub_cancel_txn(ctx);
            return MOS_EVT_OK;

        case MOS_SIG_ENTRY:
        {
            return MOS_EVT_OK;
        }

        case HUB_EVT_ADC_DONE:
            if(evt->arg != ctx->txn_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->txn_timer = 0u;
            ctx->last_sample = ctx->pending_sample;
            if(!hub_arm_aux(ao, ctx, 1u, HUB_EVT_REPORT_DONE,
                            &ctx->report_generation, &ctx->report_timer))
            {
                sensor_publish(ctx);
                (void)hub_arm_sample(ao, ctx);
                MOS_TRAN(ao, HUB_S_SLEEP);
            }
            sensor_publish(ctx);
            MOS_TRAN(ao, HUB_S_REPORT);

        default:
            return MOS_EVT_SUPER;
    }
}

/* REPORT：广播结果，然后在回调完成后回到休眠。 */
static mos_evt_rc_t hub_report(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_sensor_hub_t *ctx = (mos_sensor_hub_t *)ao->user;

    switch(evt->sig)
    {
        case HUB_EVT_REPORT_DONE:
            if(evt->arg != ctx->report_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->report_timer = 0u;
            (void)hub_arm_sample(ao, ctx);
            MOS_TRAN(ao, HUB_S_SLEEP);

        case MOS_SIG_EXIT:
            hub_cancel_report(ctx);
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_hub_states[HUB_S_COUNT] = {
    [HUB_S_TOP] = MOS_STATE(MOS_STATE_NONE, hub_active),
    [HUB_S_ACTIVE] = MOS_STATE(HUB_S_TOP, hub_active),
    [HUB_S_SLEEP] = MOS_STATE(HUB_S_ACTIVE, hub_sleep),
    [HUB_S_SAMPLE] = MOS_STATE(HUB_S_ACTIVE, hub_sample),
    [HUB_S_REPORT] = MOS_STATE(HUB_S_ACTIVE, hub_report)
};

/* 监听 AO 状态处理：统计并记录采样报告；返回 mos_evt_rc_t 处理结果。 */
static mos_evt_rc_t sensor_listener_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_sensor_listener_t *ctx = (mos_sensor_listener_t *)ao->user;

    if(evt->sig != HUB_EVT_SAMPLE_REPORT)
    {
        return MOS_EVT_IGNORED;
    }

    hub_sat_inc(&ctx->report_count);
    ctx->last_value = evt->arg;
    ctx->last_src = evt->src;
    return MOS_EVT_OK;
}

static const mos_state_t g_sensor_listener_states[] = {
    MOS_STATE(MOS_STATE_NONE, sensor_listener_handler)
};

/* 初始化并注册传感器中心 AO；仅注册不启动，由 mos_start 启动运行。 */
bool mos_sensor_hub_init(mos_sensor_hub_t *ctx,
                         mos_evt_t *queue_storage, uint8_t qsize,
                         uint32_t normal_period_ms, uint32_t low_power_period_ms)
{
    if(ctx == NULL)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    if(queue_storage == NULL || qsize == 0u ||
       normal_period_ms == 0u || low_power_period_ms == 0u)
    {
        return false;
    }

    ctx->normal_period_ms = normal_period_ms;
    ctx->low_power_period_ms = low_power_period_ms;
    ctx->current_period_ms = normal_period_ms;
    ctx->next_fake_value = 1u;
    ctx->last_sample = 0u;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "sensor_hub",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_hub_states,
        .state_count = HUB_S_COUNT,
        .initial = HUB_S_ACTIVE,
        .prio = 5u
    });
}

/* 向中心 AO 投递电源模式切换事件（低功耗/正常）。 */
bool mos_sensor_hub_post_power(mos_sensor_hub_t *ctx, bool low_power)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, low_power ? HUB_EVT_POWER_LOW : HUB_EVT_POWER_OK, 0u, NULL);
}

/* 初始化并注册采样监听 AO 且订阅报告主题；仅注册不启动，由 mos_start 启动运行。 */
bool mos_sensor_listener_init(mos_sensor_listener_t *ctx,
                              mos_evt_t *queue_storage, uint8_t qsize)
{
    if(ctx == NULL || queue_storage == NULL)
    {
        return false;
    }

    ctx->report_count = 0u;
    ctx->last_value = 0u;
    ctx->last_src = MOS_AO_INVALID;

    if(!mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "sensor_mon",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_sensor_listener_states,
        .state_count = 1u,
        .initial = 0u,
        .prio = 1u
    }))
    {
        return false;
    }
    return mos_subscribe(&ctx->ao, HUB_TOPIC_REPORT);
}
