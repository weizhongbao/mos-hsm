/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_can_service_template.h"
#include "../../mos_common/mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * CAN 服务模板
 *
 * 适用场景：
 * - 发送队列 + 完成中断
 * - 接收 FIFO 排空
 * - 周期心跳
 * - bus-off 恢复
 */

enum {
    CAN_TPL_EVT_RX_READY = 1u,
    CAN_TPL_EVT_RX_OVERFLOW,
    CAN_TPL_EVT_TX_KICK,
    CAN_TPL_EVT_TX_DONE,
    CAN_TPL_EVT_TX_ERROR,
    CAN_TPL_EVT_HEARTBEAT,
    CAN_TPL_EVT_BUS_OFF,
    CAN_TPL_EVT_RECOVER,
    CAN_TPL_EVT_TX_TIMEOUT
};

enum {
    CAN_TPL_S_TOP = 0u,
    CAN_TPL_S_ACTIVE,
    CAN_TPL_S_BUS_OFF,
    CAN_TPL_S_COUNT
};

/* 通过应用端口发送一帧，避免模板绑定具体 CAN 控制器。 */
static void can_tpl_hw_send(mos_can_service_template_t *ctx,
                            const mos_can_tpl_frame_t *frame)
{
    mos_can_service_template_port_send(ctx, frame);
}

/* 通过应用端口中止发送，避免模板绑定具体 CAN 控制器。 */
/* abort 返回后驱动不得上报该 TX DONE/ERROR，因为序号只过滤已排队事件。 */
static void can_tpl_hw_abort(mos_can_service_template_t *ctx)
{
    mos_can_service_template_port_abort(ctx);
}

/* 通过应用端口恢复控制器，避免模板绑定具体 CAN 控制器。 */
static void can_tpl_hw_recover(mos_can_service_template_t *ctx)
{
    mos_can_service_template_port_recover(ctx);
}

/* AO 上下文将一帧写入发送环；队满时拒绝入队。 */
static bool can_tpl_tx_push(mos_can_service_template_t *ctx, const mos_can_tpl_frame_t *frame)
{
    if(ctx == NULL || frame == NULL || ctx->tx_count >= CAN_TPL_TX_DEPTH)
    {
        return false;
    }

    ctx->tx_fifo[ctx->tx_tail] = *frame;
    ctx->tx_tail = (uint8_t)((ctx->tx_tail + 1u) % CAN_TPL_TX_DEPTH);
    ctx->tx_count++;
    return true;
}

/* AO 上下文取出发送队头；空队列时不修改输出。 */
static bool can_tpl_tx_pop(mos_can_service_template_t *ctx, mos_can_tpl_frame_t *frame)
{
    if(ctx == NULL || frame == NULL || ctx->tx_count == 0u)
    {
        return false;
    }

    *frame = ctx->tx_fifo[ctx->tx_head];
    ctx->tx_head = (uint8_t)((ctx->tx_head + 1u) % CAN_TPL_TX_DEPTH);
    ctx->tx_count--;
    return true;
}

/* ISR 单生产者写入接收环；满时拒绝新帧并累计丢弃数。 */
static bool can_tpl_rx_push(mos_can_service_template_t *ctx, const mos_can_tpl_frame_t *frame)
{
    uint16_t tail;

    if(ctx == NULL || frame == NULL)
    {
        return false;
    }

    tail = ctx->rx_tail;
    if((uint16_t)(tail - ctx->rx_head) >= CAN_TPL_RX_DEPTH)
    {
        return false;
    }
    ctx->rx_fifo[tail % CAN_TPL_RX_DEPTH] = *frame;
    MOS_COMMON_MEMORY_BARRIER();
    ctx->rx_tail = (uint16_t)(tail + 1u);
    return true;
}

/* AO 单消费者取出一帧；空队列时不修改输出。 */
static bool can_tpl_rx_pop(mos_can_service_template_t *ctx, mos_can_tpl_frame_t *frame)
{
    uint16_t head;

    if(ctx == NULL || frame == NULL)
    {
        return false;
    }

    head = ctx->rx_head;
    if(head == ctx->rx_tail)
    {
        return false;
    }
    MOS_COMMON_MEMORY_BARRIER();
    *frame = ctx->rx_fifo[head % CAN_TPL_RX_DEPTH];
    MOS_COMMON_MEMORY_BARRIER();
    ctx->rx_head = (uint16_t)(head + 1u);
    return true;
}

