/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_rs485_service_template.h"
#include "../../mos_common/mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * RS485 / 请求应答服务模板（原始帧）
 *
 * 适用场景：自定义串口主从、非 Modbus 请求-应答。
 * Modbus RTU 请直接使用 mos_modbus_master_template.h/.c。
 *
 * 设计规则：
 * - TX_BUSY 负责发送完成前的发送阶段
 * - WAIT_RSP 负责等待响应、超时、重试
 * - 硬件方向控制、超时定时器和重试都统一收口到状态机
 * - 本模板只搬运字节；CRC/功能码由调用方编解码
 */

enum {
    RS485_TPL_EVT_REQ = 1u,
    RS485_TPL_EVT_TX_DONE,
    RS485_TPL_EVT_TX_TIMEOUT,
    RS485_TPL_EVT_RX_FRAME,
    RS485_TPL_EVT_RX_TIMEOUT,
    RS485_TPL_EVT_RX_OVERFLOW
};

enum {
    RS485_TPL_S_TOP = 0u,
    RS485_TPL_S_IDLE,
    RS485_TPL_S_TX_BUSY,
    RS485_TPL_S_WAIT_RSP,
    RS485_TPL_S_COUNT
};

/* 同步发送方向标记并调用端口，供 RX ISR 丢弃发送期间的回显。 */
static void rs485_tpl_hw_dir_tx(mos_rs485_service_template_t *ctx)
{
    if(ctx != NULL)
    {
        ctx->dir_tx = true;
        MOS_COMMON_MEMORY_BARRIER();
        mos_rs485_service_template_port_dir_tx(ctx);
    }
}

/* 同步接收方向标记并调用端口，避免 TX/RX 状态不一致。 */
static void rs485_tpl_hw_dir_rx(mos_rs485_service_template_t *ctx)
{
    if(ctx != NULL)
    {
        mos_rs485_service_template_port_dir_rx(ctx);
        MOS_COMMON_MEMORY_BARRIER();
        ctx->dir_tx = false;
    }
}

/* 通过应用端口启动发送，避免模板绑定具体 UART/DMA 外设。 */
static void rs485_tpl_hw_send(mos_rs485_service_template_t *ctx,
                              const uint8_t *data, uint16_t len)
{
    mos_rs485_service_template_port_send(ctx, data, len);
}

/* 离开发送态时停止 UART DMA/FIFO，避免发送驱动继续占用总线。 */
static void rs485_tpl_hw_stop_tx(mos_rs485_service_template_t *ctx)
{
    mos_rs485_service_template_port_stop_tx(ctx);
}

/* 取消响应超时定时器并清零句柄；无挂起定时器时不动作。 */
static void rs485_tpl_cancel_timeout(mos_rs485_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }
    ctx->rsp_generation++;
    if(ctx->rsp_timer != 0u)
    {
        (void)mos_time_cancel(ctx->rsp_timer);
        ctx->rsp_timer = 0u;
    }
}

/* 为本次请求设置响应期限；调用方持有 AO 上下文并处理装载失败。 */
static bool rs485_tpl_arm_timeout(mos_rs485_service_template_t *ctx,
                                  uint32_t timeout_ms, uint8_t sig)
{
    if(ctx == NULL || timeout_ms == 0u)
    {
        return false;
    }

    rs485_tpl_cancel_timeout(ctx);
    ctx->rsp_timer = mos_post_later(&ctx->ao, timeout_ms, sig,
                                    ctx->rsp_generation, NULL);
    if(ctx->rsp_timer == 0u)
    {
        if(ctx->timer_fail_count != UINT32_MAX)
        {
            ctx->timer_fail_count++;
        }
        return false;
    }
    return true;
}

/* 切到发送方向、清空接收状态并启动硬件发送本次请求帧。 */
static void rs485_tpl_start_tx(mos_rs485_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    rs485_tpl_hw_dir_tx(ctx);
    ctx->rx_len = 0u;
    ctx->rx_frame_pending = false;
    ctx->rsp_ready = false;
    ctx->tx_seq++;
    MOS_COMMON_MEMORY_BARRIER();
    rs485_tpl_hw_send(ctx, ctx->tx_buf, ctx->tx_len);
}

/* 顶层状态：兜底消费完整帧事件并清挂起标记，返回 mos_evt_rc_t。 */
static mos_evt_rc_t rs485_tpl_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_rs485_service_template_t *ctx = (mos_rs485_service_template_t *)ao->user;

    if(evt->sig == RS485_TPL_EVT_RX_FRAME)
    {
        ctx->rx_frame_pending = false;
        return MOS_EVT_OK;
    }
    return MOS_EVT_IGNORED;
}

