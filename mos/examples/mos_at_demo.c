/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "../mos.h"

#include <string.h>

/*
 * AT 管理器示例
 *
 * 说明：
 *   该文件不是完整可编译工程，而是演示如何用 mos_state_t + mos_hsm_t
 *   组织一个典型的“请求-等待-超时-重试”状态机。
 */

enum {
    AT_EVT_UART_RX = 1,
    AT_EVT_AT_OK,
    AT_EVT_AT_FAIL,
    AT_EVT_TIMEOUT,
    AT_EVT_RETRY,
    AT_EVT_COMMAND
};

typedef enum {
    AT_S_RESET = 0,
    AT_S_WAIT_SIM,
    AT_S_WAIT_NET,
    AT_S_READY,
    AT_S_BUSY,
    AT_S_ERROR,
    AT_S_COUNT
} at_state_id_t;

typedef struct {
    mos_ao_t       ao;
    mos_timer_id_t step_timer;      /* 当前 AT 步骤超时句柄 */
    uint32_t       step_generation; /* 区分取消前已入队的超时事件 */
    uint32_t       step_timeout_ms; /* 单步骤超时，单位毫秒 */
    uint32_t       timer_fail_count;/* 定时器装载失败数；AO 饱和累计 */
    uint8_t        retry_count;     /* 当前命令重试次数；AO 写入 */
    char           rx_line[128];    /* 最近一行接收文本，含 NUL */
} at_ctx_t;

static void at_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

static bool at_arm_step(mos_ao_t *ao, at_ctx_t *ctx)
{
    if(ao == NULL || ctx == NULL || ctx->step_timeout_ms == 0u)
    {
        if(ctx != NULL)
        {
            at_sat_inc(&ctx->timer_fail_count);
        }
        return false;
    }
    ctx->step_generation++;
    ctx->step_timer = mos_post_later(ao, ctx->step_timeout_ms,
                                     AT_EVT_TIMEOUT, ctx->step_generation, NULL);
    if(ctx->step_timer == 0u)
    {
        at_sat_inc(&ctx->timer_fail_count);
        return false;
    }
    return true;
}

static void at_cancel_step(at_ctx_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }
    ctx->step_generation++;
    if(ctx->step_timer != 0u)
    {
        (void)mos_time_cancel(ctx->step_timer);
        ctx->step_timer = 0u;
    }
}

/* 发送一条 AT 命令；示例中为空实现，实际工程对接 UART 发送。 */
static void at_send_cmd(const char *cmd)
{
    (void)cmd;
    /* 这里应对接 UART 发送函数 */
}

