/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_adc_service_template.h"
#include "../../mos_common/mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * ADC / 周期采样服务模板
 *
 * 适用场景：
 * - ADC 周期采样
 * - 传感器固定周期轮询
 * - 异步测量 + 完成中断
 *
 * 设计规则：
 * - IDLE 状态负责等下一次采样时机
 * - BUSY 状态负责等待硬件完成或超时
 * - 如果需要上报结果，可在 DONE 分支里接 publish()
 */

enum {
    ADC_TPL_EVT_SAMPLE = 1u,
    ADC_TPL_EVT_DONE,
    ADC_TPL_EVT_ERROR,
    ADC_TPL_EVT_TIMEOUT
};

enum {
    ADC_TPL_S_TOP = 0u,
    ADC_TPL_S_IDLE,
    ADC_TPL_S_BUSY,
    ADC_TPL_S_COUNT
};

static void adc_tpl_hw_abort(mos_adc_service_template_t *ctx)
{
    mos_adc_service_template_port_abort(ctx);
}

/* 通过应用端口启动异步转换，避免模板绑定具体 ADC 外设。 */
static void adc_tpl_hw_start(mos_adc_service_template_t *ctx)
{
    mos_adc_service_template_port_start(ctx);
}

/* 取消指定定时器并清零句柄；空句柄视为已取消。 */
static void adc_tpl_cancel_timer(mos_timer_id_t *timer_id, uint32_t *generation)
{
    if(generation != NULL)
    {
        (*generation)++;
    }
    if(timer_id != NULL && *timer_id != 0u)
    {
        (void)mos_time_cancel(*timer_id);
        *timer_id = 0u;
    }
}

/* 装载下一次周期采样定时器；装载失败时仅累计计数。 */
static void adc_tpl_arm_poll(mos_ao_t *ao, mos_adc_service_template_t *ctx)
{
    if(ao == NULL || ctx == NULL || ctx->poll_period_ms == 0u)
    {
        return;
    }

    ctx->poll_generation++;
    ctx->poll_timer = mos_post_later(ao, ctx->poll_period_ms, ADC_TPL_EVT_SAMPLE,
                                     ctx->poll_generation, NULL);
    if(ctx->poll_timer == 0u && ctx->timer_fail_count != UINT32_MAX)
    {
        ctx->timer_fail_count++;
    }
}

/* 为当前转换装载超时；失败计数由状态处理器维护。 */
static bool adc_tpl_arm_timeout(mos_ao_t *ao, mos_adc_service_template_t *ctx)
{
    if(ao == NULL || ctx == NULL || ctx->timeout_ms == 0u)
    {
        return false;
    }

    ctx->timeout_generation++;
    ctx->timeout_timer = mos_post_later(ao, ctx->timeout_ms, ADC_TPL_EVT_TIMEOUT,
                                        ctx->timeout_generation, NULL);
    if(ctx->timeout_timer == 0u)
    {
        return false;
    }
    return true;
}

/* 顶层状态：公共父状态兜底，返回 mos_evt_rc_t，默认忽略未处理事件。 */
static mos_evt_rc_t adc_tpl_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 空闲态接收采样请求并启动异步转换；完成后转入 busy。 */
static mos_evt_rc_t adc_tpl_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            adc_tpl_arm_poll(ao, (mos_adc_service_template_t *)ao->user);
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            mos_adc_service_template_t *ctx = (mos_adc_service_template_t *)ao->user;
            adc_tpl_cancel_timer(&ctx->poll_timer, &ctx->poll_generation);
            return MOS_EVT_OK;
        }

        case ADC_TPL_EVT_SAMPLE:
        {
            mos_adc_service_template_t *ctx = (mos_adc_service_template_t *)ao->user;

            if(evt->arg != ctx->poll_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->poll_timer = 0u;
            ctx->conv_seq++;
            if(!adc_tpl_arm_timeout(ao, ctx))
            {
                if(ctx->timer_fail_count != UINT32_MAX)
                {
                    ctx->timer_fail_count++;
                }
                ctx->err_count++;
                adc_tpl_arm_poll(ao, ctx);
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, ADC_TPL_S_BUSY);
        }

        default:
            return MOS_EVT_SUPER;
    }
}

