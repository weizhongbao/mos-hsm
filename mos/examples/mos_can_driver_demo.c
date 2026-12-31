/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * CAN 节点驱动示例
 *
 * 演示重点：
 * - RX ISR 只把帧压到软件 FIFO，并发一个“有数据了”事件
 * - TX 使用软件发送队列，硬件完成中断只投递 TX_DONE/TX_ERROR
 * - 周期心跳
 * - BUS-OFF 后进入恢复状态，定时后重新上线
 */

enum {
    CAN_EVT_RX_READY = 1u,
    CAN_EVT_RX_OVERFLOW,
    CAN_EVT_TX_KICK,
    CAN_EVT_TX_DONE,
    CAN_EVT_TX_ERROR,
    CAN_EVT_TX_TIMEOUT,
    CAN_EVT_HEARTBEAT,
    CAN_EVT_BUS_OFF,
    CAN_EVT_RECOVER
};

enum {
    CAN_S_TOP = 0u,
    CAN_S_ACTIVE,
    CAN_S_BUS_OFF,
    CAN_S_COUNT
};

#define CAN_TX_DEPTH  8u
#define CAN_RX_DEPTH  8u

typedef struct {
    uint32_t id;      /* CAN 标识符 */
    uint8_t  dlc;     /* 有效载荷长度，单位字节，范围 0..8 */
    uint8_t  data[8]; /* 帧载荷；dlc 个有效字节 */
} mos_can_frame_t;

typedef struct {
    mos_ao_t        ao;
    mos_timer_id_t  heartbeat_timer;    /* 周期心跳定时器句柄 */
    mos_timer_id_t  recover_timer;      /* bus-off 恢复定时器句柄 */
    mos_timer_id_t  tx_timer;           /* 当前发送超时定时器句柄 */
    uint32_t        heartbeat_generation; /* 区分重启前已入队的心跳事件 */
    uint32_t        recover_generation;   /* 区分重启前已入队的恢复事件 */
    uint32_t        tx_generation;       /* 区分取消前已入队的发送超时事件 */
    uint16_t        node_id;            /* 本节点逻辑地址 */
    uint32_t        heartbeat_ms;       /* 心跳周期，单位毫秒 */
    uint32_t        recover_ms;         /* 恢复等待时间，单位毫秒 */
    uint32_t        tx_timeout_ms;      /* 单帧发送超时，单位毫秒 */
    uint32_t        timer_fail_count;   /* 定时器装载失败数；AO 饱和累计 */
    mos_can_frame_t tx_fifo[CAN_TX_DEPTH]; /* AO 写入的发送队列 */
    uint8_t         tx_head;            /* 发送队列消费槽位；AO 写入 */
    uint8_t         tx_tail;            /* 发送队列生产槽位；AO 写入 */
    uint8_t         tx_count;           /* 发送队列元素数；AO 写入 */
    mos_can_frame_t rx_fifo[CAN_RX_DEPTH]; /* ISR 生产、AO 消费的接收队列 */
    volatile uint16_t rx_head;
    volatile uint16_t rx_tail;
    bool            tx_busy;           /* 硬件发送进行中；AO 写入 */
    bool            tx_kick_pending;   /* 已请求发送但尚未排入事件 */
    mos_can_frame_t last_rx;           /* 最近接收帧副本；AO 写入 */
    uint32_t        sent_count;        /* 成功发送帧数；AO 饱和累计 */
    uint32_t        recv_count;        /* 接收帧数；AO 饱和累计 */
    uint32_t        tx_error_count;    /* 发送失败数；AO 饱和累计 */
    uint32_t        tx_timeout_count;  /* 发送超时数；AO 饱和累计 */
    uint32_t        drop_count;        /* 发送队列拒绝数；AO 饱和累计 */
    volatile uint32_t tx_seq;          /* 当前发送序号；ISR 读取 */
    uint32_t        rx_drop_count;     /* 接收队列满丢帧数；ISR 饱和累计 */
    uint32_t        bus_off_count;     /* bus-off 次数；AO 饱和累计 */
} mos_can_driver_demo_t;

