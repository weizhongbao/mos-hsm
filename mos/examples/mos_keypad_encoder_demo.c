/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * Keypad / Encoder 输入面板示例
 *
 * 设计重点：
 * - 用一个周期扫描 AO 统一处理矩阵键盘/离散按键和旋钮编码器
 * - 键值做软去抖，旋钮用 AB 相位表解码，业务层只接收语义化事件
 * - 外部驱动只需要更新 sample_keys / sample_enc_ab，扫描和判定全部收口到 AO
 */

enum {
    PANEL_TOPIC_REPORT = 0u
};

enum {
    PANEL_EVT_SCAN = 1u,
    PANEL_EVT_SUSPEND,
    PANEL_EVT_RESUME,
    PANEL_EVT_REPORT_KEY_DOWN,
    PANEL_EVT_REPORT_KEY_UP,
    PANEL_EVT_REPORT_ENC_CW,
    PANEL_EVT_REPORT_ENC_CCW
};

enum {
    PANEL_S_TOP = 0u,
    PANEL_S_ACTIVE,
    PANEL_S_SUSPENDED,
    PANEL_S_COUNT
};

#define PANEL_KEY_COUNT         4u
#define PANEL_KEY_DEBOUNCE_TICKS  2u

typedef struct {
    mos_ao_t       ao;
    mos_timer_id_t scan_timer;          /* 周期扫描句柄 */
    uint32_t       scan_generation;     /* 区分挂起前已入队的扫描事件 */
    uint32_t       scan_period_ms;      /* 扫描间隔，单位毫秒 */
    uint32_t       timer_fail_count;    /* 定时器装载失败数；AO 饱和累计 */
    uint8_t        sample_keys;         /* 最近读取的原始按键位图 */
    uint8_t        sample_enc_ab;       /* 最近读取的编码器 AB 两位 */
    uint8_t        stable_keys;         /* 消抖后的按键位图；AO 写入 */
    uint8_t        key_integrator[PANEL_KEY_COUNT]; /* 每键消抖积分；AO 写入 */
    uint8_t        prev_enc_ab;         /* 上次编码器 AB 状态 */
    int8_t         enc_accum;           /* 未满一步的编码器增量 */
    int32_t        enc_position;        /* 累计位置，单位步 */
    uint32_t       key_down_count;      /* 按下事件数；AO 饱和累计 */
    uint32_t       key_up_count;        /* 释放事件数；AO 饱和累计 */
    uint32_t       enc_cw_count;        /* 顺时针步数；AO 饱和累计 */
    uint32_t       enc_ccw_count;       /* 逆时针步数；AO 饱和累计 */
    uint32_t       enc_saturate_count;  /* 位置饱和次数；AO 饱和累计 */
} mos_keypad_encoder_demo_t;

static void panel_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

/* 向订阅者广播一个面板语义事件。 */
static void panel_publish(mos_keypad_encoder_demo_t *ctx, mos_sig_t sig, uint32_t arg)
{
    if(ctx == NULL)
    {
        return;
    }

    (void)mos_publish(PANEL_TOPIC_REPORT, sig, arg, NULL);
}

/* 临界区内读取最新原始按键位图与编码器 AB 相样本。 */
static void panel_hw_sample(mos_keypad_encoder_demo_t *ctx, uint8_t *keys, uint8_t *enc_ab)
{
    mos_crit_token_t key;

    if(ctx == NULL || keys == NULL || enc_ab == NULL)
    {
        return;
    }

    key = mos_critical_enter_save();
    *keys = ctx->sample_keys;
    *enc_ab = (uint8_t)(ctx->sample_enc_ab & 0x03u);
    mos_critical_exit_restore(key);
}

/* 取消周期扫描定时器并清空句柄。 */
static void panel_cancel_scan(mos_keypad_encoder_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    ctx->scan_generation++;
    if(ctx->scan_timer == 0u)
    {
        return;
    }
    (void)mos_time_cancel(ctx->scan_timer);
    ctx->scan_timer = 0u;
}

/* 装载周期扫描定时器；装载失败时饱和累计 timer_fail_count。 */
static bool panel_arm_scan(mos_ao_t *ao, mos_keypad_encoder_demo_t *ctx)
{
    if(ao == NULL || ctx == NULL || ctx->scan_period_ms == 0u)
    {
        return false;
    }

    ctx->scan_generation++;
    ctx->scan_timer = mos_post_later(ao, ctx->scan_period_ms, PANEL_EVT_SCAN,
                                     ctx->scan_generation, NULL);
    if(ctx->scan_timer == 0u)
    {
        panel_sat_inc(&ctx->timer_fail_count);
        return false;
    }
    return true;
}

