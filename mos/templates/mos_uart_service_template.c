/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_uart_service_template.h"
#include "../../mos_common/mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * UART 接收服务模板
 *
 * 适用场景：
 * - UART FIFO 接收
 * - UART DMA 环形接收
 * - 行协议、AT 协议、简单帧协议
 *
 * 设计规则：
 * - ISR 只写接收缓冲区并投递事件
 * - AO 负责排空缓冲区、拼帧、超时收敛和错误统计
 * - 这里的 frame_ready 只是最简模板；如果后续要广播大帧，建议改成 pool/ref
 */

enum {
    UART_TPL_EVT_RX_READY = 1u,
    UART_TPL_EVT_RX_TIMEOUT,
    UART_TPL_EVT_RX_OVERFLOW
};

enum {
    UART_TPL_S_TOP = 0u,
    UART_TPL_S_IDLE,
    UART_TPL_S_RUN,
    UART_TPL_S_COUNT
};

/* ISR 单生产者写入 RX 环；使用单调序号区分满与空。 */
static bool uart_tpl_ring_push(mos_uart_service_template_t *ctx, const uint8_t *data, uint16_t len)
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
        ctx->rx_buf[head % ctx->rx_size] = data[i];
        head++;
    }
    /* 数据全部写完后再发布 head，AO 不会看到半批数据。 */
    MOS_COMMON_MEMORY_BARRIER();
    ctx->rx_head = head;
    return true;
}

/* AO 单消费者取出一个字节；空队列时不改输出。 */
static bool uart_tpl_ring_pop(mos_uart_service_template_t *ctx, uint8_t *ch)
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
    MOS_COMMON_MEMORY_BARRIER();
    *ch = ctx->rx_buf[tail % ctx->rx_size];
    MOS_COMMON_MEMORY_BARRIER();
    ctx->rx_tail = (uint16_t)(tail + 1u);
    return true;
}

/* 将暂存字节收为完整帧存入 last_frame 并置就绪标记。 */
static void uart_tpl_handle_overflow(mos_uart_service_template_t *ctx);

static void uart_tpl_accept_frame(mos_uart_service_template_t *ctx)
{
    mos_sched_status_t lock;

    if(ctx == NULL || ctx->frame_len == 0u)
    {
        return;
    }

    lock = mos_sched_lock(MOS_MAX_AO);
    ctx->last_frame.seq++;
    ctx->last_frame.len = ctx->frame_len;
    memcpy(ctx->last_frame.data, ctx->frame_buf, ctx->frame_len);
    ctx->frame_ready = true;
    mos_sched_unlock(lock);
    ctx->frame_len = 0u;
}

/* 在 AO 上下文中排空 RX 环；若已锁存溢出则先复位环状态再丢弃残行。 */
static void uart_tpl_drain_ring(mos_uart_service_template_t *ctx)
{
    uint8_t ch;

    if(ctx == NULL)
    {
        return;
    }
    if(ctx->rx_overflow_latched)
    {
        uart_tpl_handle_overflow(ctx);
        return;
    }

    while(uart_tpl_ring_pop(ctx, &ch))
    {
        if(ctx->discard_line)
        {
            if(ch == '\n')
            {
                ctx->discard_line = false;
            }
            else
            {
                ctx->dropped_bytes++;
            }
            continue;
        }
        if(ch == '\r')
        {
            continue;
        }
        if(ch == '\n')
        {
            uart_tpl_accept_frame(ctx);
            continue;
        }

        if(ctx->frame_len < UART_TPL_FRAME_MAX)
        {
            ctx->frame_buf[ctx->frame_len++] = ch;
        }
        else
        {
            ctx->dropped_bytes += (uint32_t)ctx->frame_len + 1u;
            ctx->frame_len = 0u;
            ctx->discard_line = true;
        }
    }
}

static void uart_tpl_handle_overflow(mos_uart_service_template_t *ctx)
{
    mos_crit_token_t key;

    key = mos_critical_enter_save();
    if(!ctx->rx_overflow_latched)
    {
        mos_critical_exit_restore(key);
        return;
    }
    ctx->rx_tail = ctx->rx_head;
    ctx->rx_overflow_latched = false;
    ctx->frame_len = 0u;
    ctx->discard_line = true;
    ctx->overflow_count++;
    mos_critical_exit_restore(key);
}

