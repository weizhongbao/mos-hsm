/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * UART 普通 FIFO 接收示例
 *
 * 场景：
 * - 硬件没有 DMA，只有 RXNE/FIFO 非空中断
 * - ISR 每次把 1 字节或一批字节搬到软件环形缓冲区
 * - AO 负责统一排空软件 FIFO，并做行协议/帧协议解析
 *
 * 关键点：
 * - ISR 不做协议解析，只做搬运和“有数据了”通知
 * - 用 mos_notify_isr_once() 合并重复通知，避免“每个字节一个事件”
 */

enum {
    UART_FIFO_EVT_RX_READY = 1u,
    UART_FIFO_EVT_RX_TIMEOUT,
    UART_FIFO_EVT_RX_OVERFLOW
};

enum {
    UART_FIFO_S_TOP = 0u,
    UART_FIFO_S_IDLE,
    UART_FIFO_S_RUN,
    UART_FIFO_S_COUNT
};

#define UART_FIFO_LINE_MAX  64u

static void uart_fifo_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

static void uart_fifo_sat_add(uint32_t *value, uint32_t amount)
{
    if(value != NULL)
    {
        *value = (amount > UINT32_MAX - *value) ? UINT32_MAX : *value + amount;
    }
}

static void uart_fifo_sat_inc_volatile(volatile uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

static void uart_fifo_sat_add_volatile(volatile uint32_t *value, uint32_t amount)
{
    if(value != NULL)
    {
        *value = (amount > UINT32_MAX - *value) ? UINT32_MAX : *value + amount;
    }
}

typedef struct {
    uint8_t  data[UART_FIFO_LINE_MAX]; /* 完整行字节 */
    uint8_t  len;                       /* 行长度，单位字节 */
    uint32_t seq;                       /* 接收序号，回绕计数 */
} mos_uart_fifo_line_t;

typedef struct {
    mos_ao_t            ao;
    uint8_t            *fifo_buf;      /* 调用方提供的字节环缓冲 */
    uint16_t            fifo_size;     /* 环容量，单位字节 */
    volatile uint16_t   fifo_head; /* ISR 独占写入。 */
    volatile uint16_t   fifo_tail; /* AO 独占写入。 */
    uint8_t             line_buf[UART_FIFO_LINE_MAX]; /* AO 组行暂存区 */
    uint8_t             line_len;      /* 当前行长度，单位字节 */
    bool                discard_line;  /* 超长或溢出后丢弃到行边界 */
    volatile bool       overflow_latched; /* ISR 溢出事件待 AO 收敛 */
    mos_uart_fifo_line_t last_line;    /* 最近完成行副本 */
    bool                line_ready;    /* 完整行待消费；AO 写入 */
    uint32_t            dropped_bytes; /* AO 解析丢弃数，饱和累计 */
    volatile uint32_t   isr_dropped_bytes; /* ISR 溢出丢弃数，饱和累计 */
    uint32_t            overflow_count;/* 环满次数；AO 饱和累计 */
    uint32_t            lost_lines;    /* 丢失行数；AO 饱和累计 */
} mos_uart_fifo_demo_t;

/* ISR 单生产者写入 FIFO；满时拒绝字节并累计溢出统计。 */
static bool uart_fifo_push(mos_uart_fifo_demo_t *ctx, uint8_t ch)
{
    uint16_t head;

    if(ctx == NULL || ctx->fifo_buf == NULL || ctx->fifo_size == 0u)
    {
        return false;
    }
    head = ctx->fifo_head;
    if((uint16_t)(head - ctx->fifo_tail) >= ctx->fifo_size)
    {
        return false;
    }

    ctx->fifo_buf[head & (uint16_t)(ctx->fifo_size - 1u)] = ch;
    ctx->fifo_head = (uint16_t)(head + 1u);
    return true;
}

static bool uart_fifo_push_block(mos_uart_fifo_demo_t *ctx,
                                 const uint8_t *data, uint16_t len)
{
    uint16_t head;
    uint16_t used;
    uint16_t i;

    if(ctx == NULL || data == NULL || ctx->fifo_buf == NULL || ctx->fifo_size == 0u)
    {
        return false;
    }
    head = ctx->fifo_head;
    used = (uint16_t)(head - ctx->fifo_tail);
    if(used > ctx->fifo_size || len > (uint16_t)(ctx->fifo_size - used))
    {
        return false;
    }

    for(i = 0u; i < len; i++)
    {
        ctx->fifo_buf[(uint16_t)(head + i) & (uint16_t)(ctx->fifo_size - 1u)] = data[i];
    }
    ctx->fifo_head = (uint16_t)(head + len);
    return true;
}

/* AO 单消费者取出一个字节；空 FIFO 时不改输出。 */
static bool uart_fifo_pop(mos_uart_fifo_demo_t *ctx, uint8_t *ch)
{
    uint16_t tail;

    if(ctx == NULL || ch == NULL || ctx->fifo_buf == NULL)
    {
        return false;
    }

    tail = ctx->fifo_tail;
    if(tail == ctx->fifo_head)
    {
        return false;
    }
    *ch = ctx->fifo_buf[tail & (uint16_t)(ctx->fifo_size - 1u)];
    ctx->fifo_tail = (uint16_t)(tail + 1u);
    return true;
}

/* 线路边界到达时复制并发布一行，避免复用暂存区覆盖未消费数据。 */
static void uart_fifo_accept_line(mos_uart_fifo_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    if(ctx->line_len == 0u)
    {
        return;
    }

    if(ctx->line_ready)
    {
        uart_fifo_sat_inc(&ctx->lost_lines);
    }

    ctx->last_line.len = ctx->line_len;
    ctx->last_line.seq++;
    memcpy(ctx->last_line.data, ctx->line_buf, ctx->line_len);
    ctx->line_ready = true;
    ctx->line_len = 0u;
}

/* 丢弃当前未成行数据并累计丢弃字节数。 */
static void uart_fifo_drop_partial(mos_uart_fifo_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    uart_fifo_sat_add(&ctx->dropped_bytes, ctx->line_len);
    ctx->line_len = 0u;
}

/* AO 限量排空 FIFO 并组行；有剩余字节时再排队继续处理。 */
static void uart_fifo_drain(mos_uart_fifo_demo_t *ctx)
{
    uint8_t ch;

    if(ctx == NULL)
    {
        return;
    }

    while(uart_fifo_pop(ctx, &ch))
    {
        if(ctx->discard_line)
        {
            if(ch == '\n')
            {
                ctx->discard_line = false;
            }
            else
            {
                uart_fifo_sat_inc(&ctx->dropped_bytes);
            }
            continue;
        }

        if(ch == '\r')
        {
            continue;
        }

        if(ch == '\n')
        {
            uart_fifo_accept_line(ctx);
            continue;
        }

        if(ctx->line_len < UART_FIFO_LINE_MAX)
        {
            ctx->line_buf[ctx->line_len++] = ch;
        }
        else
        {
            uart_fifo_sat_add(&ctx->dropped_bytes,
                              (uint32_t)ctx->line_len + 1u);
            ctx->line_len = 0u;
            ctx->discard_line = true;
            uart_fifo_sat_inc(&ctx->overflow_count);
        }
    }
}

static void uart_fifo_handle_overflow(mos_uart_fifo_demo_t *ctx)
{
    mos_crit_token_t key;

    if(ctx == NULL || !ctx->overflow_latched)
    {
        return;
    }

    key = mos_critical_enter_save();
    ctx->fifo_tail = ctx->fifo_head;
    ctx->overflow_latched = false;
    mos_critical_exit_restore(key);

    uart_fifo_drop_partial(ctx);
    ctx->discard_line = true;
    uart_fifo_sat_inc(&ctx->overflow_count);
}

/* 顶层兜底状态：忽略全部事件，仅作状态树根父态（返回 MOS_EVT_IGNORED）。 */
static mos_evt_rc_t uart_fifo_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 空闲态接收通知并开始排空；不会在 ISR 中解析业务行。 */
static mos_evt_rc_t uart_fifo_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_uart_fifo_demo_t *ctx = (mos_uart_fifo_demo_t *)ao->user;

    switch(evt->sig)
    {
        case UART_FIFO_EVT_RX_READY:
            if(ctx->overflow_latched)
            {
                uart_fifo_handle_overflow(ctx);
            }
            else
            {
                uart_fifo_drain(ctx);
            }
            if((ctx->fifo_tail != ctx->fifo_head) ||
               (ctx->line_len != 0u) || ctx->discard_line)
            {
                MOS_TRAN(ao, UART_FIFO_S_RUN);
            }
            return MOS_EVT_OK;

        case UART_FIFO_EVT_RX_OVERFLOW:
            if(ctx->overflow_latched)
            {
                uart_fifo_handle_overflow(ctx);
                MOS_TRAN(ao, UART_FIFO_S_RUN);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 活跃态继续消费字节并发布完整行。 */
static mos_evt_rc_t uart_fifo_run(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_uart_fifo_demo_t *ctx = (mos_uart_fifo_demo_t *)ao->user;

    switch(evt->sig)
    {
        case UART_FIFO_EVT_RX_READY:
            if(ctx->overflow_latched)
            {
                uart_fifo_handle_overflow(ctx);
            }
            else
            {
                uart_fifo_drain(ctx);
            }
            if((ctx->fifo_tail == ctx->fifo_head) &&
               (ctx->line_len == 0u) && !ctx->discard_line)
            {
                MOS_TRAN(ao, UART_FIFO_S_IDLE);
            }
            return MOS_EVT_OK;

        case UART_FIFO_EVT_RX_TIMEOUT:
            if(ctx->discard_line)
            {
                return MOS_EVT_OK;
            }
            uart_fifo_drop_partial(ctx);
            MOS_TRAN(ao, UART_FIFO_S_IDLE);

        case UART_FIFO_EVT_RX_OVERFLOW:
            uart_fifo_handle_overflow(ctx);
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_uart_fifo_states[UART_FIFO_S_COUNT] = {
    [UART_FIFO_S_TOP]  = MOS_STATE(MOS_STATE_NONE, uart_fifo_top),
    [UART_FIFO_S_IDLE] = MOS_STATE(UART_FIFO_S_TOP, uart_fifo_idle),
    [UART_FIFO_S_RUN]  = MOS_STATE(UART_FIFO_S_TOP, uart_fifo_run)
};

/* ISR 上下文调用：合并投递“有数据”通知；外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()。 */
static bool uart_fifo_schedule_ready_isr(mos_uart_fifo_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_notify_isr_once(&ctx->ao, UART_FIFO_EVT_RX_READY, 0u, NULL);
}

/* 初始化并注册 UART FIFO 接收 AO；仅注册不启动，由 mos_start 启动运行。 */
bool mos_uart_fifo_demo_init(mos_uart_fifo_demo_t *ctx, mos_evt_t *queue_storage,
                             uint8_t qsize, uint8_t *fifo_storage, uint16_t fifo_size)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u || fifo_storage == NULL ||
       fifo_size == 0u || (fifo_size & (uint16_t)(fifo_size - 1u)) != 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->fifo_buf = fifo_storage;
    ctx->fifo_size = fifo_size;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "uart_fifo",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_uart_fifo_states,
        .state_count = UART_FIFO_S_COUNT,
        .initial = UART_FIFO_S_IDLE,
        .prio = 7u
    });
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_uart_fifo_demo_feed_byte_isr(mos_uart_fifo_demo_t *ctx, uint8_t ch)
{
    if(ctx == NULL)
    {
        return false;
    }

    if(ctx->overflow_latched || !uart_fifo_push(ctx, ch))
    {
        uart_fifo_sat_inc_volatile(&ctx->isr_dropped_bytes);
        ctx->overflow_latched = true;
        return mos_notify_isr_once(&ctx->ao, UART_FIFO_EVT_RX_OVERFLOW, 1u, NULL);
    }

    return uart_fifo_schedule_ready_isr(ctx);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_uart_fifo_demo_feed_block_isr(mos_uart_fifo_demo_t *ctx, const uint8_t *data, uint16_t len)
{
    if(ctx == NULL || data == NULL || len == 0u)
    {
        return false;
    }

    if(ctx->overflow_latched || !uart_fifo_push_block(ctx, data, len))
    {
        uart_fifo_sat_add_volatile(&ctx->isr_dropped_bytes, len);
        ctx->overflow_latched = true;
        return mos_notify_isr_once(&ctx->ao, UART_FIFO_EVT_RX_OVERFLOW, len, NULL);
    }

    return uart_fifo_schedule_ready_isr(ctx);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_uart_fifo_demo_gap_timeout_isr(mos_uart_fifo_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, UART_FIFO_EVT_RX_TIMEOUT, 0u, NULL);
}

/* 取走最近一行并清除就绪标记；无行返回 false。 */
bool mos_uart_fifo_demo_take_line(mos_uart_fifo_demo_t *ctx, mos_uart_fifo_line_t *out)
{
    if(ctx == NULL || out == NULL || !ctx->line_ready)
    {
        return false;
    }

    *out = ctx->last_line;
    ctx->line_ready = false;
    return true;
}

/* 读取 AO 与 ISR 丢弃字节数之和（饱和）。 */
uint32_t mos_uart_fifo_demo_drop_count(const mos_uart_fifo_demo_t *ctx)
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

/* 读取 FIFO 溢出累计次数。 */
uint32_t mos_uart_fifo_demo_overflow_count(const mos_uart_fifo_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->overflow_count;
}

/* 读取因未及时取走而丢失的行数。 */
uint32_t mos_uart_fifo_demo_lost_line_count(const mos_uart_fifo_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->lost_lines;
}