static void can_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

/* 启动一帧 CAN 硬件发送；示例中为空实现，实际工程对接外设。 */
static void can_hw_send(const mos_can_frame_t *frame)
{
    (void)frame;
}

/* 中止当前 CAN 发送；示例中为空实现。 */
static void can_hw_abort(void)
{
}

/* 执行 bus-off 恢复流程；示例中为空实现。 */
static void can_hw_recover(void)
{
}

/* 将一帧压入 AO 发送队列；队列满时返回 false。 */
static bool can_tx_push(mos_can_driver_demo_t *ctx, const mos_can_frame_t *frame)
{
    if(ctx == NULL || frame == NULL || ctx->tx_count >= CAN_TX_DEPTH)
    {
        return false;
    }

    ctx->tx_fifo[ctx->tx_tail] = *frame;
    ctx->tx_tail = (uint8_t)((ctx->tx_tail + 1u) % CAN_TX_DEPTH);
    ctx->tx_count++;
    return true;
}

/* 从发送队列取出队头帧；空队列返回 false 且不改输出。 */
static bool can_tx_peek(mos_can_driver_demo_t *ctx, mos_can_frame_t *frame)
{
    if(ctx == NULL || frame == NULL || ctx->tx_count == 0u)
    {
        return false;
    }

    *frame = ctx->tx_fifo[ctx->tx_head];
    return true;
}

static void can_tx_release(mos_can_driver_demo_t *ctx)
{
    if(ctx != NULL && ctx->tx_count != 0u)
    {
        ctx->tx_head = (uint8_t)((ctx->tx_head + 1u) % CAN_TX_DEPTH);
        ctx->tx_count--;
    }
}

static void can_tx_rollback_last(mos_can_driver_demo_t *ctx)
{
    if(ctx == NULL || ctx->tx_count == 0u)
    {
        return;
    }
    ctx->tx_tail = (uint8_t)((ctx->tx_tail + CAN_TX_DEPTH - 1u) % CAN_TX_DEPTH);
    ctx->tx_count--;
}

/* ISR 单生产者写入 RX 环；满时拒绝新帧并累计丢弃数。 */
static bool can_rx_push(mos_can_driver_demo_t *ctx, const mos_can_frame_t *frame)
{
    uint16_t tail;

    if(ctx == NULL || frame == NULL)
    {
        return false;
    }

    tail = ctx->rx_tail;
    if((uint16_t)(tail - ctx->rx_head) >= CAN_RX_DEPTH)
    {
        return false;
    }
    ctx->rx_fifo[tail % CAN_RX_DEPTH] = *frame;
    ctx->rx_tail = (uint16_t)(tail + 1u);
    return true;
}

/* AO 单消费者取出一帧；空队列时不修改输出。 */
static bool can_rx_pop(mos_can_driver_demo_t *ctx, mos_can_frame_t *frame)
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
    *frame = ctx->rx_fifo[head % CAN_RX_DEPTH];
    ctx->rx_head = (uint16_t)(head + 1u);
    return true;
}

/* 装载心跳定时器；装载失败时饱和累计 timer_fail_count。 */
static bool can_arm_heartbeat(mos_can_driver_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    if(ctx->heartbeat_ms == 0u)
    {
        return true;
    }

    ctx->heartbeat_generation++;
    ctx->heartbeat_timer = mos_post_later(&ctx->ao, ctx->heartbeat_ms, CAN_EVT_HEARTBEAT,
                                          ctx->heartbeat_generation, NULL);
    if(ctx->heartbeat_timer == 0u)
    {
        can_sat_inc(&ctx->timer_fail_count);
        return false;
    }
    return true;
}

/* 取消心跳定时器并清空句柄。 */
static void can_cancel_heartbeat(mos_can_driver_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    ctx->heartbeat_generation++;
    if(ctx->heartbeat_timer == 0u)
    {
        return;
    }
    (void)mos_time_cancel(ctx->heartbeat_timer);
    ctx->heartbeat_timer = 0u;
}