/* 转换期间处理完成/超时事件，并在结束后恢复采样周期。 */
static mos_evt_rc_t adc_tpl_busy(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_adc_service_template_t *ctx = (mos_adc_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            mos_crit_token_t key = mos_critical_enter_save();
            ctx->sample_latched = false;
            ctx->hw_active = true;
            mos_critical_exit_restore(key);
            MOS_COMMON_MEMORY_BARRIER();
            adc_tpl_hw_start(ctx);
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            mos_crit_token_t key;
            bool active;

            adc_tpl_cancel_timer(&ctx->timeout_timer, &ctx->timeout_generation);
            key = mos_critical_enter_save();
            active = ctx->hw_active;
            ctx->hw_active = false;
            ctx->sample_latched = false;
            mos_critical_exit_restore(key);
            if(active)
            {
                adc_tpl_hw_abort(ctx);
            }
            return MOS_EVT_OK;
        }

        case ADC_TPL_EVT_DONE:
        {
            mos_crit_token_t key;
            if(evt->arg != ctx->conv_seq)
            {
                return MOS_EVT_OK;
            }
            key = mos_critical_enter_save();
            ctx->hw_active = false;
            ctx->last_sample = ctx->isr_sample;
            ctx->sample_latched = false;
            mos_critical_exit_restore(key);
            ctx->ok_count++;
            MOS_TRAN(ao, ADC_TPL_S_IDLE);
        }

        case ADC_TPL_EVT_ERROR:
        {
            mos_crit_token_t key;
            if(evt->arg != ctx->conv_seq)
            {
                return MOS_EVT_OK;
            }
            key = mos_critical_enter_save();
            ctx->hw_active = false;
            ctx->sample_latched = false;
            mos_critical_exit_restore(key);
            adc_tpl_hw_abort(ctx);
            ctx->err_count++;
            MOS_TRAN(ao, ADC_TPL_S_IDLE);
        }

        case ADC_TPL_EVT_TIMEOUT:
        {
            mos_crit_token_t key;
            if(evt->arg != ctx->timeout_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->timeout_timer = 0u;
            key = mos_critical_enter_save();
            ctx->hw_active = false;
            ctx->sample_latched = false;
            mos_critical_exit_restore(key);
            adc_tpl_hw_abort(ctx);
            ctx->err_count++;
            MOS_TRAN(ao, ADC_TPL_S_IDLE);
        }

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_adc_tpl_states[ADC_TPL_S_COUNT] = {
    [ADC_TPL_S_TOP]  = MOS_STATE(MOS_STATE_NONE, adc_tpl_top),
    [ADC_TPL_S_IDLE] = MOS_STATE(ADC_TPL_S_TOP, adc_tpl_idle),
    [ADC_TPL_S_BUSY] = MOS_STATE(ADC_TPL_S_TOP, adc_tpl_busy)
};

/* 初始化采样上下文并注册 AO；AO 由 mos_start() 统一启动。 */
bool mos_adc_service_template_init(mos_adc_service_template_t *ctx, mos_evt_t *queue_storage,
                                   uint8_t qsize, uint8_t prio,
                                   uint32_t poll_period_ms, uint32_t timeout_ms)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u || poll_period_ms == 0u || timeout_ms == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->poll_period_ms = poll_period_ms;
    ctx->timeout_ms = timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "adc_tpl",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_adc_tpl_states,
        .state_count = ADC_TPL_S_COUNT,
        .initial = ADC_TPL_S_IDLE,
        .prio = prio
    });
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_adc_service_template_complete_isr(mos_adc_service_template_t *ctx, bool ok, uint32_t sample)
{
    mos_crit_token_t key;
    uint32_t seq;
    bool posted;

    if(ctx == NULL)
    {
        return false;
    }

    key = mos_critical_enter_save();
    if(!ctx->hw_active || ctx->sample_latched)
    {
        mos_critical_exit_restore(key);
        return false;
    }
    if(ok)
    {
        ctx->isr_sample = sample;
    }
    ctx->sample_latched = true;
    seq = ctx->conv_seq;
    posted = mos_post_isr(&ctx->ao, ok ? ADC_TPL_EVT_DONE : ADC_TPL_EVT_ERROR,
                          seq, NULL);
    if(!posted)
    {
        ctx->sample_latched = false;
    }
    mos_critical_exit_restore(key);
    return posted;
}

/* 读取最近一次成功采样值；未初始化或尚未采样时返回 0。 */
uint32_t mos_adc_service_template_last_sample(const mos_adc_service_template_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->last_sample;
}
