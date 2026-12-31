/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_modbus_slave_template.h"
#include "../../mos_common/mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * Modbus RTU 从站模板（RS485 AO + mos_modbus_slave_handle）
 *
 * 工程加入 mos_modbus.c + mos_crc.c。
 * handlers 提供线圈/寄存器读写回调，init 时传入。
 * ISR：rx_byte → gap_timeout；有响应时 tx_done。
 *
 * FC：01/02/03/04/05/06/0F/10。广播写执行不回包；坏 CRC/站号不符静默丢弃。
 */

enum
{
    MBS_EVT_RX_FRAME = 1u,
    MBS_EVT_TX_DONE,
    MBS_EVT_TX_TIMEOUT,
    MBS_EVT_RX_OVERFLOW
};

enum
{
    MBS_S_TOP = 0u,
    MBS_S_IDLE,
    MBS_S_TX_BUSY,
    MBS_S_COUNT
};

static void mbs_hw_dir_tx(mos_modbus_slave_template_t *ctx)
{
    if(ctx != NULL)
    {
        ctx->dir_tx = true;
        MOS_COMMON_MEMORY_BARRIER();
        mos_modbus_slave_template_port_dir_tx(ctx);
    }
}

static void mbs_hw_dir_rx(mos_modbus_slave_template_t *ctx)
{
    if(ctx != NULL)
    {
        mos_modbus_slave_template_port_dir_rx(ctx);
        MOS_COMMON_MEMORY_BARRIER();
        ctx->dir_tx = false;
    }
}

static void mbs_hw_send(mos_modbus_slave_template_t *ctx,
                        const uint8_t *data, uint16_t len)
{
    mos_modbus_slave_template_port_send(ctx, data, len);
}

/* stop 返回后驱动不得上报该 TX DONE，因为序号只过滤已排队事件。 */
static void mbs_hw_stop_tx(mos_modbus_slave_template_t *ctx)
{
    mos_modbus_slave_template_port_stop_tx(ctx);
}

static void mbs_cancel_timer(mos_modbus_slave_template_t *ctx)
{
    ctx->tx_generation++;
    if(ctx->tx_timer != 0u)
    {
        (void)mos_time_cancel(ctx->tx_timer);
        ctx->tx_timer = 0u;
    }
}

static bool mbs_arm_timer(mos_ao_t *ao, mos_modbus_slave_template_t *ctx,
                          uint8_t sig)
{
    if(ctx->tx_timer != 0u)
    {
        (void)mos_time_cancel(ctx->tx_timer);
        ctx->tx_timer = 0u;
    }
    ctx->tx_generation++;
    ctx->tx_timer = mos_post_later(ao, ctx->tx_timeout_ms, sig,
                                   ctx->tx_generation, NULL);
    if(ctx->tx_timer != 0u)
    {
        return true;
    }
    if(ctx->timer_fail_count != UINT32_MAX)
    {
        ctx->timer_fail_count++;
    }
    return mos_post(ao, sig, ctx->tx_generation, NULL);
}

static void mbs_start_tx(mos_modbus_slave_template_t *ctx)
{
    mbs_hw_dir_tx(ctx);
    ctx->tx_seq++;
    MOS_COMMON_MEMORY_BARRIER();
    mbs_hw_send(ctx, ctx->tx_buf, ctx->tx_len);
}

