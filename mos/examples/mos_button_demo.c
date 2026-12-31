/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "../mos.h"

#include <stdbool.h>
#include <string.h>

/*
 * 按键服务示例
 *
 * 目标：
 * 1. 演示“输入事件 -> 去抖 -> 长按/短按/双击判定”的 HSM 写法。
 * 2. 演示 mos_post_later() 的典型用法：去抖、长按、双击窗口超时。
 * 3. 演示 mos_publish()：按键服务不直接调用业务模块，而是广播事件。
 *
 * 说明：
 * - 这里用 RAW_DOWN/RAW_UP 代表 GPIO 扫描层投递的稳定边沿。
 * - publish 发送的是“业务语义事件”，例如 SHORT/LONG/DOUBLE。
 * - ptr 字段没有在本例中使用，因此发布时统一传 NULL。
 */

enum {
    BTN_TOPIC_REPORT = 0u
};

enum {
    BTN_EVT_RAW_DOWN = 1,
    BTN_EVT_RAW_UP,
    BTN_EVT_DEBOUNCE_OK,
    BTN_EVT_LONG_TIMEOUT,
    BTN_EVT_DOUBLE_TIMEOUT,
    BTN_EVT_SHORT_REPORT,
    BTN_EVT_LONG_REPORT,
    BTN_EVT_DOUBLE_REPORT
};

typedef enum {
    BTN_S_TOP = 0,
    BTN_S_IDLE,
    BTN_S_DEBOUNCE_DOWN,
    BTN_S_PRESSED,
    BTN_S_WAIT_DOUBLE,
    BTN_S_COUNT
} button_state_id_t;

typedef struct {
    mos_ao_t       ao;
    bool           raw_down;       /* 最近采样的原始按下态；ISR 更新 */
    bool           long_reported;  /* 本次按压是否已上报长按；AO 更新 */
    uint32_t       debounce_ms;    /* 消抖时长，单位毫秒 */
    uint32_t       long_ms;        /* 长按门槛，单位毫秒 */
    uint32_t       double_ms;      /* 双击间隔上限，单位毫秒 */
    mos_timer_id_t debounce_timer; /* 消抖定时器句柄 */
    mos_timer_id_t long_timer;     /* 长按定时器句柄 */
    mos_timer_id_t double_timer;   /* 双击窗口定时器句柄 */
    uint32_t       debounce_generation; /* 区分取消前已入队的消抖事件 */
    uint32_t       long_generation; /* 区分取消前已入队的长按事件 */
    uint32_t       double_generation;/* 区分取消前已入队的双击事件 */
    uint32_t       timer_fail_count; /* 定时器装载失败数；AO 饱和累计 */
} mos_button_service_t;

typedef struct {
    mos_ao_t  ao;
    uint32_t  short_count;         /* 收到短按数；AO 饱和累计 */
    uint32_t  long_count;          /* 收到长按数；AO 饱和累计 */
    uint32_t  double_count;        /* 收到双击数；AO 饱和累计 */
    mos_sig_t last_sig;            /* 最近一次按键信号 */
    mos_ao_id_t last_src;          /* 最近事件来源 AO */
} mos_button_monitor_t;

static void button_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

static bool button_arm_timer(mos_ao_t *ao, mos_button_service_t *ctx,
                             uint32_t delay, mos_sig_t sig,
                             uint32_t *generation, mos_timer_id_t *timer)
{
    if(ao == NULL || ctx == NULL || generation == NULL || timer == NULL || delay == 0u)
    {
        if(ctx != NULL)
        {
            button_sat_inc(&ctx->timer_fail_count);
        }
        return false;
    }
    (*generation)++;
    *timer = mos_post_later(ao, delay, sig, *generation, NULL);
    if(*timer == 0u)
    {
        button_sat_inc(&ctx->timer_fail_count);
        return false;
    }
    return true;
}