/* 取消指定定时器并清零句柄；空句柄视为已取消。 */
static void can_tpl_cancel_timer(mos_timer_id_t *timer_id, uint32_t *generation)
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

/* 装载下一次心跳定时器；装载失败时仅累计计数。 */
static void can_tpl_arm_heartbeat(mos_can_service_template_t *ctx)
{
    if(ctx == NULL || ctx->heartbeat_ms == 0u)
    {
        return;
    }

    ctx->heartbeat_generation++;
    ctx->heartbeat_timer = mos_post_later(&ctx->ao, ctx->heartbeat_ms, CAN_TPL_EVT_HEARTBEAT,
                                          ctx->heartbeat_generation, NULL);
    if(ctx->heartbeat_timer == 0u && ctx->timer_fail_count != UINT32_MAX)
    {
        ctx->timer_fail_count++;
    }
}

/* 装载 bus-off 恢复定时器；装载失败时保持 BUS_OFF 等待上层诊断。 */
static void can_tpl_arm_recover(mos_can_service_template_t *ctx)
{
    if(ctx == NULL || ctx->recover_ms == 0u)
    {
        return;
    }

    ctx->recover_generation++;
    ctx->recover_timer = mos_post_later(&ctx->ao, ctx->recover_ms, CAN_TPL_EVT_RECOVER,
                                        ctx->recover_generation, NULL);
    if(ctx->recover_timer == 0u && ctx->timer_fail_count != UINT32_MAX)
    {
        /* 保持 BUS_OFF 是安全失败，等待上层诊断或复位。 */
        ctx->timer_fail_count++;
    }
}

static bool can_tpl_arm_tx_timer(mos_ao_t *ao,
                                 mos_can_service_template_t *ctx)
{
    can_tpl_cancel_timer(&ctx->tx_timer, &ctx->tx_generation);
    ctx->tx_timer = mos_post_later(ao, ctx->tx_timeout_ms,
                                   CAN_TPL_EVT_TX_TIMEOUT,
                                   ctx->tx_generation, NULL);
    if(ctx->tx_timer != 0u)
    {
        return true;
    }
    if(ctx->timer_fail_count != UINT32_MAX)
    {
        ctx->timer_fail_count++;
    }
    return mos_post(ao, CAN_TPL_EVT_TX_TIMEOUT, ctx->tx_generation, NULL);
}

/* 合并重复发送 kick；调用方在 AO 上下文中调用。 */
static bool can_tpl_schedule_kick(mos_can_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    if(ctx->tx_busy || ctx->tx_kick_pending)
    {
        return true;
    }

    ctx->tx_kick_pending = true;
    if(!mos_post(&ctx->ao, CAN_TPL_EVT_TX_KICK, 0u, NULL))
    {
        ctx->tx_kick_pending = false;
        return false;
    }
    return true;
}

/* 仅在硬件空闲时启动队头帧，避免并发占用发送外设。 */
static bool can_tpl_start_next_tx(mos_ao_t *ao,
                                  mos_can_service_template_t *ctx)
{
    mos_can_tpl_frame_t frame;
    mos_sched_status_t lock;

    if(ctx == NULL)
    {
        return false;
    }
    for(;;)
    {
        lock = mos_sched_lock(MOS_MAX_AO);
        if(ctx->tx_busy)
        {
            mos_sched_unlock(lock);
            return false;
        }
        if(!can_tpl_tx_pop(ctx, &frame))
        {
            ctx->tx_busy = false;
            mos_sched_unlock(lock);
            return false;
        }
        ctx->tx_busy = true;
        mos_sched_unlock(lock);

        if(can_tpl_arm_tx_timer(ao, ctx))
        {
            ctx->tx_seq++;
            MOS_COMMON_MEMORY_BARRIER();
            can_tpl_hw_send(ctx, &frame);
            return true;
        }
        lock = mos_sched_lock(MOS_MAX_AO);
        ctx->tx_busy = false;
        ctx->tx_error_count++;
        mos_sched_unlock(lock);
    }
}

/* 在 AO 上下文排空接收环，更新最近帧副本与接收统计。 */
static void can_tpl_drain_rx(mos_can_service_template_t *ctx)
{
    mos_can_tpl_frame_t frame;

    if(ctx == NULL)
    {
        return;
    }

    while(can_tpl_rx_pop(ctx, &frame))
    {
        ctx->last_rx = frame;
        ctx->recv_count++;
    }
}

