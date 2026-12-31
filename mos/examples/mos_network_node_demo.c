/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "../mos.h"
#include <string.h>

/*
 * 网络节点示例
 *
 * 目标：
 * 1. 演示 OFFLINE/JOINING/CONNECTED/DEGRADED 这类链路状态的 HSM 组织方式。
 * 2. 演示 mos_defer()/mos_recall()：离线或降级时暂存发包请求，恢复后优先回放。
 * 3. 演示 INIT：JOIN_OK 进入 CONNECTED 后，自动下钻到 ONLINE。
 *
 * 指针所有权：
 * - NET_EVT_TX_REQ 会被浅拷贝到 AO 队列或 defer 队列。
 * - 因此 evt->ptr 指向的发送缓冲区必须在“真正发包完成前”保持有效。
 */

enum {
    NET_EVT_LINK_UP = 1,
    NET_EVT_LINK_DOWN,
    NET_EVT_JOIN_OK,
    NET_EVT_JOIN_FAIL,
    NET_EVT_RETRY_TIMEOUT,
    NET_EVT_TX_REQ,
    NET_EVT_TX_DONE,
    NET_EVT_HEARTBEAT_TIMEOUT,
    NET_EVT_HEARTBEAT_OK
};

typedef enum {
    NET_S_TOP = 0,
    NET_S_OFFLINE,
    NET_S_JOINING,
    NET_S_CONNECTED,
    NET_S_ONLINE,
    NET_S_DEGRADED,
    NET_S_COUNT
} net_state_id_t;

typedef struct {
    mos_ao_t       ao;
    mos_defer_t    tx_backlog;            /* 暂存发送背压期间的业务事件 */
    uint32_t       join_timeout_ms;        /* 入网超时，单位毫秒 */
    uint32_t       heartbeat_timeout_ms;   /* 心跳超时，单位毫秒 */
    uint8_t        tx_inflight;            /* 当前未完成发送数；AO 写入 */
    mos_timer_id_t join_timer;             /* 入网定时器句柄 */
    uint32_t       join_generation;        /* 区分重入网前已入队的失败事件 */
    mos_timer_id_t heartbeat_timer;        /* 心跳监视定时器句柄 */
    uint32_t       heartbeat_generation;   /* 区分重置前已入队的超时事件 */
    bool           heartbeat_keep_on_exit; /* 迁移时保留已预装的心跳定时器 */
    uint32_t       timer_fail_count;       /* 定时器装载失败数；AO 饱和累计 */
    uint32_t       backlog_drop_count;     /* 请求投递失败数；AO 饱和累计 */
} mos_network_node_t;

/* 触发一次入网流程；示例中为空实现，实际工程对接网络驱动。 */
static void network_hw_start_join(void)
{
    /* 示例桩函数：实际项目中这里应触发入网流程。 */
}

static void network_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

static void network_hw_abort_join(void)
{
}

static void network_hw_abort_all_sends(void)
{
}

/* 发送一帧数据到网络驱动；示例中为空实现。 */
static void network_hw_send_frame(const void *buf, uint32_t len)
{
    (void)buf;
    (void)len;
    /* 示例桩函数：实际项目中这里应把 buf/len 发给无线/网络驱动。 */
}

/* 装载心跳监视定时器。 */
static bool network_arm_heartbeat(mos_ao_t *ao, mos_network_node_t *ctx)
{
    if(ctx->heartbeat_timer != 0u)
    {
        (void)mos_time_cancel(ctx->heartbeat_timer);
        ctx->heartbeat_timer = 0u;
    }
    ctx->heartbeat_generation++;
    ctx->heartbeat_timer = mos_post_later(ao, ctx->heartbeat_timeout_ms,
                                          NET_EVT_HEARTBEAT_TIMEOUT,
                                          ctx->heartbeat_generation, NULL);
    if(ctx->heartbeat_timer == 0u)
    {
        network_sat_inc(&ctx->timer_fail_count);
        return false;
    }
    return true;
}

/* 取消指定定时器并清空句柄。 */
static void network_cancel_timer(mos_timer_id_t *timer_id)
{
    if(timer_id != NULL && *timer_id != 0u)
    {
        (void)mos_time_cancel(*timer_id);
        *timer_id = 0u;
    }
}

static void network_cancel_heartbeat(mos_network_node_t *ctx)
{
    if(ctx != NULL)
    {
        ctx->heartbeat_generation++;
        network_cancel_timer(&ctx->heartbeat_timer);
    }
}

