/* SPDX-License-Identifier: MIT */
#include "mos_modbus_master_template.h"
#include "../../mos_common/mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * Modbus RTU 主站模板（RS485 AO + mos_modbus 编解码）
 *
 * 工程加入 mos_modbus.c + mos_crc.c。
 * ISR：tx_done →（收响应）rx_byte →（字符间隔到）gap_timeout。
 * request/take API 只从单一任务上下文调用，或由调用方串行化；它们与 AO
 *    共享请求/结果状态且不加锁，不能从 ISR 调用。
 *    写成功也要 take 空结果，否则 response_ready 占槽，下一请求会 BUSY。
 *    → 查 last_error
 *
 * FC：01/02/03/04/05/06/0F/10。报文一律 mos_modbus_*；本文件只管方向/超时/重试。
 */

enum
{
    MBM_EVT_REQ = 1u,
    MBM_EVT_TX_DONE,
    MBM_EVT_TX_TIMEOUT,
    MBM_EVT_RX_FRAME,
    MBM_EVT_RX_TIMEOUT,
    MBM_EVT_RX_OVERFLOW
};

enum
{
    MBM_S_TOP = 0u,
    MBM_S_IDLE,
    MBM_S_TX_BUSY,
    MBM_S_WAIT_RSP,
    MBM_S_COUNT
};

enum
{
    MBM_OP_READ_COILS = 1u,
    MBM_OP_READ_DISCRETE,
    MBM_OP_READ_HOLDING,
    MBM_OP_READ_INPUT,
    MBM_OP_WRITE_COIL,
    MBM_OP_WRITE_REG,
    MBM_OP_WRITE_COILS,
    MBM_OP_WRITE_REGS
};

static void mbm_hw_dir_tx(mos_modbus_master_template_t *ctx)
{
    if(ctx != NULL)
    {
        ctx->dir_tx = true;
        MOS_COMMON_MEMORY_BARRIER();
        mos_modbus_master_template_port_dir_tx(ctx);
    }
}

static void mbm_hw_dir_rx(mos_modbus_master_template_t *ctx)
{
    if(ctx != NULL)
    {
        mos_modbus_master_template_port_dir_rx(ctx);
        MOS_COMMON_MEMORY_BARRIER();
        ctx->dir_tx = false;
    }
}

static void mbm_hw_send(mos_modbus_master_template_t *ctx,
                        const uint8_t *data, uint16_t len)
{
    mos_modbus_master_template_port_send(ctx, data, len);
}

/* stop 返回后驱动不得上报该 TX DONE，因为序号只过滤已排队事件。 */
static void mbm_hw_stop_tx(mos_modbus_master_template_t *ctx)
{
    mos_modbus_master_template_port_stop_tx(ctx);
}

static void mbm_map_parse_err(mos_modbus_master_template_t *ctx, int rc)
{
    switch(rc)
    {
        case MOS_MODBUS_OK:
            ctx->last_error = MBM_ERR_NONE;
            break;
        case MOS_MODBUS_ERR_CRC:
            ctx->last_error = MBM_ERR_CRC;
            ctx->crc_error_count++;
            break;
        case MOS_MODBUS_ERR_EXCEPTION:
            ctx->last_error = MBM_ERR_EXCEPTION;
            ctx->exception_count++;
            break;
        default:
            ctx->last_error = MBM_ERR_FORMAT;
            ctx->format_error_count++;
            break;
    }
}