/* 顶层状态：公共父状态兜底，返回 mos_evt_rc_t，默认忽略未处理事件。 */
static mos_evt_rc_t can_tpl_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 在线态处理发送完成、接收帧与心跳；队列操作由 AO 串行化。 */
static mos_evt_rc_t can_tpl_active(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_can_service_template_t *ctx = (mos_can_service_template_t *)ao->user;
    mos_can_tpl_frame_t hb;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);

            if(ctx->tx_count > 0u && !ctx->tx_busy)
            {
                (void)can_tpl_schedule_kick(ctx);
            }
            mos_sched_unlock(lock);
            can_tpl_arm_heartbeat(ctx);
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            mos_sched_status_t lock;

            can_tpl_cancel_timer(&ctx->heartbeat_timer, &ctx->heartbeat_generation);
            can_tpl_cancel_timer(&ctx->tx_timer, &ctx->tx_generation);
            lock = mos_sched_lock(MOS_MAX_AO);
            ctx->tx_busy = false;
            ctx->tx_kick_pending = false;
            mos_sched_unlock(lock);
            can_tpl_hw_abort(ctx);
            return MOS_EVT_OK;
        }

        case CAN_TPL_EVT_RX_READY:
            can_tpl_drain_rx(ctx);
            return MOS_EVT_OK;

        case CAN_TPL_EVT_RX_OVERFLOW:
            ctx->rx_drop_count++;
            return MOS_EVT_OK;

        case CAN_TPL_EVT_TX_KICK:
        {
            mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);
            ctx->tx_kick_pending = false;
            mos_sched_unlock(lock);
            (void)can_tpl_start_next_tx(ao, ctx);
            return MOS_EVT_OK;
        }

        case CAN_TPL_EVT_TX_DONE:
        {
            mos_sched_status_t lock;
            if(!ctx->tx_busy || evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            can_tpl_cancel_timer(&ctx->tx_timer, &ctx->tx_generation);
            ctx->sent_count++;
            lock = mos_sched_lock(MOS_MAX_AO);
            ctx->tx_busy = false;
            mos_sched_unlock(lock);
            (void)can_tpl_start_next_tx(ao, ctx);
            return MOS_EVT_OK;
        }

        case CAN_TPL_EVT_TX_ERROR:
        {
            mos_sched_status_t lock;
            if(!ctx->tx_busy || evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            can_tpl_hw_abort(ctx);
            can_tpl_cancel_timer(&ctx->tx_timer, &ctx->tx_generation);
            ctx->tx_error_count++;
            lock = mos_sched_lock(MOS_MAX_AO);
            ctx->tx_busy = false;
            mos_sched_unlock(lock);
            (void)can_tpl_start_next_tx(ao, ctx);
            return MOS_EVT_OK;
        }

        case CAN_TPL_EVT_TX_TIMEOUT:
        {
            mos_sched_status_t lock;
            if(evt->arg != ctx->tx_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->tx_timer = 0u;
            can_tpl_hw_abort(ctx);
            can_tpl_cancel_timer(&ctx->tx_timer, &ctx->tx_generation);
            ctx->tx_timeout_count++;
            ctx->tx_error_count++;
            lock = mos_sched_lock(MOS_MAX_AO);
            ctx->tx_busy = false;
            mos_sched_unlock(lock);
            (void)can_tpl_start_next_tx(ao, ctx);
            return MOS_EVT_OK;
        }

        case CAN_TPL_EVT_HEARTBEAT:
            if(evt->arg != ctx->heartbeat_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->heartbeat_timer = 0u;
            memset(&hb, 0, sizeof(hb));
            hb.id = 0x700u;
            hb.dlc = 1u;
            hb.data[0] = (uint8_t)(ctx->sent_count & 0xFFu);
            {
                mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);
                if(can_tpl_tx_push(ctx, &hb))
                {
                    (void)can_tpl_schedule_kick(ctx);
                }
                mos_sched_unlock(lock);
            }
            can_tpl_arm_heartbeat(ctx);
            return MOS_EVT_OK;

        case CAN_TPL_EVT_BUS_OFF:
            ctx->bus_off_count++;
            MOS_TRAN(ao, CAN_TPL_S_BUS_OFF);

        default:
            return MOS_EVT_SUPER;
    }
}

/* bus-off 时停止发送并等待恢复定时器，避免在故障期间继续排队发送。 */
static mos_evt_rc_t can_tpl_bus_off(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_can_service_template_t *ctx = (mos_can_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);

            ctx->tx_busy = false;
            ctx->tx_kick_pending = false;
            mos_sched_unlock(lock);
            can_tpl_cancel_timer(&ctx->tx_timer, &ctx->tx_generation);
            can_tpl_cancel_timer(&ctx->heartbeat_timer, &ctx->heartbeat_generation);
            can_tpl_arm_recover(ctx);
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
            can_tpl_cancel_timer(&ctx->recover_timer, &ctx->recover_generation);
            return MOS_EVT_OK;

        case CAN_TPL_EVT_TX_KICK:
        {
            mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);
            /* bus-off 期间消费 kick，避免 tx_kick_pending 永久卡住。 */
            ctx->tx_kick_pending = false;
            mos_sched_unlock(lock);
            return MOS_EVT_OK;
        }

        case CAN_TPL_EVT_RECOVER:
            if(evt->arg != ctx->recover_generation)
            {
                return MOS_EVT_OK;
            }
            can_tpl_hw_recover(ctx);
            MOS_TRAN(ao, CAN_TPL_S_ACTIVE);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_can_tpl_states[CAN_TPL_S_COUNT] = {
    [CAN_TPL_S_TOP]    = MOS_STATE(MOS_STATE_NONE, can_tpl_top),
    [CAN_TPL_S_ACTIVE] = MOS_STATE(CAN_TPL_S_TOP, can_tpl_active),
    [CAN_TPL_S_BUS_OFF]= MOS_STATE(CAN_TPL_S_TOP, can_tpl_bus_off)
};

/* 初始化收发队列与周期参数并注册 AO；AO 由 mos_start() 统一启动。 */
bool mos_can_service_template_init(mos_can_service_template_t *ctx,
                                   mos_evt_t *queue_storage, uint8_t qsize,
                                   uint8_t prio, uint32_t heartbeat_ms,
                                   uint32_t recover_ms,
                                   uint32_t tx_timeout_ms)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u ||
       tx_timeout_ms == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->heartbeat_ms = heartbeat_ms;
    ctx->recover_ms = recover_ms;
    ctx->tx_timeout_ms = tx_timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "can_tpl",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_can_tpl_states,
        .state_count = CAN_TPL_S_COUNT,
        .initial = CAN_TPL_S_ACTIVE,
        .prio = prio
    });
}

