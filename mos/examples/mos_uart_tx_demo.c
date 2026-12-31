/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * UART 发送服务示例
 *
 * 提供三种常见发送模式：
 * 1. send_copy(): 把数据复制进内部静态队列，调用方缓冲区可立即释放
 * 2. send_ref():  仅保存外部指针，零拷贝；调用方必须保证发送完成前数据有效
 * 3. send_line(): 在 copy 模式基础上自动追加 CRLF
 *
 * 驱动模型：
 * - AO 维护发送队列
 * - 硬件完成中断只投递 TX_DONE / TX_ERROR
 * - AO 决定何时启动下一帧
 */

enum {
    UART_TX_EVT_KICK = 1u,
    UART_TX_EVT_DONE,
    UART_TX_EVT_ERROR,
    UART_TX_EVT_TIMEOUT
};

enum {
    UART_TX_S_TOP = 0u,
    UART_TX_S_IDLE,
    UART_TX_S_BUSY,
    UART_TX_S_COUNT
};

#define UART_TX_QUEUE_DEPTH  4u
#define UART_TX_COPY_MAX     64u

typedef struct {
    uint8_t       used;      /* 非零表示槽已排队 */
    uint8_t       copy_mode; /* 非零表示使用槽内副本 */
    uint16_t      len;        /* 待发送字节数 */
    const uint8_t *ptr;       /* 借用源；释放槽前调用方须保持有效 */
    uint8_t       copy_buf[UART_TX_COPY_MAX]; /* copy_mode 的载荷 */
} mos_uart_tx_slot_t;

typedef struct {
    mos_ao_t           ao;
    mos_uart_tx_slot_t slots[UART_TX_QUEUE_DEPTH]; /* AO 管理的待发槽 */
    uint8_t            head;               /* 下一个消费槽；AO 写入 */
    uint8_t            tail;               /* 下一个生产槽；AO 写入 */
    uint8_t            count;              /* 当前排队槽数；AO 写入 */
    bool               kick_pending;      /* kick 已请求但尚未入队 */
    bool               tx_busy;           /* DMA/硬件发送进行中 */
    const uint8_t     *active_ptr;         /* 当前 DMA 源，完成前须有效 */
    uint16_t           active_len;         /* 当前发送长度，单位字节 */
    mos_timer_id_t     tx_timer;           /* 当前发送超时句柄 */
    uint32_t           tx_timeout_ms;      /* 单帧发送超时，单位毫秒 */
    volatile uint32_t  tx_seq;              /* 当前发送序号；ISR 读取 */
    uint32_t           tx_generation;       /* 区分已入队的旧超时事件 */
    uint32_t           sent_frames;        /* 成功帧数；AO 饱和累计 */
    uint32_t           sent_bytes;         /* 成功字节数；AO 饱和累计 */
    uint32_t           error_count;        /* 发送错误数；AO 饱和累计 */
    uint32_t           drop_count;         /* 队列满丢弃数；AO 饱和累计 */
    uint32_t           timeout_count;      /* 超时帧数；AO 饱和累计 */
    uint32_t           timer_fail_count;   /* 定时器装载失败数；AO 饱和累计 */
} mos_uart_tx_demo_t;

static void uart_tx_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

static void uart_tx_sat_add(uint32_t *value, uint32_t amount)
{
    if(value != NULL)
    {
        *value = (amount > UINT32_MAX - *value) ? UINT32_MAX : *value + amount;
    }
}

/* 启动一次硬件发送；示例中为空实现，实际工程对接 DMA/串口。 */
static void uart_tx_hw_start(const uint8_t *data, uint16_t len)
{
    (void)data;
    (void)len;
    /* 真正工程里这里可接 DMA 发送、FIFO 填充或非阻塞串口发送接口。 */
}

/* 中止当前硬件发送；示例中为空实现。 */
static void uart_tx_hw_abort(void)
{
}