/* 装载 bus-off 恢复定时器；装载失败时饱和累计 timer_fail_count。 */
static bool can_arm_recover(mos_can_driver_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    if(ctx->recover_ms == 0u)
    {
        return true;
    }

    ctx->recover_generation++;
    ctx->recover_timer = mos_post_later(&ctx->ao, ctx->recover_ms, CAN_EVT_RECOVER,
                                        ctx->recover_generation, NULL);
    if(ctx->recover_timer == 0u)
    {
        can_sat_inc(&ctx->timer_fail_count);
        return false;
    }
    return true;
}

static bool can_arm_tx_timeout(mos_can_driver_demo_t *ctx)
{
    if(ctx == NULL || ctx->tx_timeout_ms == 0u)
    {
        if(ctx != NULL)
        {
            can_sat_inc(&ctx->timer_fail_count);
        }
        return false;
    }
    ctx->tx_generation++;
    ctx->tx_timer = mos_post_later(&ctx->ao, ctx->tx_timeout_ms, CAN_EVT_TX_TIMEOUT,
                                   ctx->tx_generation, NULL);
    if(ctx->tx_timer == 0u)
    {
        can_sat_inc(&ctx->timer_fail_count);
        return false;
    }
    return true;
}

static void can_cancel_tx_timeout(mos_can_driver_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }
    ctx->tx_generation++;
    if(ctx->tx_timer != 0u)
    {
        (void)mos_time_cancel(ctx->tx_timer);
        ctx->tx_timer = 0u;
    }
}

/* 取消恢复定时器并清空句柄。 */
static void can_cancel_recover(mos_can_driver_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    ctx->recover_generation++;
    if(ctx->recover_timer == 0u)
    {
        return;
    }
    (void)mos_time_cancel(ctx->recover_timer);
    ctx->recover_timer = 0u;
}

/* 合并待处理的发送 kick，避免重复通知占满 AO 队列。 */
static bool can_schedule_tx_kick(mos_can_driver_demo_t *ctx)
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
    if(!mos_post(&ctx->ao, CAN_EVT_TX_KICK, 0u, NULL))
    {
        ctx->tx_kick_pending = false;
        return false;
    }
    return true;
}

/* 硬件空闲时启动发送队头，保证一次仅有一帧占用外设。 */
static bool can_start_next_tx(mos_can_driver_demo_t *ctx)
{
    mos_can_frame_t frame;

    if(ctx == NULL)
    {
        return false;
    }
    if(ctx->tx_count == 0u)
    {
        ctx->tx_busy = false;
        return false;
    }

    if(!can_arm_tx_timeout(ctx))
    {
        ctx->tx_busy = false;
        while(ctx->tx_count != 0u)
        {
            can_tx_release(ctx);
            can_sat_inc(&ctx->drop_count);
        }
        return false;
    }
    if(!can_tx_peek(ctx, &frame))
    {
        can_cancel_tx_timeout(ctx);
        ctx->tx_busy = false;
        return false;
    }
    ctx->tx_busy = true;
    ctx->tx_seq++;
    can_hw_send(&frame);
    return true;
}

/* 排空接收环，更新最近接收帧副本与接收计数。 */
static void can_drain_rx(mos_can_driver_demo_t *ctx)
{
    mos_can_frame_t frame;

    if(ctx == NULL)
    {
        return;
    }

        while(can_rx_pop(ctx, &frame))
        {
        ctx->last_rx = frame;
        can_sat_inc(&ctx->recv_count);
    }
}

/* 构造心跳帧并放入发送队列；失败由队列统计路径记录。 */
static void can_queue_heartbeat(mos_can_driver_demo_t *ctx)
{
    mos_can_frame_t hb;

    if(ctx == NULL)
    {
        return;
    }

    memset(&hb, 0, sizeof(hb));
    hb.id = 0x700u + ctx->node_id;
    hb.dlc = 1u;
    hb.data[0] = (uint8_t)(ctx->sent_count & 0xFFu);
    if(can_tx_push(ctx, &hb))
    {
        if(!can_schedule_tx_kick(ctx))
        {
            can_tx_rollback_last(ctx);
            can_sat_inc(&ctx->drop_count);
        }
    }
}