/* 向订阅者广播一个按键语义事件。 */
static void button_publish(mos_button_service_t *ctx, mos_sig_t sig)
{
    (void)ctx;
    (void)mos_publish(BTN_TOPIC_REPORT, sig, 0u, NULL);
}

/* IDLE：等待一次新的按下边沿。 */
static mos_evt_rc_t button_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_button_service_t *ctx = (mos_button_service_t *)ao->user;

    switch(evt->sig)
    {
        case BTN_EVT_RAW_DOWN:
            ctx->raw_down = true;
            if(!button_arm_timer(ao, ctx, ctx->debounce_ms, BTN_EVT_DEBOUNCE_OK,
                                 &ctx->debounce_generation, &ctx->debounce_timer))
            {
                ctx->raw_down = false;
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, BTN_S_DEBOUNCE_DOWN);

        case BTN_EVT_RAW_UP:
            ctx->raw_down = false;
            return MOS_EVT_IGNORED;

        default:
            return MOS_EVT_SUPER;
    }
}

/* DEBOUNCE_DOWN：等待去抖超时，再决定是否算作有效按下。 */
static mos_evt_rc_t button_debounce_down(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_button_service_t *ctx = (mos_button_service_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_EXIT:
            ctx->debounce_generation++;
            if(ctx->debounce_timer != 0u)
            {
                (void)mos_time_cancel(ctx->debounce_timer);
                ctx->debounce_timer = 0u;
            }
            return MOS_EVT_OK;

        case BTN_EVT_RAW_DOWN:
            ctx->raw_down = true;
            return MOS_EVT_OK;

        case BTN_EVT_RAW_UP:
            ctx->raw_down = false;
            return MOS_EVT_OK;

        case BTN_EVT_DEBOUNCE_OK:
            if(evt->arg != ctx->debounce_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->debounce_timer = 0u;
            if(ctx->raw_down)
            {
                ctx->long_reported = false;
                if(!button_arm_timer(ao, ctx, ctx->long_ms, BTN_EVT_LONG_TIMEOUT,
                                     &ctx->long_generation, &ctx->long_timer))
                {
                    ctx->raw_down = false;
                    MOS_TRAN(ao, BTN_S_IDLE);
                }
                MOS_TRAN(ao, BTN_S_PRESSED);
            }
            else
            {
                MOS_TRAN(ao, BTN_S_IDLE);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* PRESSED：按键已稳定按下，等待长按超时或抬起。 */
static mos_evt_rc_t button_pressed(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_button_service_t *ctx = (mos_button_service_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_EXIT:
        {
            mos_button_service_t *ctx = (mos_button_service_t *)ao->user;

            ctx->long_generation++;
            if(ctx->long_timer != 0u)
            {
                (void)mos_time_cancel(ctx->long_timer);
                ctx->long_timer = 0u;
            }
            return MOS_EVT_OK;
        }

        case BTN_EVT_RAW_UP:
            ctx->raw_down = false;
            if(ctx->long_reported)
            {
                MOS_TRAN(ao, BTN_S_IDLE);
            }
            else
            {
                if(!button_arm_timer(ao, ctx, ctx->double_ms, BTN_EVT_DOUBLE_TIMEOUT,
                                     &ctx->double_generation, &ctx->double_timer))
                {
                    MOS_TRAN(ao, BTN_S_IDLE);
                }
                MOS_TRAN(ao, BTN_S_WAIT_DOUBLE);
            }
            return MOS_EVT_OK;

        case BTN_EVT_LONG_TIMEOUT:
            if(evt->arg != ctx->long_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->long_timer = 0u;
            ctx->long_reported = true;
            button_publish(ctx, BTN_EVT_LONG_REPORT);
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* WAIT_DOUBLE：等待第二次按下；超时则认定为单击。 */
static mos_evt_rc_t button_wait_double(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_button_service_t *ctx = (mos_button_service_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            mos_button_service_t *ctx = (mos_button_service_t *)ao->user;

            ctx->double_generation++;
            if(ctx->double_timer != 0u)
            {
                (void)mos_time_cancel(ctx->double_timer);
                ctx->double_timer = 0u;
            }
            return MOS_EVT_OK;
        }

        case BTN_EVT_RAW_DOWN:
            ctx->raw_down = true;
            button_publish(ctx, BTN_EVT_DOUBLE_REPORT);
            MOS_TRAN(ao, BTN_S_IDLE);

        case BTN_EVT_DOUBLE_TIMEOUT:
            if(evt->arg != ctx->double_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->double_timer = 0u;
            button_publish(ctx, BTN_EVT_SHORT_REPORT);
            MOS_TRAN(ao, BTN_S_IDLE);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_button_states[BTN_S_COUNT] = {
    [BTN_S_TOP] = MOS_STATE(MOS_STATE_NONE, button_idle),
    [BTN_S_IDLE] = MOS_STATE(BTN_S_TOP, button_idle),
    [BTN_S_DEBOUNCE_DOWN] = MOS_STATE(BTN_S_TOP, button_debounce_down),
    [BTN_S_PRESSED] = MOS_STATE(BTN_S_TOP, button_pressed),
    [BTN_S_WAIT_DOUBLE] = MOS_STATE(BTN_S_TOP, button_wait_double)
};

/* 监听并统计按键事件，同时记录其信号和来源 AO。 */
static mos_evt_rc_t button_monitor_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_button_monitor_t *ctx = (mos_button_monitor_t *)ao->user;

    ctx->last_sig = evt->sig;
    ctx->last_src = evt->src;

    switch(evt->sig)
    {
        case BTN_EVT_SHORT_REPORT:
            button_sat_inc(&ctx->short_count);
            return MOS_EVT_OK;

        case BTN_EVT_LONG_REPORT:
            button_sat_inc(&ctx->long_count);
            return MOS_EVT_OK;

        case BTN_EVT_DOUBLE_REPORT:
            button_sat_inc(&ctx->double_count);
            return MOS_EVT_OK;

        default:
            return MOS_EVT_IGNORED;
    }
}

static const mos_state_t g_button_monitor_states[] = {
    MOS_STATE(MOS_STATE_NONE, button_monitor_handler)
};

/* 初始化并注册按键服务 AO；仅注册不启动，由 mos_start 启动运行。 */
bool mos_button_service_init(mos_button_service_t *ctx,
                             mos_evt_t *queue_storage, uint8_t qsize,
                             uint32_t debounce_ms, uint32_t long_ms, uint32_t double_ms)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->debounce_ms = debounce_ms;
    ctx->long_ms = long_ms;
    ctx->double_ms = double_ms;

    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "button_ao",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_button_states,
        .state_count = BTN_S_COUNT,
        .initial = BTN_S_IDLE,
        .prio = 6u
    });
}

/* 输入接口：
 * - 通常由 GPIO 扫描服务或中断后半部调用
 * - 这里只做浅封装，便于上层用 down/up 表达物理边沿
 */
bool mos_button_service_input(mos_button_service_t *ctx, bool down)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, down ? BTN_EVT_RAW_DOWN : BTN_EVT_RAW_UP, 0u, NULL);
}

/* 初始化并注册按键监听 AO 且订阅报告主题；仅注册不启动，由 mos_start 启动运行。 */
bool mos_button_monitor_init(mos_button_monitor_t *ctx,
                             mos_evt_t *queue_storage, uint8_t qsize)
{
    if(ctx == NULL || queue_storage == NULL)
    {
        return false;
    }

    ctx->short_count = 0u;
    ctx->long_count = 0u;
    ctx->double_count = 0u;
    ctx->last_sig = 0u;
    ctx->last_src = MOS_AO_INVALID;

    if(!mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "button_mon",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_button_monitor_states,
        .state_count = 1u,
        .initial = 0u,
        .prio = 2u
    }))
    {
        return false;
    }
    return mos_subscribe(&ctx->ao, BTN_TOPIC_REPORT);
}