/* 用 AB 相状态表解码一次编码器增量，返回 -1/0/+1。 */
static int8_t panel_encoder_delta(uint8_t prev_ab, uint8_t next_ab)
{
    static const int8_t s_delta[16] = {
        0, -1,  1,  0,
        1,  0,  0, -1,
       -1,  0,  0,  1,
        0,  1, -1,  0
    };

    return s_delta[((prev_ab & 0x03u) << 2u) | (next_ab & 0x03u)];
}

/* 对各键独立积分消抖，只在稳定边沿变化时发布按下/释放事件。 */
static void panel_process_keys(mos_keypad_encoder_demo_t *ctx, uint8_t raw_keys)
{
    uint8_t i;
    uint8_t bit;
    bool raw_down;
    bool stable_down;

    if(ctx == NULL)
    {
        return;
    }

    for(i = 0u; i < PANEL_KEY_COUNT; i++)
    {
        bit = (uint8_t)(1u << i);
        raw_down = (raw_keys & bit) != 0u;
        stable_down = (ctx->stable_keys & bit) != 0u;

        if(raw_down == stable_down)
        {
            ctx->key_integrator[i] = 0u;
            continue;
        }

        if(ctx->key_integrator[i] < PANEL_KEY_DEBOUNCE_TICKS)
        {
            ctx->key_integrator[i]++;
        }
        if(ctx->key_integrator[i] < PANEL_KEY_DEBOUNCE_TICKS)
        {
            continue;
        }

        ctx->key_integrator[i] = 0u;
        if(raw_down)
        {
            ctx->stable_keys |= bit;
            panel_sat_inc(&ctx->key_down_count);
            panel_publish(ctx, PANEL_EVT_REPORT_KEY_DOWN, i);
        }
        else
        {
            ctx->stable_keys &= (uint8_t)~bit;
            panel_sat_inc(&ctx->key_up_count);
            panel_publish(ctx, PANEL_EVT_REPORT_KEY_UP, i);
        }
    }
}

/* 根据 Gray 状态转换累积步进，非法跳变不改变位置。 */
static void panel_process_encoder(mos_keypad_encoder_demo_t *ctx, uint8_t enc_ab)
{
    int8_t delta;

    if(ctx == NULL)
    {
        return;
    }

    delta = panel_encoder_delta(ctx->prev_enc_ab, enc_ab);
    ctx->prev_enc_ab = (uint8_t)(enc_ab & 0x03u);
    if(delta == 0)
    {
        return;
    }

    ctx->enc_accum = (int8_t)(ctx->enc_accum + delta);
    if(ctx->enc_accum >= 4)
    {
        ctx->enc_accum = 0;
        if(ctx->enc_position == INT32_MAX)
        {
            panel_sat_inc(&ctx->enc_saturate_count);
            return;
        }
        ctx->enc_position++;
        panel_sat_inc(&ctx->enc_cw_count);
        panel_publish(ctx, PANEL_EVT_REPORT_ENC_CW, (uint32_t)ctx->enc_position);
    }
    else if(ctx->enc_accum <= -4)
    {
        ctx->enc_accum = 0;
        if(ctx->enc_position == INT32_MIN)
        {
            panel_sat_inc(&ctx->enc_saturate_count);
            return;
        }
        ctx->enc_position--;
        panel_sat_inc(&ctx->enc_ccw_count);
        panel_publish(ctx, PANEL_EVT_REPORT_ENC_CCW, (uint32_t)ctx->enc_position);
    }
}

/* 采样一次并依次执行按键消抖与编码器解码。 */
static void panel_process_scan(mos_keypad_encoder_demo_t *ctx)
{
    uint8_t keys = 0u;
    uint8_t enc_ab = 0u;

    panel_hw_sample(ctx, &keys, &enc_ab);
    panel_process_keys(ctx, keys);
    panel_process_encoder(ctx, enc_ab);
}

