/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * UART DMA 收包示例
 *
 * 目标：
 * - ISR/DMA 侧只负责把收到的字节搬到静态环形缓冲区
 * - AO 侧负责把字节流拼成帧，并把完整帧交给上层
 * - 适合“大量串口数据 + 行协议/帧协议”的常见场景
 */

enum {
    UART_EVT_RX_CHUNK = 1u,
    UART_EVT_RX_TIMEOUT,
    UART_EVT_RX_OVERFLOW
};

enum {
    UART_S_TOP = 0u,
    UART_S_IDLE,
    UART_S_RUN,
    UART_S_COUNT
};

#define UART_FRAME_MAX 64u

static void uart_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

static void uart_sat_add(uint32_t *value, uint32_t amount)
{
    if(value != NULL)
    {
        *value = (amount > UINT32_MAX - *value) ? UINT32_MAX : *value + amount;
    }
}

static void uart_sat_add_volatile(volatile uint32_t *value, uint32_t amount)
{
    if(value != NULL)
    {
        *value = (amount > UINT32_MAX - *value) ? UINT32_MAX : *value + amount;
    }
}

typedef struct {
    uint8_t  data[UART_FRAME_MAX]; /* 完整帧字节 */
    uint8_t  len;                  /* 帧长度，单位字节 */
    uint32_t seq;                  /* 接收序号，回绕计数 */
} mos_uart_frame_t;

typedef struct {
    mos_ao_t   ao;
    uint8_t   *rx_buf;             /* DMA 环形缓冲区；调用方保持有效 */
    uint16_t   rx_size;            /* DMA 环容量，单位字节 */
    volatile uint16_t rx_head;
    volatile uint16_t rx_tail;
    uint8_t    frame_buf[UART_FRAME_MAX]; /* AO 组帧暂存区 */
    uint8_t    frame_len;          /* 当前暂存长度，单位字节 */
    bool       discard_line;       /* 超长或溢出后丢弃到行边界 */
    volatile bool rx_overflow_latched; /* ISR 溢出事件待 AO 收敛 */
    mos_uart_frame_t last_frame;   /* 最近完成帧副本 */
    bool       frame_ready;        /* 完整帧待业务消费；AO 写入 */
    uint32_t   lost_frames;        /* 丢失帧数；AO 饱和累计 */
    uint32_t   overflow_count;     /* 超长帧或环满次数；AO 饱和累计 */
    uint32_t   dropped_bytes;     /* 仅 AO 更新的解析丢弃数。 */
    volatile uint32_t isr_dropped_bytes; /* 仅 ISR 更新的接收溢出数。 */
} mos_uart_dma_demo_t;

/* ISR 单生产者提交 DMA 新字节；满时整段拒绝并累计丢弃量。 */
static bool uart_ring_push(mos_uart_dma_demo_t *ctx, const uint8_t *data, uint16_t len)
{
    uint16_t head;
    uint16_t used;
    uint16_t i;

    if(ctx == NULL || data == NULL || ctx->rx_buf == NULL || ctx->rx_size == 0u)
    {
        return false;
    }
    head = ctx->rx_head;
    used = (uint16_t)(head - ctx->rx_tail);
    if(used > ctx->rx_size || len > (uint16_t)(ctx->rx_size - used))
    {
        return false;
    }

    for(i = 0u; i < len; i++)
    {
        ctx->rx_buf[head & (uint16_t)(ctx->rx_size - 1u)] = data[i];
        head++;
    }
    ctx->rx_head = head;
    return true;
}

/* AO 单消费者取出一个字节；空环时不修改输出。 */
static bool uart_ring_pop(mos_uart_dma_demo_t *ctx, uint8_t *ch)
{
    uint16_t tail;

    if(ctx == NULL || ch == NULL || ctx->rx_buf == NULL)
    {
        return false;
    }

    tail = ctx->rx_tail;
    if(tail == ctx->rx_head)
    {
        return false;
    }
    *ch = ctx->rx_buf[tail & (uint16_t)(ctx->rx_size - 1u)];
    ctx->rx_tail = (uint16_t)(tail + 1u);
    return true;
}