static mos_evt_rc_t mbs_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_modbus_slave_template_t *ctx = (mos_modbus_slave_template_t *)ao->user;

    if(evt->sig == MBS_EVT_RX_FRAME)
    {
        ctx->rx_frame_pending = false;
        return MOS_EVT_OK;
    }
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t mbs_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_modbus_slave_template_t *ctx = (mos_modbus_slave_template_t *)ao->user;
    int rc;
    uint16_t rsp_len = 0u;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            mos_crit_token_t key;

            mbs_cancel_timer(ctx);
            mbs_hw_stop_tx(ctx);
            key = mos_critical_enter_save();
            ctx->rx_frame_pending = false;
            ctx->rx_len = 0u;
            ctx->rx_overflow_latched = false;
            mos_critical_exit_restore(key);
            mbs_hw_dir_rx(ctx);
            return MOS_EVT_OK;
        }

        case MBS_EVT_RX_FRAME:
            /* 解析期间保持 rx_frame_pending 置位，阻止 RX ISR 覆盖 rx_buf。 */
            rc = mos_modbus_slave_handle(&ctx->slave, ctx->rx_buf, ctx->rx_len,
                                         ctx->tx_buf, sizeof(ctx->tx_buf),
                                         &rsp_len);
            if((rc != MOS_MODBUS_OK) || (rsp_len == 0u))
            {
                mos_crit_token_t key = mos_critical_enter_save();
                ctx->rx_len = 0u;
                ctx->rx_frame_pending = false;
                mos_critical_exit_restore(key);
                if((rc != MOS_MODBUS_OK) && (ctx->handle_error_count != UINT32_MAX))
                {
                    ctx->handle_error_count++;
                }
                return MOS_EVT_OK;
            }
            ctx->tx_len = rsp_len;
            if(!mbs_arm_timer(ao, ctx, MBS_EVT_TX_TIMEOUT))
            {
                mos_crit_token_t key;
                if(ctx->tx_timeout_count != UINT32_MAX)
                {
                    ctx->tx_timeout_count++;
                }
                mbs_hw_stop_tx(ctx);
                key = mos_critical_enter_save();
                ctx->rx_len = 0u;
                ctx->rx_frame_pending = false;
                mos_critical_exit_restore(key);
                mbs_hw_dir_rx(ctx);
                return MOS_EVT_OK;
            }
            ctx->rx_len = 0u;
            MOS_TRAN(ao, MBS_S_TX_BUSY);

        case MBS_EVT_RX_OVERFLOW:
            ctx->rx_overflow_latched = false;
            ctx->rx_len = 0u;
            if(ctx->overflow_count != UINT32_MAX)
            {
                ctx->overflow_count++;
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t mbs_tx_busy(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_modbus_slave_template_t *ctx = (mos_modbus_slave_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            mbs_start_tx(ctx);
            return MOS_EVT_OK;

        case MOS_SIG_EXIT:
            mbs_cancel_timer(ctx);
            mbs_hw_stop_tx(ctx);
            mbs_hw_dir_rx(ctx);
            return MOS_EVT_OK;

        case MBS_EVT_TX_DONE:
            if(evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            if(ctx->ok_count != UINT32_MAX)
            {
                ctx->ok_count++;
            }
            MOS_TRAN(ao, MBS_S_IDLE);

        case MBS_EVT_TX_TIMEOUT:
            if(evt->arg != ctx->tx_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->tx_timer = 0u;
            if(ctx->tx_timeout_count != UINT32_MAX)
            {
                ctx->tx_timeout_count++;
            }
            MOS_TRAN(ao, MBS_S_IDLE);

        case MBS_EVT_RX_FRAME:
            /* 发送期间迟到的帧标记清掉，回到 IDLE 再收 */
            ctx->rx_frame_pending = false;
            ctx->rx_len = 0u;
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t s_mbs_states[MBS_S_COUNT] = {
    [MBS_S_TOP] = MOS_STATE(MOS_STATE_NONE, mbs_top),
    [MBS_S_IDLE] = MOS_STATE(MBS_S_TOP, mbs_idle),
    [MBS_S_TX_BUSY] = MOS_STATE(MBS_S_TOP, mbs_tx_busy)};

bool mos_modbus_slave_template_init(mos_modbus_slave_template_t *ctx,
                                    mos_evt_t *queue, uint8_t qsize,
                                    uint8_t prio, uint8_t unit,
                                    const mos_modbus_slave_handlers_t *handlers,
                                    void *handler_ctx, uint32_t tx_timeout_ms)
{
    if((ctx == NULL) || (queue == NULL) || (qsize == 0u) ||
       (tx_timeout_ms == 0u))
    {
        return false;
    }
    memset(ctx, 0, sizeof(*ctx));
    if(!mos_modbus_slave_init(&ctx->slave, unit, handlers, handler_ctx))
    {
        return false;
    }
    ctx->tx_timeout_ms = tx_timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
                                     .name = "mb_slave",
                                     .user = ctx,
                                     .queue_buf = queue,
                                     .queue_size = qsize,
                                     .states = s_mbs_states,
                                     .state_count = MBS_S_COUNT,
                                     .initial = MBS_S_IDLE,
                                     .prio = prio});
}

bool mos_modbus_slave_template_rx_byte_isr(mos_modbus_slave_template_t *ctx,
                                          uint8_t ch)
{
    mos_crit_token_t key;
    bool ok = true;

    if(ctx == NULL)
    {
        return false;
    }
    key = mos_critical_enter_save();
    if(ctx->dir_tx || ctx->rx_frame_pending || ctx->rx_overflow_latched)
    {
        mos_critical_exit_restore(key);
        return false;
    }
    if(ctx->rx_len >= (uint16_t)sizeof(ctx->rx_buf))
    {
        ctx->rx_overflow_latched = true;
        ok = mos_post_isr(&ctx->ao, MBS_EVT_RX_OVERFLOW, 0u, NULL);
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

bool mos_modbus_slave_template_gap_timeout_isr(mos_modbus_slave_template_t *ctx)
{
    mos_crit_token_t key;
    bool posted;

    if(ctx == NULL)
    {
        return false;
    }
    key = mos_critical_enter_save();
    if(ctx->dir_tx || (ctx->rx_len == 0u) || ctx->rx_frame_pending ||
       ctx->rx_overflow_latched)
    {
        mos_critical_exit_restore(key);
        return false;
    }
    ctx->rx_frame_pending = true;
    posted = mos_post_isr(&ctx->ao, MBS_EVT_RX_FRAME, ctx->rx_len, NULL);
    if(!posted)
    {
        ctx->rx_frame_pending = false;
    }
    mos_critical_exit_restore(key);
    return posted;
}

bool mos_modbus_slave_template_tx_done_isr(mos_modbus_slave_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_isr(&ctx->ao, MBS_EVT_TX_DONE, ctx->tx_seq, NULL);
}

const mos_modbus_slave_stats_t *
mos_modbus_slave_template_stats(const mos_modbus_slave_template_t *ctx)
{
    return (ctx == NULL) ? NULL : &ctx->slave.stats;
}