/* 顶层兜底状态：忽略全部事件，仅作状态树根父态（返回 MOS_EVT_IGNORED）。 */
static mos_evt_rc_t panel_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 活跃态处理扫描样本并更新按键/编码器业务状态。 */
static mos_evt_rc_t panel_active(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_keypad_encoder_demo_t *ctx = (mos_keypad_encoder_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            panel_cancel_scan((mos_keypad_encoder_demo_t *)ao->user);
            return MOS_EVT_OK;
        }

        case PANEL_EVT_SCAN:
            if(evt->arg != ctx->scan_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->scan_timer = 0u;
            panel_process_scan(ctx);
            if(!panel_arm_scan(ao, ctx))
            {
                MOS_TRAN(ao, PANEL_S_SUSPENDED);
            }
            return MOS_EVT_OK;

        case MOS_SIG_INIT:
            if(!panel_arm_scan(ao, ctx))
            {
                MOS_TRAN(ao, PANEL_S_SUSPENDED);
            }
            return MOS_EVT_OK;

        case PANEL_EVT_SUSPEND:
            MOS_TRAN(ao, PANEL_S_SUSPENDED);

        default:
            return MOS_EVT_SUPER;
    }
}

/* 挂起态：等待恢复事件回到活跃态；返回 mos_evt_rc_t 处理结果。 */
static mos_evt_rc_t panel_suspended(mos_ao_t *ao, const mos_evt_t *evt)
{
    switch(evt->sig)
    {
        case PANEL_EVT_RESUME:
            if(!panel_arm_scan(ao, (mos_keypad_encoder_demo_t *)ao->user))
            {
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, PANEL_S_ACTIVE);

        case PANEL_EVT_SUSPEND:
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_panel_states[PANEL_S_COUNT] = {
    [PANEL_S_TOP]       = MOS_STATE(MOS_STATE_NONE, panel_top),
    [PANEL_S_ACTIVE]    = MOS_STATE(PANEL_S_TOP, panel_active),
    [PANEL_S_SUSPENDED] = MOS_STATE(PANEL_S_TOP, panel_suspended)
};

/* 初始化并注册输入面板 AO；仅注册不启动，由 mos_start 启动运行。 */
bool mos_keypad_encoder_demo_init(mos_keypad_encoder_demo_t *ctx, mos_evt_t *queue_storage,
                                  uint8_t qsize, uint32_t scan_period_ms)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u || scan_period_ms == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->scan_period_ms = scan_period_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "input_panel",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_panel_states,
        .state_count = PANEL_S_COUNT,
        .initial = PANEL_S_ACTIVE,
        .prio = 6u
    });
}

/* 临界区内更新原始按键位图与编码器 AB 相样本。 */
bool mos_keypad_encoder_demo_input(mos_keypad_encoder_demo_t *ctx, uint8_t key_mask, uint8_t enc_ab)
{
    mos_crit_token_t key;

    if(ctx == NULL)
    {
        return false;
    }

    key = mos_critical_enter_save();
    ctx->sample_keys = (uint8_t)(key_mask & ((1u << PANEL_KEY_COUNT) - 1u));
    ctx->sample_enc_ab = (uint8_t)(enc_ab & 0x03u);
    mos_critical_exit_restore(key);
    return true;
}

/* 投递挂起请求，停止周期扫描。 */
bool mos_keypad_encoder_demo_suspend(mos_keypad_encoder_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, PANEL_EVT_SUSPEND, 0u, NULL);
}

/* 投递恢复请求，恢复周期扫描。 */
bool mos_keypad_encoder_demo_resume(mos_keypad_encoder_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, PANEL_EVT_RESUME, 0u, NULL);
}

/* 读取消抖后的稳定按键位图。 */
uint8_t mos_keypad_encoder_demo_stable_keys(const mos_keypad_encoder_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->stable_keys;
}

/* 读取编码器累计位置，单位步。 */
int32_t mos_keypad_encoder_demo_position(const mos_keypad_encoder_demo_t *ctx)
{
    return (ctx == NULL) ? 0 : ctx->enc_position;
}

/* 读取按键按下事件累计数。 */
uint32_t mos_keypad_encoder_demo_key_down_count(const mos_keypad_encoder_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->key_down_count;
}

/* 读取按键释放事件累计数。 */
uint32_t mos_keypad_encoder_demo_key_up_count(const mos_keypad_encoder_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->key_up_count;
}

/* 读取编码器步进事件总数（顺逆合计）。 */
uint32_t mos_keypad_encoder_demo_encoder_count(const mos_keypad_encoder_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return 0u;
    }
    return (UINT32_MAX - ctx->enc_cw_count < ctx->enc_ccw_count) ?
           UINT32_MAX : ctx->enc_cw_count + ctx->enc_ccw_count;
}