static bool mbm_build_tx(mos_modbus_master_template_t *ctx)
{
    uint16_t n = 0u;

    if(ctx == NULL)
    {
        return false;
    }
    switch(ctx->op)
    {
        case MBM_OP_READ_COILS:
            n = mos_modbus_build_read_bits(ctx->tx_buf, sizeof(ctx->tx_buf),
                                           ctx->slave_addr,
                                           MOS_MODBUS_FC_READ_COILS,
                                           ctx->req_addr, ctx->req_qty);
            break;
        case MBM_OP_READ_DISCRETE:
            n = mos_modbus_build_read_bits(ctx->tx_buf, sizeof(ctx->tx_buf),
                                           ctx->slave_addr,
                                           MOS_MODBUS_FC_READ_DISCRETE,
                                           ctx->req_addr, ctx->req_qty);
            break;
        case MBM_OP_READ_HOLDING:
            n = mos_modbus_build_read_regs(ctx->tx_buf, sizeof(ctx->tx_buf),
                                           ctx->slave_addr,
                                           MOS_MODBUS_FC_READ_HOLDING,
                                           ctx->req_addr, ctx->req_qty);
            break;
        case MBM_OP_READ_INPUT:
            n = mos_modbus_build_read_regs(ctx->tx_buf, sizeof(ctx->tx_buf),
                                           ctx->slave_addr,
                                           MOS_MODBUS_FC_READ_INPUT,
                                           ctx->req_addr, ctx->req_qty);
            break;
        case MBM_OP_WRITE_COIL:
            n = mos_modbus_build_write_coil(ctx->tx_buf, sizeof(ctx->tx_buf),
                                            ctx->slave_addr, ctx->req_addr,
                                            ctx->req_coil_on);
            break;
        case MBM_OP_WRITE_REG:
            n = mos_modbus_build_write_reg(ctx->tx_buf, sizeof(ctx->tx_buf),
                                           ctx->slave_addr, ctx->req_addr,
                                           ctx->req_qty);
            break;
        case MBM_OP_WRITE_COILS:
            n = mos_modbus_build_write_coils(ctx->tx_buf, sizeof(ctx->tx_buf),
                                             ctx->slave_addr, ctx->req_addr,
                                             ctx->bits, ctx->req_qty);
            break;
        case MBM_OP_WRITE_REGS:
            n = mos_modbus_build_write_regs(ctx->tx_buf, sizeof(ctx->tx_buf),
                                            ctx->slave_addr, ctx->req_addr,
                                            ctx->values, ctx->req_qty);
            break;
        default:
            return false;
    }
    if(n == 0u)
    {
        return false;
    }
    ctx->tx_len = n;
    return true;
}

static bool mbm_validate_rsp(mos_modbus_master_template_t *ctx)
{
    int rc;
    uint8_t exc = 0u;
    uint16_t qty = 0u;
    uint8_t fc;

    if(ctx == NULL)
    {
        return false;
    }

    switch(ctx->op)
    {
        case MBM_OP_READ_COILS:
        case MBM_OP_READ_DISCRETE:
            fc = (ctx->op == MBM_OP_READ_COILS) ? MOS_MODBUS_FC_READ_COILS
                                               : MOS_MODBUS_FC_READ_DISCRETE;
            rc = mos_modbus_parse_read_bits(ctx->rx_buf, ctx->rx_len,
                                            ctx->slave_addr, fc, ctx->bits,
                                            (uint16_t)sizeof(ctx->bits),
                                            ctx->req_qty, &exc);
            ctx->last_exception = exc;
            mbm_map_parse_err(ctx, rc);
            if(rc != MOS_MODBUS_OK)
            {
                return false;
            }
            ctx->value_count = ctx->req_qty;
            break;

        case MBM_OP_READ_HOLDING:
        case MBM_OP_READ_INPUT:
            fc = (ctx->op == MBM_OP_READ_HOLDING) ? MOS_MODBUS_FC_READ_HOLDING
                                                  : MOS_MODBUS_FC_READ_INPUT;
            rc = mos_modbus_parse_read_regs(ctx->rx_buf, ctx->rx_len,
                                            ctx->slave_addr, fc, ctx->values,
                                            MBM_REG_MAX, &qty, &exc);
            ctx->last_exception = exc;
            mbm_map_parse_err(ctx, rc);
            if(rc != MOS_MODBUS_OK)
            {
                return false;
            }
            if(qty != ctx->req_qty)
            {
                ctx->last_error = MBM_ERR_FORMAT;
                ctx->format_error_count++;
                return false;
            }
            ctx->value_count = qty;
            break;

        case MBM_OP_WRITE_COIL:
            rc = mos_modbus_parse_write_coil(ctx->rx_buf, ctx->rx_len,
                                            ctx->slave_addr, ctx->req_addr,
                                            ctx->req_coil_on, &exc);
            ctx->last_exception = exc;
            mbm_map_parse_err(ctx, rc);
            if(rc != MOS_MODBUS_OK)
            {
                return false;
            }
            ctx->value_count = 0u;
            break;

        case MBM_OP_WRITE_REG:
            rc = mos_modbus_parse_write_reg(ctx->rx_buf, ctx->rx_len,
                                            ctx->slave_addr, ctx->req_addr,
                                            ctx->req_qty, &exc);
            ctx->last_exception = exc;
            mbm_map_parse_err(ctx, rc);
            if(rc != MOS_MODBUS_OK)
            {
                return false;
            }
            ctx->value_count = 0u;
            break;

        case MBM_OP_WRITE_COILS:
            rc = mos_modbus_parse_write_coils(ctx->rx_buf, ctx->rx_len,
                                              ctx->slave_addr, ctx->req_addr,
                                              ctx->req_qty, &exc);
            ctx->last_exception = exc;
            mbm_map_parse_err(ctx, rc);
            if(rc != MOS_MODBUS_OK)
            {
                return false;
            }
            ctx->value_count = 0u;
            break;

        case MBM_OP_WRITE_REGS:
            rc = mos_modbus_parse_write_regs(ctx->rx_buf, ctx->rx_len,
                                             ctx->slave_addr, ctx->req_addr,
                                             ctx->req_qty, &exc);
            ctx->last_exception = exc;
            mbm_map_parse_err(ctx, rc);
            if(rc != MOS_MODBUS_OK)
            {
                return false;
            }
            ctx->value_count = 0u;
            break;

        default:
            ctx->last_error = MBM_ERR_FORMAT;
            return false;
    }

    ctx->response_ready = true;
    ctx->ok_count++;
    ctx->last_error = MBM_ERR_NONE;
    return true;
}