/* 复制载荷入发送槽，调用方可在成功后立即复用原缓冲。 */
static bool uart_tx_slot_push_copy(mos_uart_tx_demo_t *ctx, const uint8_t *data, uint16_t len)
{
    mos_uart_tx_slot_t *slot;

    if(ctx == NULL || data == NULL || len == 0u || len > UART_TX_COPY_MAX || ctx->count >= UART_TX_QUEUE_DEPTH)
    {
        return false;
    }

    slot = &ctx->slots[ctx->tail];
    slot->used = 1u;
    slot->copy_mode = 1u;
    slot->len = len;
    memcpy(slot->copy_buf, data, len);
    slot->ptr = slot->copy_buf;
    ctx->tail = (uint8_t)((ctx->tail + 1u) % UART_TX_QUEUE_DEPTH);
    ctx->count++;
    return true;
}

/* 仅保存借用指针；调用方须保持 data 有效直到完成通知。 */
static bool uart_tx_slot_push_ref(mos_uart_tx_demo_t *ctx, const uint8_t *data, uint16_t len)
{
    mos_uart_tx_slot_t *slot;

    if(ctx == NULL || data == NULL || len == 0u || ctx->count >= UART_TX_QUEUE_DEPTH)
    {
        return false;
    }

    slot = &ctx->slots[ctx->tail];
    slot->used = 1u;
    slot->copy_mode = 0u;
    slot->len = len;
    slot->ptr = data;
    ctx->tail = (uint8_t)((ctx->tail + 1u) % UART_TX_QUEUE_DEPTH);
    ctx->count++;
    return true;
}

/* 查看队头但保留槽位，避免 DMA 期间后续入队覆盖活动缓冲。 */
static bool uart_tx_slot_peek(mos_uart_tx_demo_t *ctx, const uint8_t **ptr, uint16_t *len)
{
    mos_uart_tx_slot_t *slot;

    if(ctx == NULL || ptr == NULL || len == NULL || ctx->count == 0u)
    {
        return false;
    }

    slot = &ctx->slots[ctx->head];
    if(slot->used == 0u)
    {
        return false;
    }

    *ptr = slot->ptr;
    *len = slot->len;
    return true;
}

static void uart_tx_slot_release(mos_uart_tx_demo_t *ctx)
{
    mos_uart_tx_slot_t *slot;

    if(ctx == NULL || ctx->count == 0u)
    {
        return;
    }
    slot = &ctx->slots[ctx->head];
    slot->used = 0u;
    slot->copy_mode = 0u;
    slot->len = 0u;
    slot->ptr = NULL;
    ctx->head = (uint8_t)((ctx->head + 1u) % UART_TX_QUEUE_DEPTH);
    ctx->count--;
}

static void uart_tx_cancel_timeout(mos_uart_tx_demo_t *ctx)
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

static bool uart_tx_arm_timeout(mos_uart_tx_demo_t *ctx)
{
    if(ctx == NULL || ctx->tx_timeout_ms == 0u)
    {
        return false;
    }

    ctx->tx_generation++;
    ctx->tx_timer = mos_post_later(&ctx->ao, ctx->tx_timeout_ms,
                                   UART_TX_EVT_TIMEOUT, ctx->tx_generation, NULL);
    return ctx->tx_timer != 0u;
}

/* 合并重复的发送 kick，避免队列中积累多个等价通知。 */
static bool uart_tx_schedule_kick(mos_uart_tx_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    if(ctx->kick_pending || ctx->tx_busy)
    {
        return true;
    }

    ctx->kick_pending = true;
    if(!mos_post(&ctx->ao, UART_TX_EVT_KICK, 0u, NULL))
    {
        ctx->kick_pending = false;
        return false;
    }
    return true;
}

/* 外设空闲时启动队头，并保留源数据直到完成事件。 */
static bool uart_tx_start_next(mos_uart_tx_demo_t *ctx)
{
    const uint8_t *ptr;
    uint16_t len;

    if(ctx == NULL)
    {
        return false;
    }
    if(!uart_tx_slot_peek(ctx, &ptr, &len))
    {
        ctx->active_ptr = NULL;
        ctx->active_len = 0u;
        ctx->tx_busy = false;
        return false;
    }

    ctx->active_ptr = ptr;
    ctx->active_len = len;
    ctx->tx_busy = true;
    if(!uart_tx_arm_timeout(ctx))
    {
        uart_tx_sat_inc(&ctx->timer_fail_count);
        uart_tx_sat_inc(&ctx->error_count);
        ctx->tx_busy = false;
        ctx->active_ptr = NULL;
        ctx->active_len = 0u;
        uart_tx_slot_release(ctx);
        /* 丢弃本帧后继续推进队列，避免后续帧永久卡住。 */
        (void)uart_tx_schedule_kick(ctx);
        return false;
    }
    ctx->tx_seq++;
    uart_tx_hw_start(ptr, len);
    return true;
}