/* 接收边界到达时发布当前帧副本；缓冲所有权转交业务侧直到消费。 */
static void uart_accept_line(mos_uart_dma_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    if(ctx->frame_len == 0u)
    {
        ctx->frame_len = 0u;
        return;
    }

    if(ctx->frame_ready)
    {
        uart_sat_inc(&ctx->lost_frames);
    }

    ctx->last_frame.len = ctx->frame_len;
    ctx->last_frame.seq++;
    memcpy(ctx->last_frame.data, ctx->frame_buf, ctx->frame_len);
    ctx->frame_ready = true;
    ctx->frame_len = 0u;
}

/* AO 限量排空 DMA 环并组帧，预算用尽时重新排队继续处理。 */
static void uart_drain_ring(mos_uart_dma_demo_t *ctx)
{
    uint8_t ch;

    if(ctx == NULL || ctx->rx_overflow_latched)
    {
        return;
    }

    while(uart_ring_pop(ctx, &ch))
    {
        if(ctx->discard_line)
        {
            if(ch == '\n')
            {
                ctx->discard_line = false;
            }
            else
            {
                uart_sat_inc(&ctx->dropped_bytes);
            }
            continue;
        }

        if(ch == '\r')
        {
            continue;
        }
        if(ch == '\n')
        {
            uart_accept_line(ctx);
            continue;
        }

        if(ctx->frame_len < UART_FRAME_MAX)
        {
            ctx->frame_buf[ctx->frame_len++] = ch;
        }
        else
        {
            uart_sat_add(&ctx->dropped_bytes, (uint32_t)ctx->frame_len + 1u);
            ctx->frame_len = 0u;
            ctx->discard_line = true;
            uart_sat_inc(&ctx->overflow_count);
        }
    }
}

static void uart_handle_overflow(mos_uart_dma_demo_t *ctx)
{
    mos_crit_token_t key;

    if(ctx == NULL || !ctx->rx_overflow_latched)
    {
        return;
    }

    key = mos_critical_enter_save();
    ctx->rx_tail = ctx->rx_head;
    ctx->rx_overflow_latched = false;
    mos_critical_exit_restore(key);
    uart_sat_add(&ctx->dropped_bytes, ctx->frame_len);
    ctx->frame_len = 0u;
    ctx->discard_line = true;
    uart_sat_inc(&ctx->overflow_count);
}

/* 顶层兜底状态：忽略全部事件，仅作状态树根父态（返回 MOS_EVT_IGNORED）。 */
static mos_evt_rc_t uart_top_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 空闲态：收到首块数据即排空组帧并转运行态；返回 mos_evt_rc_t 处理结果。 */
static mos_evt_rc_t uart_idle_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_uart_dma_demo_t *ctx = (mos_uart_dma_demo_t *)ao->user;

    switch(evt->sig)
    {
        case UART_EVT_RX_CHUNK:
            if(ctx->rx_overflow_latched)
            {
                uart_handle_overflow(ctx);
            }
            else
            {
                uart_drain_ring(ctx);
            }
            if((ctx->rx_tail != ctx->rx_head) ||
               (ctx->frame_len != 0u) || ctx->discard_line)
            {
                MOS_TRAN(ao, UART_S_RUN);
            }
            return MOS_EVT_OK;

        case UART_EVT_RX_OVERFLOW:
            if(ctx->rx_overflow_latched)
            {
                uart_handle_overflow(ctx);
                MOS_TRAN(ao, UART_S_RUN);
            }
            return MOS_EVT_OK;
        default:
            return MOS_EVT_SUPER;
    }
}