static void mbm_start_tx(mos_modbus_master_template_t *ctx)
{
    mbm_hw_dir_tx(ctx);
    ctx->rx_len = 0u;
    ctx->rx_frame_pending = false;
    ctx->rx_overflow_latched = false;
    ctx->tx_seq++;
    MOS_COMMON_MEMORY_BARRIER();
    mbm_hw_send(ctx, ctx->tx_buf, ctx->tx_len);
}

static void mbm_cancel_timer(mos_modbus_master_template_t *ctx)
{
    ctx->rsp_generation++;
    if(ctx->rsp_timer != 0u)
    {
        (void)mos_time_cancel(ctx->rsp_timer);
        ctx->rsp_timer = 0u;
    }
}

/* 装载超时；失败则立即投递同事件。两者都失败返回 false，调用方须同步收敛。 */
static bool mbm_arm_timer(mos_ao_t *ao, mos_modbus_master_template_t *ctx,
                          uint8_t sig, uint32_t timeout_ms)
{
    mbm_cancel_timer(ctx);
    ctx->rsp_generation++;
    ctx->rsp_timer = mos_post_later(ao, timeout_ms, sig,
                                    ctx->rsp_generation, NULL);
    if(ctx->rsp_timer != 0u)
    {
        return true;
    }
    if(ctx->timer_fail_count != UINT32_MAX)
    {
        ctx->timer_fail_count++;
    }
    return mos_post(ao, sig, ctx->rsp_generation, NULL);
}

static mos_evt_rc_t mbm_retry_or_fail(mos_ao_t *ao,
                                      mos_modbus_master_template_t *ctx)
{
    if(ctx->retry_left > 0u)
    {
        ctx->retry_left--;
        if(!mbm_arm_timer(ao, ctx, MBM_EVT_TX_TIMEOUT,
                          ctx->tx_timeout_ms))
        {
            ctx->timeout_count++;
            ctx->last_error = MBM_ERR_TIMEOUT;
            mbm_hw_dir_rx(ctx);
            MOS_TRAN(ao, MBM_S_IDLE);
        }
        ctx->timer_handoff = true;
        MOS_TRAN(ao, MBM_S_TX_BUSY);
    }
    MOS_TRAN(ao, MBM_S_IDLE);
}