/* OFFLINE：链路不可用，所有发包请求统一 defer。 */
static mos_evt_rc_t network_offline(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_network_node_t *ctx = (mos_network_node_t *)ao->user;

    switch(evt->sig)
    {
        case NET_EVT_LINK_UP:
        case NET_EVT_RETRY_TIMEOUT:
            ctx->join_generation++;
            ctx->join_timer = mos_post_later(ao, ctx->join_timeout_ms,
                                             NET_EVT_JOIN_FAIL, ctx->join_generation, NULL);
            if(ctx->join_timer == 0u)
            {
                network_sat_inc(&ctx->timer_fail_count);
                network_hw_abort_join();
                return MOS_EVT_OK;
            }
            network_hw_start_join();
            MOS_TRAN(ao, NET_S_JOINING);

        case NET_EVT_TX_REQ:
            if(mos_defer(ao, &ctx->tx_backlog, evt))
            {
                return MOS_EVT_OK;
            }
            network_sat_inc(&ctx->backlog_drop_count);
            return MOS_EVT_IGNORED;

        default:
            return MOS_EVT_SUPER;
    }
}

/* JOINING：等待入网结果；此时业务发包请求继续 defer。 */
static mos_evt_rc_t network_joining(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_network_node_t *ctx = (mos_network_node_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_EXIT:
        {
            mos_network_node_t *ctx = (mos_network_node_t *)ao->user;

            ctx->join_generation++;
            network_cancel_timer(&ctx->join_timer);
            return MOS_EVT_OK;
        }

        case NET_EVT_JOIN_OK:
            if(mos_defer_count(&ctx->tx_backlog) != 0u)
            {
                (void)mos_recall(ao, &ctx->tx_backlog);
            }
            MOS_TRAN(ao, NET_S_CONNECTED);

        case NET_EVT_JOIN_FAIL:
            if(evt->arg != ctx->join_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->join_timer = 0u;
            network_hw_abort_join();
            MOS_TRAN(ao, NET_S_OFFLINE);

        case NET_EVT_LINK_DOWN:
            network_hw_abort_join();
            MOS_TRAN(ao, NET_S_OFFLINE);

        case NET_EVT_TX_REQ:
            if(mos_defer(ao, &ctx->tx_backlog, evt))
            {
                return MOS_EVT_OK;
            }
            network_sat_inc(&ctx->backlog_drop_count);
            return MOS_EVT_IGNORED;

        default:
            return MOS_EVT_SUPER;
    }
}

/* CONNECTED：在线类状态的父状态，统一处理掉线。 */
static mos_evt_rc_t network_connected(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_network_node_t *ctx = (mos_network_node_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_INIT:
        {
            if(!network_arm_heartbeat(ao, (mos_network_node_t *)ao->user))
            {
                MOS_TRAN(ao, NET_S_OFFLINE);
            }
            MOS_TRAN(ao, NET_S_ONLINE);
        }

        case NET_EVT_LINK_DOWN:
            if(ctx->tx_inflight != 0u)
            {
                network_hw_abort_all_sends();
                ctx->tx_inflight = 0u;
            }
            MOS_TRAN(ao, NET_S_OFFLINE);

        default:
            return MOS_EVT_SUPER;
    }
}

/* ONLINE：直接收发请求；一旦发包完成，继续回放 backlog。 */
static mos_evt_rc_t network_online(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_network_node_t *ctx = (mos_network_node_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_EXIT:
        {
            mos_network_node_t *ctx = (mos_network_node_t *)ao->user;

            if(ctx->heartbeat_keep_on_exit)
            {
                ctx->heartbeat_keep_on_exit = false;
            }
            else
            {
                network_cancel_heartbeat(ctx);
            }
            return MOS_EVT_OK;
        }

        case NET_EVT_TX_REQ:
            if(mos_post_later(ao, 1u, NET_EVT_TX_DONE, evt->arg, evt->ptr) == 0u)
            {
                network_sat_inc(&ctx->timer_fail_count);
                (void)mos_defer(ao, &ctx->tx_backlog, evt);
                MOS_TRAN(ao, NET_S_OFFLINE);
            }
            network_hw_send_frame(evt->ptr, evt->arg);
            if(ctx->tx_inflight != UINT8_MAX)
            {
                ctx->tx_inflight++;
            }
            return MOS_EVT_OK;

        case NET_EVT_TX_DONE:
            if(ctx->tx_inflight != 0u)
            {
                ctx->tx_inflight--;
            }
            if(mos_defer_count(&ctx->tx_backlog) != 0u)
            {
                (void)mos_recall(ao, &ctx->tx_backlog);
            }
            if(!network_arm_heartbeat(ao, ctx))
            {
                MOS_TRAN(ao, NET_S_OFFLINE);
            }
            return MOS_EVT_OK;

        case NET_EVT_HEARTBEAT_TIMEOUT:
            if(evt->arg != ctx->heartbeat_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->heartbeat_timer = 0u;
            if(!network_arm_heartbeat(ao, ctx))
            {
                if(ctx->tx_inflight != 0u)
                {
                    network_hw_abort_all_sends();
                    ctx->tx_inflight = 0u;
                }
                MOS_TRAN(ao, NET_S_OFFLINE);
            }
            if(ctx->tx_inflight != 0u)
            {
                network_hw_abort_all_sends();
                ctx->tx_inflight = 0u;
            }
            ctx->heartbeat_keep_on_exit = true;
            MOS_TRAN(ao, NET_S_DEGRADED);

        case NET_EVT_HEARTBEAT_OK:
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* DEGRADED：链路还没彻底断，但不再接受新业务包，统一 defer。 */
static mos_evt_rc_t network_degraded(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_network_node_t *ctx = (mos_network_node_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_EXIT:
        {
            mos_network_node_t *ctx = (mos_network_node_t *)ao->user;

            if(ctx->heartbeat_keep_on_exit)
            {
                ctx->heartbeat_keep_on_exit = false;
            }
            else
            {
                network_cancel_heartbeat(ctx);
            }
            return MOS_EVT_OK;
        }

        case NET_EVT_HEARTBEAT_OK:
            if(!network_arm_heartbeat(ao, ctx))
            {
                MOS_TRAN(ao, NET_S_OFFLINE);
            }
            if(mos_defer_count(&ctx->tx_backlog) != 0u)
            {
                (void)mos_recall(ao, &ctx->tx_backlog);
            }
            ctx->heartbeat_keep_on_exit = true;
            MOS_TRAN(ao, NET_S_ONLINE);

        case NET_EVT_HEARTBEAT_TIMEOUT:
            if(evt->arg != ctx->heartbeat_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->heartbeat_timer = 0u;
            if(ctx->tx_inflight != 0u)
            {
                network_hw_abort_all_sends();
                ctx->tx_inflight = 0u;
            }
            MOS_TRAN(ao, NET_S_OFFLINE);

        case NET_EVT_TX_REQ:
            if(mos_defer(ao, &ctx->tx_backlog, evt))
            {
                return MOS_EVT_OK;
            }
            network_sat_inc(&ctx->backlog_drop_count);
            return MOS_EVT_IGNORED;

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_network_states[NET_S_COUNT] = {
    [NET_S_TOP] = MOS_STATE(MOS_STATE_NONE, network_offline),
    [NET_S_OFFLINE] = MOS_STATE(NET_S_TOP, network_offline),
    [NET_S_JOINING] = MOS_STATE(NET_S_TOP, network_joining),
    [NET_S_CONNECTED] = MOS_STATE(NET_S_TOP, network_connected),
    [NET_S_ONLINE] = MOS_STATE(NET_S_CONNECTED, network_online),
    [NET_S_DEGRADED] = MOS_STATE(NET_S_CONNECTED, network_degraded)
};

/* 初始化并注册网络节点 AO；仅注册不启动，由 mos_start 启动运行。 */
bool mos_network_node_init(mos_network_node_t *ctx,
                           mos_evt_t *queue_storage, uint8_t qsize,
                           mos_evt_t *defer_storage, uint8_t defer_qsize)
{
    if(ctx == NULL)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    if(queue_storage == NULL || qsize == 0u ||
       defer_storage == NULL || defer_qsize == 0u)
    {
        return false;
    }

    if(!mos_defer_init(&ctx->tx_backlog, defer_storage, defer_qsize))
    {
        return false;
    }

    ctx->join_timeout_ms = 3000u;
    ctx->heartbeat_timeout_ms = 5000u;
    ctx->tx_inflight = 0u;
    ctx->join_timer = 0u;
    ctx->heartbeat_timer = 0u;

    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "net_node",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_network_states,
        .state_count = NET_S_COUNT,
        .initial = NET_S_OFFLINE,
        .prio = 7u
    });
}

/* 向节点 AO 投递链路 up/down 事件。 */
bool mos_network_post_link(mos_network_node_t *ctx, bool up)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, up ? NET_EVT_LINK_UP : NET_EVT_LINK_DOWN, 0u, NULL);
}

/* 向节点 AO 投递入网成功/失败结果。 */
bool mos_network_post_join_result(mos_network_node_t *ctx, bool ok)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, ok ? NET_EVT_JOIN_OK : NET_EVT_JOIN_FAIL,
                    ok ? 0u : ctx->join_generation, NULL);
}

/* send 返回 true 只表示请求进入 AO 队列；离线 defer 队列仍可能满并丢弃请求。
 * - ptr/arg 会被浅拷贝进事件队列，可能进一步进入 defer 队列
 * - 因此发送缓存必须至少活到 ONLINE 状态真正把它发出去为止
 */
bool mos_network_send(mos_network_node_t *ctx, void *ptr, uint32_t len)
{
    if(ctx == NULL)
    {
        return false;
    }

    if(!mos_post(&ctx->ao, NET_EVT_TX_REQ, len, ptr))
    {
        network_sat_inc(&ctx->backlog_drop_count);
        return false;
    }
    return true;
}

/* 读取 defer 队列中暂存的发包请求数。 */
uint8_t mos_network_backlog_count(const mos_network_node_t *ctx)
{
    if(ctx == NULL)
    {
        return 0u;
    }

    return mos_defer_count(&ctx->tx_backlog);
}