/* 顶层兜底状态：忽略全部事件，仅作状态树根父态（返回 MOS_EVT_IGNORED）。 */
static mos_evt_rc_t can_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 在线态串行处理收发、心跳和故障通知。 */
static mos_evt_rc_t can_active(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_can_driver_demo_t *ctx = (mos_can_driver_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            return MOS_EVT_OK;

        case MOS_SIG_EXIT:
        {
            can_cancel_heartbeat((mos_can_driver_demo_t *)ao->user);
            return MOS_EVT_OK;
        }

        case CAN_EVT_RX_READY:
            can_drain_rx(ctx);
            return MOS_EVT_OK;

        case CAN_EVT_RX_OVERFLOW:
            can_sat_inc(&ctx->rx_drop_count);
            return MOS_EVT_OK;

        case CAN_EVT_TX_KICK:
            ctx->tx_kick_pending = false;
            (void)can_start_next_tx(ctx);
            return MOS_EVT_OK;

        case CAN_EVT_TX_DONE:
            if(!ctx->tx_busy || evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            can_sat_inc(&ctx->sent_count);
            can_cancel_tx_timeout(ctx);
            can_tx_release(ctx);
            ctx->tx_busy = false;
            (void)can_start_next_tx(ctx);
            return MOS_EVT_OK;

        case CAN_EVT_TX_ERROR:
            if(!ctx->tx_busy || evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            can_hw_abort();
            can_cancel_tx_timeout(ctx);
            can_sat_inc(&ctx->tx_error_count);
            can_tx_release(ctx);
            ctx->tx_busy = false;
            (void)can_start_next_tx(ctx);
            return MOS_EVT_OK;

        case CAN_EVT_TX_TIMEOUT:
            if(!ctx->tx_busy || evt->arg != ctx->tx_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->tx_timer = 0u;
            can_hw_abort();
            can_cancel_tx_timeout(ctx);
            can_sat_inc(&ctx->tx_timeout_count);
            can_sat_inc(&ctx->tx_error_count);
            can_tx_release(ctx);
            ctx->tx_busy = false;
            (void)can_start_next_tx(ctx);
            return MOS_EVT_OK;

        case CAN_EVT_HEARTBEAT:
            if(evt->arg != ctx->heartbeat_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->heartbeat_timer = 0u;
            can_queue_heartbeat(ctx);
            if(!can_arm_heartbeat(ctx))
            {
                can_hw_abort();
                can_cancel_heartbeat(ctx);
                can_cancel_tx_timeout(ctx);
                if(ctx->tx_busy)
                {
                    can_tx_release(ctx);
                    can_sat_inc(&ctx->drop_count);
                }
                ctx->tx_busy = false;
                ctx->tx_kick_pending = false;
                can_sat_inc(&ctx->bus_off_count);
                MOS_TRAN(ao, CAN_S_BUS_OFF);
            }
            return MOS_EVT_OK;

        case CAN_EVT_BUS_OFF:
            can_hw_abort();
            can_sat_inc(&ctx->bus_off_count);
            can_cancel_heartbeat(ctx);
            can_cancel_tx_timeout(ctx);
            if(ctx->tx_busy)
            {
                can_tx_release(ctx);
                can_sat_inc(&ctx->drop_count);
            }
            ctx->tx_busy = false;
            ctx->tx_kick_pending = false;
            MOS_TRAN(ao, CAN_S_BUS_OFF);

        case MOS_SIG_INIT:
            if(!can_arm_heartbeat(ctx))
            {
                can_hw_abort();
                MOS_TRAN(ao, CAN_S_BUS_OFF);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* bus-off 时暂停发送并启动恢复等待，避免故障期间持续重试。 */
static mos_evt_rc_t can_bus_off(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_can_driver_demo_t *ctx = (mos_can_driver_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            ctx->tx_kick_pending = false;
            (void)can_arm_recover(ctx);
            return MOS_EVT_OK;

        case MOS_SIG_EXIT:
        {
            can_cancel_recover((mos_can_driver_demo_t *)ao->user);
            return MOS_EVT_OK;
        }

        case CAN_EVT_TX_KICK:
            /* bus-off 期间丢弃 kick，避免 pending 标志永久卡住。 */
            ctx->tx_kick_pending = false;
            return MOS_EVT_OK;

        case CAN_EVT_RECOVER:
            if(evt->arg != ctx->recover_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->recover_timer = 0u;
            if(!can_arm_heartbeat(ctx))
            {
                (void)can_arm_recover(ctx);
                return MOS_EVT_OK;
            }
            can_hw_recover();
            if(ctx->tx_count != 0u && !can_schedule_tx_kick(ctx))
            {
                can_hw_abort();
                can_cancel_heartbeat(ctx);
                while(ctx->tx_count != 0u)
                {
                    can_tx_release(ctx);
                    can_sat_inc(&ctx->drop_count);
                }
                (void)can_arm_recover(ctx);
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, CAN_S_ACTIVE);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_can_states[CAN_S_COUNT] = {
    [CAN_S_TOP]    = MOS_STATE(MOS_STATE_NONE, can_top),
    [CAN_S_ACTIVE] = MOS_STATE(CAN_S_TOP, can_active),
    [CAN_S_BUS_OFF]= MOS_STATE(CAN_S_TOP, can_bus_off)
};

/* tx_timeout_ms 单位为毫秒且必须非零，避免发送完成事件丢失后队列永久占用。 */
bool mos_can_driver_demo_init(mos_can_driver_demo_t *ctx, mos_evt_t *queue_storage,
                              uint8_t qsize, uint16_t node_id,
                              uint32_t heartbeat_ms, uint32_t recover_ms,
                              uint32_t tx_timeout_ms)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u || tx_timeout_ms == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->node_id = node_id;
    ctx->heartbeat_ms = heartbeat_ms;
    ctx->recover_ms = recover_ms;
    ctx->tx_timeout_ms = tx_timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "can_node",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_can_states,
        .state_count = CAN_S_COUNT,
        .initial = CAN_S_ACTIVE,
        .prio = 6u
    });
}

/* 排队一帧发送请求并触发发送 kick；队列满返回 false。 */
bool mos_can_driver_demo_send(mos_can_driver_demo_t *ctx, const mos_can_frame_t *frame)
{
    if(ctx == NULL || frame == NULL)
    {
        return false;
    }
    if(!can_tx_push(ctx, frame))
    {
        can_sat_inc(&ctx->drop_count);
        return false;
    }
    if(!can_schedule_tx_kick(ctx))
    {
        can_tx_rollback_last(ctx);
        can_sat_inc(&ctx->drop_count);
        return false;
    }
    return true;
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_can_driver_demo_rx_isr(mos_can_driver_demo_t *ctx, const mos_can_frame_t *frame)
{
    if(ctx == NULL || frame == NULL)
    {
        return false;
    }
    if(!can_rx_push(ctx, frame))
    {
        return mos_notify_isr_once(&ctx->ao, CAN_EVT_RX_OVERFLOW, 0u, NULL);
    }
    return mos_notify_isr_once(&ctx->ao, CAN_EVT_RX_READY, 0u, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_can_driver_demo_tx_done_isr(mos_can_driver_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, CAN_EVT_TX_DONE, ctx->tx_seq, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_can_driver_demo_tx_error_isr(mos_can_driver_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, CAN_EVT_TX_ERROR, ctx->tx_seq, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_can_driver_demo_bus_off_isr(mos_can_driver_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, CAN_EVT_BUS_OFF, 0u, NULL);
}

/* 复制最近一次接收帧到 out；参数为空时返回 false。 */
bool mos_can_driver_demo_last_rx(const mos_can_driver_demo_t *ctx, mos_can_frame_t *out)
{
    if(ctx == NULL || out == NULL)
    {
        return false;
    }

    *out = ctx->last_rx;
    return true;
}