static mos_evt_rc_t mbm_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_modbus_master_template_t *ctx = (mos_modbus_master_template_t *)ao->user;

    if(evt->sig == MBM_EVT_RX_FRAME)
    {
        ctx->rx_frame_pending = false;
        return MOS_EVT_OK;
    }
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t mbm_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_modbus_master_template_t *ctx = (mos_modbus_master_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            mos_crit_token_t key;

            ctx->timer_handoff = false;
            mbm_cancel_timer(ctx);
            key = mos_critical_enter_save();
            ctx->req_busy = false;
            mos_critical_exit_restore(key);
            return MOS_EVT_OK;
        }

        case MBM_EVT_REQ:
            if(!mbm_build_tx(ctx))
            {
                mos_crit_token_t key;
                ctx->last_error = MBM_ERR_FORMAT;
                key = mos_critical_enter_save();
                ctx->req_busy = false;
                mos_critical_exit_restore(key);
                return MOS_EVT_OK;
            }
            ctx->response_ready = false;
            ctx->value_count = 0u;
            ctx->retry_left = ctx->max_retry;
            if(!mbm_arm_timer(ao, ctx, MBM_EVT_TX_TIMEOUT,
                              ctx->tx_timeout_ms))
            {
                mos_crit_token_t key;
                ctx->timeout_count++;
                ctx->last_error = MBM_ERR_TIMEOUT;
                mbm_hw_stop_tx(ctx);
                key = mos_critical_enter_save();
                ctx->req_busy = false;
                ctx->rx_len = 0u;
                ctx->rx_frame_pending = false;
                ctx->rx_overflow_latched = false;
                mos_critical_exit_restore(key);
                mbm_hw_dir_rx(ctx);
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, MBM_S_TX_BUSY);

        default:
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t mbm_tx_busy(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_modbus_master_template_t *ctx = (mos_modbus_master_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            ctx->timer_handoff = false;
            mbm_start_tx(ctx);
            return MOS_EVT_OK;

        case MOS_SIG_EXIT:
            if(!ctx->timer_handoff)
            {
                mbm_cancel_timer(ctx);
            }
            ctx->timer_handoff = false;
            mbm_hw_stop_tx(ctx);
            ctx->rx_generation++;
            MOS_COMMON_MEMORY_BARRIER();
            mbm_hw_dir_rx(ctx);
            return MOS_EVT_OK;

        case MBM_EVT_TX_DONE:
            if(evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            if(!mbm_arm_timer(ao, ctx, MBM_EVT_RX_TIMEOUT,
                              ctx->rsp_timeout_ms))
            {
                ctx->timeout_count++;
                ctx->last_error = MBM_ERR_TIMEOUT;
                return mbm_retry_or_fail(ao, ctx);
            }
            ctx->timer_handoff = true;
            MOS_TRAN(ao, MBM_S_WAIT_RSP);

        case MBM_EVT_TX_TIMEOUT:
            if(evt->arg != ctx->rsp_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->rsp_timer = 0u;
            ctx->timeout_count++;
            ctx->last_error = MBM_ERR_TIMEOUT;
            return mbm_retry_or_fail(ao, ctx);

        case MBM_EVT_RX_OVERFLOW:
        {
            /* 保持既定自测契约（MM2）：TX_BUSY 收到溢出事件时记错并经 EXIT 停发收敛。 */
            mos_crit_token_t key = mos_critical_enter_save();
            ctx->rx_overflow_latched = false;
            ctx->rx_len = 0u;
            mos_critical_exit_restore(key);
            ctx->overflow_count++;
            ctx->last_error = MBM_ERR_OVERFLOW;
            return mbm_retry_or_fail(ao, ctx);
        }

        default:
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t mbm_wait_rsp(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_modbus_master_template_t *ctx = (mos_modbus_master_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            ctx->timer_handoff = false;
            return MOS_EVT_OK;

        case MOS_SIG_EXIT:
            if(!ctx->timer_handoff)
            {
                mbm_cancel_timer(ctx);
            }
            ctx->timer_handoff = false;
            return MOS_EVT_OK;

        case MBM_EVT_RX_FRAME:
            if(evt->arg != ctx->rx_generation)
            {
                ctx->rx_frame_pending = false;
                return MOS_EVT_OK;
            }
            if(mbm_validate_rsp(ctx))
            {
                ctx->rx_frame_pending = false;
                MOS_TRAN(ao, MBM_S_IDLE);
            }
            ctx->rx_frame_pending = false;
            return mbm_retry_or_fail(ao, ctx);

        case MBM_EVT_RX_TIMEOUT:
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
            ctx->last_error = MBM_ERR_TIMEOUT;
            return mbm_retry_or_fail(ao, ctx);

        case MBM_EVT_RX_OVERFLOW:
            ctx->overflow_count++;
            ctx->last_error = MBM_ERR_OVERFLOW;
            return mbm_retry_or_fail(ao, ctx);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t s_mbm_states[MBM_S_COUNT] = {
    [MBM_S_TOP] = MOS_STATE(MOS_STATE_NONE, mbm_top),
    [MBM_S_IDLE] = MOS_STATE(MBM_S_TOP, mbm_idle),
    [MBM_S_TX_BUSY] = MOS_STATE(MBM_S_TOP, mbm_tx_busy),
    [MBM_S_WAIT_RSP] = MOS_STATE(MBM_S_TOP, mbm_wait_rsp)
};

static bool mbm_busy(const mos_modbus_master_template_t *ctx)
{
    return (ctx != NULL) &&
           (ctx->req_busy || ctx->response_ready ||
            (mos_ao_state(&ctx->ao) != MBM_S_IDLE));
}

static bool mbm_claim_request(mos_modbus_master_template_t *ctx)
{
    mos_crit_token_t key;
    bool busy;

    if(ctx == NULL)
    {
        return false;
    }
    key = mos_critical_enter_save();
    busy = mbm_busy(ctx);

    if(!busy)
    {
        ctx->req_busy = true;
    }
    mos_critical_exit_restore(key);
    if(busy)
    {
        ctx->last_error = MBM_ERR_BUSY;
        return false;
    }
    return true;
}

static bool mbm_post_req(mos_modbus_master_template_t *ctx)
{
    if(!mos_post(&ctx->ao, MBM_EVT_REQ, 0u, NULL))
    {
        mos_crit_token_t key = mos_critical_enter_save();

        ctx->req_busy = false;
        mos_critical_exit_restore(key);
        ctx->last_error = MBM_ERR_BUSY;
        return false;
    }
    return true;
}

bool mos_modbus_master_template_init(mos_modbus_master_template_t *ctx,
                                     mos_evt_t *queue, uint8_t qsize,
                                     uint8_t prio, uint8_t slave_addr,
                                     uint8_t max_retry, uint32_t rsp_timeout_ms,
                                     uint32_t tx_timeout_ms)
{
    if((ctx == NULL) || (queue == NULL) || (qsize == 0u) ||
       (rsp_timeout_ms == 0u) || (tx_timeout_ms == 0u))
    {
        return false;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->slave_addr = slave_addr;
    ctx->max_retry = max_retry;
    ctx->rsp_timeout_ms = rsp_timeout_ms;
    ctx->tx_timeout_ms = tx_timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
                                     .name = "mb_master",
                                     .user = ctx,
                                     .queue_buf = queue,
                                     .queue_size = qsize,
                                     .states = s_mbm_states,
                                     .state_count = MBM_S_COUNT,
                                     .initial = MBM_S_IDLE,
                                     .prio = prio});
}

/* read/write 请求与 take API 仅由单一任务调用或由调用方串行化；它们与 AO 共享状态且不加锁，不能从 ISR 调用。 */
bool mos_modbus_master_template_read_coils(mos_modbus_master_template_t *ctx,
                                           uint16_t addr, uint16_t qty)
{
    if((ctx == NULL) || (qty == 0u) || (qty > MBM_BIT_MAX))
    {
        if(ctx != NULL)
        {
            ctx->last_error = MBM_ERR_FORMAT;
        }
        return false;
    }
    if(!mbm_claim_request(ctx))
    {
        return false;
    }
    ctx->op = MBM_OP_READ_COILS;
    ctx->req_addr = addr;
    ctx->req_qty = qty;
    return mbm_post_req(ctx);
}

bool mos_modbus_master_template_read_discrete(mos_modbus_master_template_t *ctx,
                                             uint16_t addr, uint16_t qty)
{
    if((ctx == NULL) || (qty == 0u) || (qty > MBM_BIT_MAX))
    {
        if(ctx != NULL)
        {
            ctx->last_error = MBM_ERR_FORMAT;
        }
        return false;
    }
    if(!mbm_claim_request(ctx))
    {
        return false;
    }
    ctx->op = MBM_OP_READ_DISCRETE;
    ctx->req_addr = addr;
    ctx->req_qty = qty;
    return mbm_post_req(ctx);
}

bool mos_modbus_master_template_read_holding(mos_modbus_master_template_t *ctx,
                                             uint16_t addr, uint16_t qty)
{
    if((ctx == NULL) || (qty == 0u) || (qty > MBM_REG_MAX))
    {
        if(ctx != NULL)
        {
            ctx->last_error = MBM_ERR_FORMAT;
        }
        return false;
    }
    if(!mbm_claim_request(ctx))
    {
        return false;
    }
    ctx->op = MBM_OP_READ_HOLDING;
    ctx->req_addr = addr;
    ctx->req_qty = qty;
    return mbm_post_req(ctx);
}

bool mos_modbus_master_template_read_input(mos_modbus_master_template_t *ctx,
                                           uint16_t addr, uint16_t qty)
{
    if((ctx == NULL) || (qty == 0u) || (qty > MBM_REG_MAX))
    {
        if(ctx != NULL)
        {
            ctx->last_error = MBM_ERR_FORMAT;
        }
        return false;
    }
    if(!mbm_claim_request(ctx))
    {
        return false;
    }
    ctx->op = MBM_OP_READ_INPUT;
    ctx->req_addr = addr;
    ctx->req_qty = qty;
    return mbm_post_req(ctx);
}

bool mos_modbus_master_template_write_coil(mos_modbus_master_template_t *ctx,
                                          uint16_t addr, bool on)
{
    if(ctx == NULL)
    {
        return false;
    }
    if(!mbm_claim_request(ctx))
    {
        return false;
    }
    ctx->op = MBM_OP_WRITE_COIL;
    ctx->req_addr = addr;
    ctx->req_coil_on = on;
    ctx->req_qty = on ? 1u : 0u;
    return mbm_post_req(ctx);
}

bool mos_modbus_master_template_write_reg(mos_modbus_master_template_t *ctx,
                                         uint16_t addr, uint16_t value)
{
    if(ctx == NULL)
    {
        return false;
    }
    if(!mbm_claim_request(ctx))
    {
        return false;
    }
    ctx->op = MBM_OP_WRITE_REG;
    ctx->req_addr = addr;
    ctx->req_qty = value;
    return mbm_post_req(ctx);
}

bool mos_modbus_master_template_write_coils(mos_modbus_master_template_t *ctx,
                                            uint16_t addr, const uint8_t *bits,
                                            uint16_t qty)
{
    uint16_t nbytes;

    if((ctx == NULL) || (bits == NULL) || (qty == 0u) || (qty > MBM_BIT_MAX))
    {
        if(ctx != NULL)
        {
            ctx->last_error = MBM_ERR_FORMAT;
        }
        return false;
    }
    nbytes = (uint16_t)((qty + 7u) / 8u);
    if(!mbm_claim_request(ctx))
    {
        return false;
    }
    memcpy(ctx->bits, bits, nbytes);
    ctx->op = MBM_OP_WRITE_COILS;
    ctx->req_addr = addr;
    ctx->req_qty = qty;
    return mbm_post_req(ctx);
}

bool mos_modbus_master_template_write_regs(mos_modbus_master_template_t *ctx,
                                          uint16_t addr, const uint16_t *values,
                                          uint16_t qty)
{
    if((ctx == NULL) || (values == NULL) || (qty == 0u) || (qty > MBM_REG_MAX))
    {
        if(ctx != NULL)
        {
            ctx->last_error = MBM_ERR_FORMAT;
        }
        return false;
    }
    if(!mbm_claim_request(ctx))
    {
        return false;
    }
    memcpy(ctx->values, values, (size_t)qty * sizeof(uint16_t));
    ctx->op = MBM_OP_WRITE_REGS;
    ctx->req_addr = addr;
    ctx->req_qty = qty;
    return mbm_post_req(ctx);
}

bool mos_modbus_master_template_tx_done_isr(mos_modbus_master_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_isr(&ctx->ao, MBM_EVT_TX_DONE, ctx->tx_seq, NULL);
}

bool mos_modbus_master_template_rx_byte_isr(mos_modbus_master_template_t *ctx,
                                           uint8_t ch)
{
    mos_crit_token_t key;
    bool ok;

    if(ctx == NULL)
    {
        return false;
    }
    key = mos_critical_enter_save();
    if(ctx->dir_tx || ctx->rx_frame_pending || ctx->response_ready ||
       ctx->rx_overflow_latched)
    {
        mos_critical_exit_restore(key);
        return false;
    }
    if(ctx->rx_len >= (uint16_t)sizeof(ctx->rx_buf))
    {
        ctx->rx_overflow_latched = true;
        ok = mos_post_isr(&ctx->ao, MBM_EVT_RX_OVERFLOW, 0u, NULL);
        if(!ok)
        {
            ctx->rx_overflow_latched = false;
        }
        mos_critical_exit_restore(key);
        return ok;
    }
    ctx->rx_buf[ctx->rx_len++] = ch;
    mos_critical_exit_restore(key);
    return true;
}

bool mos_modbus_master_template_gap_timeout_isr(
    mos_modbus_master_template_t *ctx)
{
    mos_crit_token_t key;
    bool posted;

    if(ctx == NULL)
    {
        return false;
    }
    key = mos_critical_enter_save();
    if(ctx->dir_tx || (ctx->rx_len == 0u) || ctx->rx_frame_pending ||
       ctx->response_ready || ctx->rx_overflow_latched)
    {
        mos_critical_exit_restore(key);
        return false;
    }
    ctx->rx_frame_pending = true;
    posted = mos_post_isr(&ctx->ao, MBM_EVT_RX_FRAME, ctx->rx_generation, NULL);
    if(!posted)
    {
        ctx->rx_frame_pending = false;
    }
    mos_critical_exit_restore(key);
    return posted;
}

/* take_* 与请求 API 共享结果状态且不加锁；只由单一任务调用或由调用方串行化。 */
bool mos_modbus_master_template_take_regs(mos_modbus_master_template_t *ctx,
                                         uint16_t *out, uint16_t max_qty,
                                         uint16_t *out_qty)
{
    if((ctx == NULL) || (out == NULL) || (out_qty == NULL) || !ctx->response_ready ||
       ((ctx->value_count > 0u) && (ctx->op != MBM_OP_READ_HOLDING) &&
        (ctx->op != MBM_OP_READ_INPUT)) ||
       (ctx->value_count > MBM_REG_MAX) || (max_qty < ctx->value_count))
    {
        return false;
    }
    if(ctx->value_count > 0u)
    {
        memcpy(out, ctx->values, (size_t)ctx->value_count * sizeof(uint16_t));
    }
    *out_qty = ctx->value_count;
    ctx->response_ready = false;
    return true;
}

/* 取读线圈/离散结果（LSB-first 打包）；max_bytes >= ceil(qty/8)。 */
bool mos_modbus_master_template_take_bits(mos_modbus_master_template_t *ctx,
                                          uint8_t *out, uint16_t max_bytes,
                                          uint16_t *out_qty)
{
    uint16_t nbytes;

    if((ctx == NULL) || (out == NULL) || (out_qty == NULL) || !ctx->response_ready ||
       ((ctx->value_count > 0u) && (ctx->op != MBM_OP_READ_COILS) &&
        (ctx->op != MBM_OP_READ_DISCRETE)))
    {
        return false;
    }
    nbytes = (uint16_t)((ctx->value_count + 7u) / 8u);
    if((nbytes > (uint16_t)sizeof(ctx->bits)) || (max_bytes < nbytes))
    {
        return false;
    }
    if(nbytes > 0u)
    {
        memcpy(out, ctx->bits, nbytes);
    }
    *out_qty = ctx->value_count;
    ctx->response_ready = false;
    return true;
}

bool mos_modbus_master_template_take_adu(mos_modbus_master_template_t *ctx,
                                        uint8_t *buf, uint16_t buf_size,
                                        uint16_t *out_len)
{
    if((ctx == NULL) || (buf == NULL) || (out_len == NULL) || !ctx->response_ready ||
       (ctx->rx_len > (uint16_t)sizeof(ctx->rx_buf)) || (buf_size < ctx->rx_len))
    {
        return false;
    }
    memcpy(buf, ctx->rx_buf, ctx->rx_len);
    *out_len = ctx->rx_len;
    ctx->response_ready = false;
    return true;
}

uint8_t mos_modbus_master_template_last_error(
    const mos_modbus_master_template_t *ctx)
{
    return (ctx == NULL) ? MBM_ERR_FORMAT : ctx->last_error;
}

uint8_t mos_modbus_master_template_last_exception(
    const mos_modbus_master_template_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->last_exception;
}