/* 顶层状态：公共父状态兜底，返回 mos_evt_rc_t，默认忽略未处理事件。 */
static mos_evt_rc_t uart_tpl_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 空闲态取出并发布完整帧；未完成的字节保留在解析缓冲。 */
static mos_evt_rc_t uart_tpl_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_uart_service_template_t *ctx = (mos_uart_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case UART_TPL_EVT_RX_READY:
            uart_tpl_drain_ring(ctx);
            MOS_TRAN(ao, UART_TPL_S_RUN);

        case UART_TPL_EVT_RX_OVERFLOW:
            uart_tpl_handle_overflow(ctx);
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 活跃态消费 RX 通知并继续组帧，必要时重新排队处理剩余字节。 */
static mos_evt_rc_t uart_tpl_run(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_uart_service_template_t *ctx = (mos_uart_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case UART_TPL_EVT_RX_READY:
            uart_tpl_drain_ring(ctx);
            if((ctx->rx_tail == ctx->rx_head) && (ctx->frame_len == 0u))
            {
                MOS_TRAN(ao, UART_TPL_S_IDLE);
            }
            return MOS_EVT_OK;

        case UART_TPL_EVT_RX_TIMEOUT:
            uart_tpl_drain_ring(ctx);
            ctx->frame_len = 0u;
            ctx->discard_line = false;
            MOS_TRAN(ao, UART_TPL_S_IDLE);

        case UART_TPL_EVT_RX_OVERFLOW:
            uart_tpl_handle_overflow(ctx);
            MOS_TRAN(ao, UART_TPL_S_IDLE);

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_uart_tpl_states[UART_TPL_S_COUNT] = {
    [UART_TPL_S_TOP]  = MOS_STATE(MOS_STATE_NONE, uart_tpl_top),
    [UART_TPL_S_IDLE] = MOS_STATE(UART_TPL_S_TOP, uart_tpl_idle),
    [UART_TPL_S_RUN]  = MOS_STATE(UART_TPL_S_TOP, uart_tpl_run)
};

/* 绑定接收环存储并注册 AO；AO 由 mos_start() 统一启动。 */
bool mos_uart_service_template_init(mos_uart_service_template_t *ctx, mos_evt_t *queue_storage,
                                    uint8_t qsize, uint8_t prio,
                                    uint8_t *rx_storage, uint16_t rx_size)
{
    if(ctx == NULL || queue_storage == NULL || rx_storage == NULL ||
       qsize == 0u || rx_size == 0u ||
       (rx_size & (rx_size - 1u)) != 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->rx_buf = rx_storage;
    ctx->rx_size = rx_size;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "uart_tpl",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_uart_tpl_states,
        .state_count = UART_TPL_S_COUNT,
        .initial = UART_TPL_S_IDLE,
        .prio = prio
    });
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_uart_service_template_feed_isr(mos_uart_service_template_t *ctx, const uint8_t *data, uint16_t len)
{
    if(ctx == NULL || data == NULL || len == 0u)
    {
        return false;
    }
    if(ctx->rx_overflow_latched)
    {
        return mos_notify_isr_once(&ctx->ao, UART_TPL_EVT_RX_OVERFLOW, len, NULL);
    }
    if(!uart_tpl_ring_push(ctx, data, len))
    {
        ctx->rx_overflow_latched = true;
        return mos_notify_isr_once(&ctx->ao, UART_TPL_EVT_RX_OVERFLOW, len, NULL);
    }

    return mos_notify_isr_once(&ctx->ao, UART_TPL_EVT_RX_READY, len, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_uart_service_template_timeout_isr(mos_uart_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_notify_isr_once(&ctx->ao, UART_TPL_EVT_RX_TIMEOUT, 0u, NULL);
}

/* 取出最近完整帧并清就绪标记；无就绪帧时返回 false。 */
bool mos_uart_service_template_take_frame(mos_uart_service_template_t *ctx, mos_uart_tpl_frame_t *out)
{
    mos_sched_status_t lock;

    if(ctx == NULL || out == NULL)
    {
        return false;
    }

    lock = mos_sched_lock(MOS_MAX_AO);
    if(!ctx->frame_ready)
    {
        mos_sched_unlock(lock);
        return false;
    }
    *out = ctx->last_frame;
    ctx->frame_ready = false;
    mos_sched_unlock(lock);
    return true;
}