/* 空闲态接收请求并初始化重试预算后进入发送态，返回 mos_evt_rc_t。 */
static mos_evt_rc_t rs485_tpl_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_rs485_service_template_t *ctx = (mos_rs485_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            mos_crit_token_t key;

            rs485_tpl_cancel_timeout(ctx);
            key = mos_critical_enter_save();
            /* 回到空闲态后才释放占用，避免事务中覆盖 tx_buf。 */
            ctx->req_pending = false;
            mos_critical_exit_restore(key);
            return MOS_EVT_OK;
        }

        case RS485_TPL_EVT_REQ:
            ctx->retry_left = ctx->max_retry;
            if(!rs485_tpl_arm_timeout(ctx, ctx->tx_timeout_ms,
                                      RS485_TPL_EVT_TX_TIMEOUT))
            {
                mos_crit_token_t key = mos_critical_enter_save();
                ctx->req_pending = false;
                mos_critical_exit_restore(key);
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, RS485_TPL_S_TX_BUSY);

        default:
            return MOS_EVT_SUPER;
    }
}

/* 发送态等待硬件完成；完成后切换方向并开始响应计时。 */
static mos_evt_rc_t rs485_tpl_tx_busy(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_rs485_service_template_t *ctx = (mos_rs485_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            ctx->timer_handoff = false;
            rs485_tpl_start_tx(ctx);
            return MOS_EVT_OK;

        case MOS_SIG_EXIT:
            if(!ctx->timer_handoff)
            {
                rs485_tpl_cancel_timeout(ctx);
            }
            ctx->timer_handoff = false;
            rs485_tpl_hw_stop_tx(ctx);
            ctx->rx_generation++;
            MOS_COMMON_MEMORY_BARRIER();
            rs485_tpl_hw_dir_rx(ctx);
            return MOS_EVT_OK;

        case RS485_TPL_EVT_TX_DONE:
            if(evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            if(!rs485_tpl_arm_timeout(ctx, ctx->rsp_timeout_ms,
                                      RS485_TPL_EVT_RX_TIMEOUT))
            {
                MOS_TRAN(ao, RS485_TPL_S_IDLE);
            }
            ctx->timer_handoff = true;
            MOS_TRAN(ao, RS485_TPL_S_WAIT_RSP);

        case RS485_TPL_EVT_TX_TIMEOUT:
            if(evt->arg != ctx->rsp_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->rsp_timer = 0u;
            ctx->tx_timeout_count++;
            MOS_TRAN(ao, RS485_TPL_S_IDLE);

        default:
            return MOS_EVT_SUPER;
    }
}

/* 响应等待态校验完整帧，并按重试预算处理超时或无效响应。 */
static mos_evt_rc_t rs485_tpl_wait_rsp(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_rs485_service_template_t *ctx = (mos_rs485_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            ctx->timer_handoff = false;
            return MOS_EVT_OK;

        case MOS_SIG_EXIT:
            if(!ctx->timer_handoff)
            {
                rs485_tpl_cancel_timeout(ctx);
            }
            ctx->timer_handoff = false;
            return MOS_EVT_OK;

        case RS485_TPL_EVT_RX_FRAME:
            if(evt->arg != ctx->rx_generation)
            {
                ctx->rx_frame_pending = false;
                return MOS_EVT_OK;
            }
            ctx->rsp_ready = true;
            ctx->rx_frame_pending = false;
            ctx->ok_count++;
            MOS_TRAN(ao, RS485_TPL_S_IDLE);

        case RS485_TPL_EVT_RX_TIMEOUT:
            if(evt->arg != ctx->rsp_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->rsp_timer = 0u;
            if(ctx->rx_frame_pending)
            {
                return MOS_EVT_OK;
            }
            ctx->timeout_count++;
            if(ctx->retry_left > 0u)
            {
                ctx->retry_left--;
                if(!rs485_tpl_arm_timeout(ctx, ctx->tx_timeout_ms,
                                          RS485_TPL_EVT_TX_TIMEOUT))
                {
                    MOS_TRAN(ao, RS485_TPL_S_IDLE);
                }
                ctx->timer_handoff = true;
                MOS_TRAN(ao, RS485_TPL_S_TX_BUSY);
            }
            else
            {
                MOS_TRAN(ao, RS485_TPL_S_IDLE);
            }

        case RS485_TPL_EVT_RX_OVERFLOW:
            ctx->overflow_count++;
            MOS_TRAN(ao, RS485_TPL_S_IDLE);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_rs485_tpl_states[RS485_TPL_S_COUNT] = {
    [RS485_TPL_S_TOP]      = MOS_STATE(MOS_STATE_NONE, rs485_tpl_top),
    [RS485_TPL_S_IDLE]     = MOS_STATE(RS485_TPL_S_TOP, rs485_tpl_idle),
    [RS485_TPL_S_TX_BUSY]  = MOS_STATE(RS485_TPL_S_TOP, rs485_tpl_tx_busy),
    [RS485_TPL_S_WAIT_RSP] = MOS_STATE(RS485_TPL_S_TOP, rs485_tpl_wait_rsp)
};

/* 初始化请求应答上下文并注册 AO；调用方按最长帧传输时间加余量设置 tx_timeout_ms。 */
bool mos_rs485_service_template_init(mos_rs485_service_template_t *ctx, mos_evt_t *queue_storage,
                                     uint8_t qsize, uint8_t prio,
                                     uint8_t max_retry,
                                     uint32_t rsp_timeout_ms,
                                     uint32_t tx_timeout_ms)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u ||
       rsp_timeout_ms == 0u || tx_timeout_ms == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->max_retry = max_retry;
    ctx->rsp_timeout_ms = rsp_timeout_ms;
    ctx->tx_timeout_ms = tx_timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "rs485_tpl",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_rs485_tpl_states,
        .state_count = RS485_TPL_S_COUNT,
        .initial = RS485_TPL_S_IDLE,
        .prio = prio
    });
}

/* 拷贝请求帧并投递请求事件；长度越界或参数无效时返回 false。 */
bool mos_rs485_service_template_request(mos_rs485_service_template_t *ctx, const uint8_t *frame, uint16_t len)
{
    mos_crit_token_t key;

    if(ctx == NULL || frame == NULL || len == 0u || len > RS485_TPL_FRAME_MAX)
    {
        return false;
    }

    key = mos_critical_enter_save();
    if(ctx->req_pending || (mos_ao_state(&ctx->ao) != RS485_TPL_S_IDLE))
    {
        mos_critical_exit_restore(key);
        return false;
    }
    ctx->req_pending = true;
    mos_critical_exit_restore(key);

    memcpy(ctx->tx_buf, frame, len);
    ctx->tx_len = len;
    if(!mos_post(&ctx->ao, RS485_TPL_EVT_REQ, len, NULL))
    {
        key = mos_critical_enter_save();
        ctx->req_pending = false;
        mos_critical_exit_restore(key);
        return false;
    }
    return true;
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_rs485_service_template_tx_done_isr(mos_rs485_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, RS485_TPL_EVT_TX_DONE, ctx->tx_seq, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_rs485_service_template_rx_frame_isr(mos_rs485_service_template_t *ctx, const uint8_t *data, uint16_t len)
{
    mos_crit_token_t key;
    bool posted;

    if(ctx == NULL || data == NULL || len == 0u || len > RS485_TPL_FRAME_MAX)
    {
        return false;
    }

    key = mos_critical_enter_save();
    if(ctx->dir_tx || ctx->rx_frame_pending || ctx->rsp_ready)
    {
        mos_critical_exit_restore(key);
        return false;
    }

    memcpy(ctx->rx_buf, data, len);
    ctx->rx_len = len;
    ctx->rx_frame_pending = true;
    posted = mos_post_isr(&ctx->ao, RS485_TPL_EVT_RX_FRAME, ctx->rx_generation, NULL);
    if(!posted)
    {
        ctx->rx_frame_pending = false;
    }
    mos_critical_exit_restore(key);
    return posted;
}

/* 取出最近完整响应帧并释放接收缓冲；无就绪帧或缓冲不足时返回 false。 */
bool mos_rs485_service_template_take_response(mos_rs485_service_template_t *ctx,
                                              uint8_t *data, uint16_t data_size,
                                              uint16_t *out_len)
{
    if(ctx == NULL || data == NULL || out_len == NULL ||
       !ctx->rsp_ready || data_size < ctx->rx_len)
    {
        return false;
    }

    memcpy(data, ctx->rx_buf, ctx->rx_len);
    *out_len = ctx->rx_len;
    ctx->rsp_ready = false;
    return true;
}