/* 仅限任务上下文调用（内部以调度锁串行化发送队列，不能从 ISR 调用）。 */
bool mos_can_service_template_send(mos_can_service_template_t *ctx, const mos_can_tpl_frame_t *frame)
{
    mos_sched_status_t lock;

    if(ctx == NULL || frame == NULL || frame->dlc > 8u)
    {
        return false;
    }
    lock = mos_sched_lock(MOS_MAX_AO);
    if(!can_tpl_tx_push(ctx, frame))
    {
        mos_sched_unlock(lock);
        return false;
    }
    if(can_tpl_schedule_kick(ctx))
    {
        mos_sched_unlock(lock);
        return true;
    }

    ctx->tx_tail = (uint8_t)((ctx->tx_tail == 0u) ?
                             (CAN_TPL_TX_DEPTH - 1u) : (ctx->tx_tail - 1u));
    ctx->tx_count--;
    if(ctx->drop_count != UINT32_MAX)
    {
        ctx->drop_count++;
    }
    mos_sched_unlock(lock);
    return false;
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_can_service_template_rx_isr(mos_can_service_template_t *ctx, const mos_can_tpl_frame_t *frame)
{
    if(ctx == NULL || frame == NULL)
    {
        return false;
    }
    if(!can_tpl_rx_push(ctx, frame))
    {
        return mos_notify_isr_once(&ctx->ao, CAN_TPL_EVT_RX_OVERFLOW, 0u, NULL);
    }

    return mos_notify_isr_once(&ctx->ao, CAN_TPL_EVT_RX_READY, 0u, NULL);
}

bool mos_can_service_template_tx_done_isr(mos_can_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_isr(&ctx->ao, CAN_TPL_EVT_TX_DONE, ctx->tx_seq, NULL);
}

bool mos_can_service_template_tx_error_isr(mos_can_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_isr(&ctx->ao, CAN_TPL_EVT_TX_ERROR, ctx->tx_seq, NULL);
}

bool mos_can_service_template_bus_off_isr(mos_can_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_isr(&ctx->ao, CAN_TPL_EVT_BUS_OFF, 0u, NULL);
}