/* 复位命令事务状态并清理接收行，避免旧响应串入下一条命令。 */
static mos_evt_rc_t at_reset(mos_ao_t *ao, const mos_evt_t *evt)
{
    at_ctx_t *ctx = (at_ctx_t *)ao->user;

    switch(evt->sig)
    {
        case AT_EVT_TIMEOUT:
            if(evt->arg != ctx->step_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->step_timer = 0u;
            MOS_TRAN(ao, AT_S_ERROR);

        case MOS_SIG_ENTRY:
            return MOS_EVT_OK;

        case MOS_SIG_INIT:
            if(!at_arm_step(ao, ctx))
            {
                MOS_TRAN(ao, AT_S_ERROR);
            }
            at_send_cmd("AT\r\n");
            MOS_TRAN(ao, AT_S_WAIT_SIM);

        default:
            return MOS_EVT_SUPER;
    }
}

/* 等待 SIM 就绪态：成功转下一态、超时转错误；返回 mos_evt_rc_t 处理结果。 */
static mos_evt_rc_t at_wait_sim(mos_ao_t *ao, const mos_evt_t *evt)
{
    at_ctx_t *ctx = (at_ctx_t *)ao->user;

    switch(evt->sig)
    {
        case AT_EVT_AT_OK:
            at_cancel_step(ctx);
            if(!at_arm_step(ao, ctx))
            {
                MOS_TRAN(ao, AT_S_ERROR);
            }
            MOS_TRAN(ao, AT_S_WAIT_NET);

        case AT_EVT_AT_FAIL:
            at_cancel_step(ctx);
            MOS_TRAN(ao, AT_S_ERROR);

        case AT_EVT_TIMEOUT:
            if(evt->arg != ctx->step_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->step_timer = 0u;
            MOS_TRAN(ao, AT_S_ERROR);

        default:
            return MOS_EVT_SUPER;
    }
}

/* 等待网络注册态：成功转就绪、超时转错误；返回 mos_evt_rc_t 处理结果。 */
static mos_evt_rc_t at_wait_net(mos_ao_t *ao, const mos_evt_t *evt)
{
    at_ctx_t *ctx = (at_ctx_t *)ao->user;

    switch(evt->sig)
    {
        case AT_EVT_AT_OK:
            at_cancel_step(ctx);
            ctx->retry_count = 0u;
            MOS_TRAN(ao, AT_S_READY);

        case AT_EVT_AT_FAIL:
            at_cancel_step(ctx);
            MOS_TRAN(ao, AT_S_ERROR);

        case AT_EVT_TIMEOUT:
            if(evt->arg != ctx->step_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->step_timer = 0u;
            MOS_TRAN(ao, AT_S_ERROR);

        default:
            return MOS_EVT_SUPER;
    }
}

/* 就绪态：消费串口数据；返回 mos_evt_rc_t 处理结果。 */
static mos_evt_rc_t at_ready(mos_ao_t *ao, const mos_evt_t *evt)
{
    at_ctx_t *ctx = (at_ctx_t *)ao->user;

    switch(evt->sig)
    {
        case AT_EVT_UART_RX:
            return MOS_EVT_OK;

        case AT_EVT_COMMAND:
            if(!at_arm_step(ao, ctx))
            {
                return MOS_EVT_OK;
            }
            at_send_cmd((const char *)evt->ptr);
            MOS_TRAN(ao, AT_S_BUSY);

        default:
            return MOS_EVT_SUPER;
    }
}

/* 命令收发忙态：响应后回就绪、超时转错误；返回 mos_evt_rc_t 处理结果。 */
static mos_evt_rc_t at_busy(mos_ao_t *ao, const mos_evt_t *evt)
{
    at_ctx_t *ctx = (at_ctx_t *)ao->user;

    switch(evt->sig)
    {
        case AT_EVT_COMMAND:
            /* 命令进行中拒绝新命令，避免与 READY 父态叠加发送。 */
            return MOS_EVT_OK;

        case AT_EVT_AT_OK:
        case AT_EVT_AT_FAIL:
            at_cancel_step(ctx);
            MOS_TRAN(ao, AT_S_READY);

        case AT_EVT_TIMEOUT:
            if(evt->arg != ctx->step_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->step_timer = 0u;
            MOS_TRAN(ao, AT_S_ERROR);

        default:
            return MOS_EVT_SUPER;
    }
}

/* 错误态记录失败并按重试预算选择重试或返回空闲。 */
static mos_evt_rc_t at_error(mos_ao_t *ao, const mos_evt_t *evt)
{
    at_ctx_t *ctx = (at_ctx_t *)ao->user;

    switch(evt->sig)
    {
        case AT_EVT_RETRY:
            if(ctx->retry_count < 3u)
            {
                ctx->retry_count++;
                if(!at_arm_step(ao, ctx))
                {
                    return MOS_EVT_OK;
                }
                at_send_cmd("AT\r\n");
                MOS_TRAN(ao, AT_S_WAIT_SIM);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_at_states[AT_S_COUNT] = {
    [AT_S_RESET] = MOS_STATE(MOS_STATE_NONE, at_reset),
    [AT_S_WAIT_SIM] = MOS_STATE(AT_S_RESET, at_wait_sim),
    [AT_S_WAIT_NET] = MOS_STATE(AT_S_RESET, at_wait_net),
    [AT_S_READY] = MOS_STATE(AT_S_RESET, at_ready),
    [AT_S_BUSY] = MOS_STATE(AT_S_READY, at_busy),
    [AT_S_ERROR] = MOS_STATE(AT_S_RESET, at_error)
};

/* step_timeout_ms 单位为毫秒且必须非零，避免 AT 等待态没有收敛期限。 */
bool at_demo_init(at_ctx_t *ctx, mos_evt_t *queue_storage, uint8_t qsize,
                  uint32_t step_timeout_ms)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u || step_timeout_ms == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->step_timeout_ms = step_timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "at_ao",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_at_states,
        .state_count = AT_S_COUNT,
        .initial = AT_S_RESET,
        .prio = 8u
    });
}

/* cmd 需保持有效到 AO 消费事件，避免队列浅拷贝后读取失效指针。 */
bool at_demo_send_command(at_ctx_t *ctx, const char *cmd)
{
    if(ctx == NULL || cmd == NULL)
    {
        return false;
    }
    return mos_post(&ctx->ao, AT_EVT_COMMAND, 0u, (void *)cmd);
}