/* 活跃态处理 DMA 通知并推进组帧；解析始终在 AO 上下文执行。 */
static mos_evt_rc_t uart_run_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_uart_dma_demo_t *ctx = (mos_uart_dma_demo_t *)ao->user;

    switch(evt->sig)
    {
        case UART_EVT_RX_CHUNK:
            if(ctx->rx_overflow_latched)
            {
                uart_handle_overflow(ctx);
            }
            else
            {
                uart_drain_ring(ctx);
            }
            if((ctx->rx_tail == ctx->rx_head) &&
               (ctx->frame_len == 0u) && !ctx->discard_line)
            {
                MOS_TRAN(ao, UART_S_IDLE);
            }
            return MOS_EVT_OK;

        case UART_EVT_RX_TIMEOUT:
            if(ctx->discard_line)
            {
                return MOS_EVT_OK;
            }
            if(ctx->frame_len != 0u)
            {
                uart_sat_add(&ctx->dropped_bytes, ctx->frame_len);
                ctx->frame_len = 0u;
            }
            MOS_TRAN(ao, UART_S_IDLE);

        case UART_EVT_RX_OVERFLOW:
            if(ctx->rx_overflow_latched)
            {
                uart_handle_overflow(ctx);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_uart_states[UART_S_COUNT] = {
    [UART_S_TOP]  = MOS_STATE(MOS_STATE_NONE, uart_top_handler),
    [UART_S_IDLE] = MOS_STATE(UART_S_TOP, uart_idle_handler),
    [UART_S_RUN]  = MOS_STATE(UART_S_TOP, uart_run_handler)
};

/* 初始化并注册 UART DMA 接收 AO；仅注册不启动，由 mos_start 启动运行。 */
bool mos_uart_dma_demo_init(mos_uart_dma_demo_t *ctx, mos_evt_t *queue_storage,
                            uint8_t qsize, uint8_t *rx_storage, uint16_t rx_size)
{
    if(ctx == NULL || queue_storage == NULL || rx_storage == NULL || qsize == 0u ||
       rx_size == 0u || (rx_size & (uint16_t)(rx_size - 1u)) != 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->rx_buf = rx_storage;
    ctx->rx_size = rx_size;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "uart_dma",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_uart_states,
        .state_count = UART_S_COUNT,
        .initial = UART_S_IDLE,
        .prio = 7u
    });
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_uart_dma_demo_feed_isr(mos_uart_dma_demo_t *ctx, const uint8_t *data, uint16_t len)
{
    if(ctx == NULL || data == NULL || len == 0u)
    {
        return false;
    }

    if(ctx->rx_overflow_latched || !uart_ring_push(ctx, data, len))
    {
        uart_sat_add_volatile(&ctx->isr_dropped_bytes, len);
        ctx->rx_overflow_latched = true;
        return mos_notify_isr_once(&ctx->ao, UART_EVT_RX_OVERFLOW, len, NULL);
    }

    return mos_notify_isr_once(&ctx->ao, UART_EVT_RX_CHUNK, len, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_uart_dma_demo_gap_timeout_isr(mos_uart_dma_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, UART_EVT_RX_TIMEOUT, 0u, NULL);
}

/* 取走最近一帧并清除就绪标记；无帧返回 false。 */
bool mos_uart_dma_demo_take_frame(mos_uart_dma_demo_t *ctx, mos_uart_frame_t *out)
{
    if(ctx == NULL || out == NULL || !ctx->frame_ready)
    {
        return false;
    }

    *out = ctx->last_frame;
    ctx->frame_ready = false;
    return true;
}

/* 读取 AO 与 ISR 丢弃字节数之和（饱和）。 */
uint32_t mos_uart_dma_demo_drop_count(const mos_uart_dma_demo_t *ctx)
{
    uint32_t isr_dropped;
    uint32_t total;

    if(ctx == NULL)
    {
        return 0u;
    }
    total = ctx->dropped_bytes;
    isr_dropped = ctx->isr_dropped_bytes;
    return (isr_dropped > UINT32_MAX - total) ? UINT32_MAX : total + isr_dropped;
}

/* 读取因未及时取走而丢失的帧数。 */
uint32_t mos_uart_dma_demo_lost_frame_count(const mos_uart_dma_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->lost_frames;
}