/* 顶层兜底状态：忽略全部事件，仅作状态树根父态（返回 MOS_EVT_IGNORED）。 */
static mos_evt_rc_t uart_tx_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 空闲态接收发送请求并选择复制或借用方式入队。 */
static mos_evt_rc_t uart_tx_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_uart_tx_demo_t *ctx = (mos_uart_tx_demo_t *)ao->user;

    switch(evt->sig)
    {
        case UART_TX_EVT_KICK:
            ctx->kick_pending = false;
            if(uart_tx_start_next(ctx))
            {
                MOS_TRAN(ao, UART_TX_S_BUSY);
            }
            return MOS_EVT_OK;

        case UART_TX_EVT_ERROR:
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 忙态处理发送完成/错误，释放队头后推进下一帧。 */
static mos_evt_rc_t uart_tx_busy(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_uart_tx_demo_t *ctx = (mos_uart_tx_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_EXIT:
        {
            (void)ao;
            uart_tx_hw_abort();
            return MOS_EVT_OK;
        }

        case UART_TX_EVT_DONE:
            if(!ctx->tx_busy || evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            uart_tx_cancel_timeout(ctx);
            uart_tx_slot_release(ctx);
            uart_tx_sat_inc(&ctx->sent_frames);
            uart_tx_sat_add(&ctx->sent_bytes, ctx->active_len);
            ctx->active_ptr = NULL;
            ctx->active_len = 0u;
            ctx->tx_busy = false;
            if(uart_tx_start_next(ctx))
            {
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, UART_TX_S_IDLE);

        case UART_TX_EVT_ERROR:
            if(!ctx->tx_busy || evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            uart_tx_hw_abort();
            uart_tx_cancel_timeout(ctx);
            uart_tx_slot_release(ctx);
            uart_tx_sat_inc(&ctx->error_count);
            ctx->active_ptr = NULL;
            ctx->active_len = 0u;
            ctx->tx_busy = false;
            if(uart_tx_start_next(ctx))
            {
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, UART_TX_S_IDLE);

        case UART_TX_EVT_TIMEOUT:
            if(!ctx->tx_busy || evt->arg != ctx->tx_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->tx_timer = 0u;
            uart_tx_hw_abort();
            uart_tx_cancel_timeout(ctx);
            uart_tx_sat_inc(&ctx->timeout_count);
            uart_tx_sat_inc(&ctx->error_count);
            uart_tx_slot_release(ctx);
            ctx->active_ptr = NULL;
            ctx->active_len = 0u;
            ctx->tx_busy = false;
            if(uart_tx_start_next(ctx))
            {
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, UART_TX_S_IDLE);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_uart_tx_states[UART_TX_S_COUNT] = {
    [UART_TX_S_TOP]  = MOS_STATE(MOS_STATE_NONE, uart_tx_top),
    [UART_TX_S_IDLE] = MOS_STATE(UART_TX_S_TOP, uart_tx_idle),
    [UART_TX_S_BUSY] = MOS_STATE(UART_TX_S_TOP, uart_tx_busy)
};

/* tx_timeout_ms 单位为毫秒，须覆盖最长帧的线速时间并留余量，避免有效发送误超时。 */
bool mos_uart_tx_demo_init(mos_uart_tx_demo_t *ctx, mos_evt_t *queue_storage,
                           uint8_t qsize, uint32_t tx_timeout_ms)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u || tx_timeout_ms == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->tx_timeout_ms = tx_timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "uart_tx",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_uart_tx_states,
        .state_count = UART_TX_S_COUNT,
        .initial = UART_TX_S_IDLE,
        .prio = 6u
    });
}

/* 复制数据入发送队列并触发发送；队列满返回 false。 */
bool mos_uart_tx_demo_send_copy(mos_uart_tx_demo_t *ctx, const uint8_t *data, uint16_t len)
{
    if(ctx == NULL || data == NULL || len == 0u)
    {
        return false;
    }

    if(!uart_tx_slot_push_copy(ctx, data, len))
    {
        uart_tx_sat_inc(&ctx->drop_count);
        return false;
    }

    if(!uart_tx_schedule_kick(ctx))
    {
        ctx->tail = (uint8_t)((ctx->tail + UART_TX_QUEUE_DEPTH - 1u) % UART_TX_QUEUE_DEPTH);
        ctx->slots[ctx->tail].used = 0u;
        ctx->slots[ctx->tail].copy_mode = 0u;
        ctx->slots[ctx->tail].len = 0u;
        ctx->slots[ctx->tail].ptr = NULL;
        ctx->count--;
        uart_tx_sat_inc(&ctx->drop_count);
        return false;
    }
    return true;
}

/* 以零拷贝引用入发送队列；调用方须保持数据有效至发送完成。 */
bool mos_uart_tx_demo_send_ref(mos_uart_tx_demo_t *ctx, const uint8_t *data, uint16_t len)
{
    if(ctx == NULL || data == NULL || len == 0u)
    {
        return false;
    }

    if(!uart_tx_slot_push_ref(ctx, data, len))
    {
        uart_tx_sat_inc(&ctx->drop_count);
        return false;
    }

    if(!uart_tx_schedule_kick(ctx))
    {
        ctx->tail = (uint8_t)((ctx->tail + UART_TX_QUEUE_DEPTH - 1u) % UART_TX_QUEUE_DEPTH);
        ctx->slots[ctx->tail].used = 0u;
        ctx->slots[ctx->tail].copy_mode = 0u;
        ctx->slots[ctx->tail].len = 0u;
        ctx->slots[ctx->tail].ptr = NULL;
        ctx->count--;
        uart_tx_sat_inc(&ctx->drop_count);
        return false;
    }
    return true;
}

/* 发送一行字符串，自动追加 CRLF。 */
bool mos_uart_tx_demo_send_line(mos_uart_tx_demo_t *ctx, const char *str)
{
    size_t wide_len;
    uint16_t len;
    uint8_t buf[UART_TX_COPY_MAX];

    if(ctx == NULL || str == NULL)
    {
        return false;
    }

    wide_len = strlen(str);
    if(wide_len > (size_t)(UINT16_MAX - 2u) ||
       wide_len + 2u > UART_TX_COPY_MAX)
    {
        uart_tx_sat_inc(&ctx->drop_count);
        return false;
    }

    len = (uint16_t)wide_len;
    memcpy(buf, str, len);
    buf[len++] = '\r';
    buf[len++] = '\n';
    return mos_uart_tx_demo_send_copy(ctx, buf, len);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_uart_tx_demo_complete_isr(mos_uart_tx_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, UART_TX_EVT_DONE, ctx->tx_seq, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_uart_tx_demo_error_isr(mos_uart_tx_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, UART_TX_EVT_ERROR, ctx->tx_seq, NULL);
}

/* 读取当前排队槽数。 */
uint8_t mos_uart_tx_demo_queue_count(const mos_uart_tx_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->count;
}

/* 查询是否正在发送。 */
bool mos_uart_tx_demo_busy(const mos_uart_tx_demo_t *ctx)
{
    return (ctx != NULL) && ctx->tx_busy;
}

/* 读取成功发送帧累计数。 */
uint32_t mos_uart_tx_demo_sent_frames(const mos_uart_tx_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->sent_frames;
}

/* 读取成功发送字节累计数。 */
uint32_t mos_uart_tx_demo_sent_bytes(const mos_uart_tx_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->sent_bytes;
}

/* 读取发送错误累计数。 */
uint32_t mos_uart_tx_demo_error_count(const mos_uart_tx_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->error_count;
}

/* 读取队列满丢弃累计数。 */
uint32_t mos_uart_tx_demo_drop_count(const mos_uart_tx_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->drop_count;
}
