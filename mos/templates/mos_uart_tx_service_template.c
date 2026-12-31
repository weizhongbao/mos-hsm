/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_uart_tx_service_template.h"
#include "../../mos_common/mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * UART 发送服务模板
 *
 * 适用场景：
 * - 非阻塞串口发送
 * - DMA 发送完成回调
 * - 发送队列串行化
 */

enum {
    UART_TX_TPL_EVT_KICK = 1u,
    UART_TX_TPL_EVT_DONE,
    UART_TX_TPL_EVT_ERROR,
    UART_TX_TPL_EVT_TIMEOUT
};

enum {
    UART_TX_TPL_S_TOP = 0u,
    UART_TX_TPL_S_IDLE,
    UART_TX_TPL_S_BUSY,
    UART_TX_TPL_S_COUNT
};

/* 通过应用端口启动发送，避免模板绑定具体 UART/DMA 外设。 */
static void uart_tx_tpl_hw_start(mos_uart_tx_service_template_t *ctx,
                                 const uint8_t *data, uint16_t len)
{
    mos_uart_tx_service_template_port_start(ctx, data, len);
}

/* stop 返回后驱动不得上报该 TX DONE/ERROR，因为序号只过滤已排队事件。 */
static void uart_tx_tpl_hw_stop(mos_uart_tx_service_template_t *ctx)
{
    mos_uart_tx_service_template_port_stop(ctx);
}

static void uart_tx_tpl_cancel_timer(mos_uart_tx_service_template_t *ctx)
{
    ctx->tx_generation++;
    if(ctx->tx_timer != 0u)
    {
        (void)mos_time_cancel(ctx->tx_timer);
        ctx->tx_timer = 0u;
    }
}

static bool uart_tx_tpl_arm_timer(mos_ao_t *ao,
                                  mos_uart_tx_service_template_t *ctx)
{
    uart_tx_tpl_cancel_timer(ctx);
    ctx->tx_timer = mos_post_later(ao, ctx->tx_timeout_ms,
                                   UART_TX_TPL_EVT_TIMEOUT,
                                   ctx->tx_generation, NULL);
    return (ctx->tx_timer != 0u) ||
           mos_post(ao, UART_TX_TPL_EVT_TIMEOUT, ctx->tx_generation, NULL);
}

/* 复制载荷入待发槽；队满或长度超限时不改变队列。 */
static bool uart_tx_tpl_push_copy(mos_uart_tx_service_template_t *ctx, const uint8_t *data, uint16_t len)
{
    mos_uart_tx_tpl_slot_t *slot;

    if(ctx == NULL || data == NULL || len == 0u || len > UART_TX_TPL_COPY_MAX || ctx->count >= UART_TX_TPL_DEPTH)
    {
        return false;
    }

    slot = &ctx->slots[ctx->tail];
    slot->used = 1u;
    slot->len = len;
    memcpy(slot->copy_buf, data, len);
    slot->ptr = slot->copy_buf;
    ctx->tail = (uint8_t)((ctx->tail + 1u) % UART_TX_TPL_DEPTH);
    ctx->count++;
    return true;
}

/* 查看队头但保留槽位，避免 DMA 期间后续入队覆盖活动缓冲。 */
static bool uart_tx_tpl_peek(mos_uart_tx_service_template_t *ctx, const uint8_t **ptr, uint16_t *len)
{
    mos_uart_tx_tpl_slot_t *slot;

    if(ctx == NULL || ptr == NULL || len == NULL || ctx->count == 0u)
    {
        return false;
    }

    slot = &ctx->slots[ctx->head];
    *ptr = slot->ptr;
    *len = slot->len;
    return true;
}

static void uart_tx_tpl_release(mos_uart_tx_service_template_t *ctx)
{
    mos_uart_tx_tpl_slot_t *slot;

    if(ctx == NULL || ctx->count == 0u)
    {
        return;
    }

    slot = &ctx->slots[ctx->head];
    slot->used = 0u;
    slot->len = 0u;
    slot->ptr = NULL;
    ctx->head = (uint8_t)((ctx->head + 1u) % UART_TX_TPL_DEPTH);
    ctx->count--;
}

/* 确保最多一个 kick 待处理，避免发送完成路径重复触发。 */
static bool uart_tx_tpl_schedule_kick(mos_uart_tx_service_template_t *ctx)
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
    if(!mos_post(&ctx->ao, UART_TX_TPL_EVT_KICK, 0u, NULL))
    {
        ctx->kick_pending = false;
        return false;
    }
    return true;
}

/* 硬件空闲时启动队头并保持其借用数据有效到完成通知。 */
static bool uart_tx_tpl_start_next(mos_ao_t *ao,
                                   mos_uart_tx_service_template_t *ctx)
{
    const uint8_t *ptr;
    uint16_t len;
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
        if(!uart_tx_tpl_peek(ctx, &ptr, &len))
        {
            ctx->active_ptr = NULL;
            ctx->active_len = 0u;
            ctx->tx_busy = false;
            mos_sched_unlock(lock);
            return false;
        }
        ctx->active_ptr = ptr;
        ctx->active_len = len;
        ctx->tx_busy = true;
        mos_sched_unlock(lock);

        if(uart_tx_tpl_arm_timer(ao, ctx))
        {
            ctx->tx_seq++;
            MOS_COMMON_MEMORY_BARRIER();
            uart_tx_tpl_hw_start(ctx, ptr, len);
            return true;
        }
        lock = mos_sched_lock(MOS_MAX_AO);
        ctx->active_ptr = NULL;
        ctx->active_len = 0u;
        ctx->tx_busy = false;
        uart_tx_tpl_release(ctx);
        ctx->error_count++;
        mos_sched_unlock(lock);
    }
}

/* 顶层状态：公共父状态兜底，返回 mos_evt_rc_t，默认忽略未处理事件。 */
static mos_evt_rc_t uart_tx_tpl_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 空闲态接收发送请求，建立队列并启动硬件发送。 */
static mos_evt_rc_t uart_tx_tpl_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_uart_tx_service_template_t *ctx = (mos_uart_tx_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);
            ctx->kick_pending = false;
            if((ctx->count > 0u) && !ctx->tx_busy)
            {
                (void)uart_tx_tpl_schedule_kick(ctx);
            }
            mos_sched_unlock(lock);
            return MOS_EVT_OK;
        }

        case UART_TX_TPL_EVT_KICK:
        {
            mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);
            ctx->kick_pending = false;
            mos_sched_unlock(lock);
            if(uart_tx_tpl_start_next(ao, ctx))
            {
                MOS_TRAN(ao, UART_TX_TPL_S_BUSY);
            }
            return MOS_EVT_OK;
        }

        case UART_TX_TPL_EVT_ERROR:
            if(!ctx->tx_busy || evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            ctx->error_count++;
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 忙态处理完成/错误通知后释放当前槽并启动下一项。 */
static mos_evt_rc_t uart_tx_tpl_busy(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_uart_tx_service_template_t *ctx = (mos_uart_tx_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_EXIT:
        {
            mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);
            bool active = ctx->tx_busy;
            ctx->active_ptr = NULL;
            ctx->active_len = 0u;
            ctx->tx_busy = false;
            mos_sched_unlock(lock);
            if(active)
            {
                uart_tx_tpl_hw_stop(ctx);
                uart_tx_tpl_cancel_timer(ctx);
                ctx->tx_seq++;
                MOS_COMMON_MEMORY_BARRIER();
                lock = mos_sched_lock(MOS_MAX_AO);
                uart_tx_tpl_release(ctx);
                mos_sched_unlock(lock);
            }
            return MOS_EVT_OK;
        }

        case UART_TX_TPL_EVT_KICK:
        {
            mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);
            ctx->kick_pending = false;
            mos_sched_unlock(lock);
            return MOS_EVT_OK;
        }

        case UART_TX_TPL_EVT_DONE:
        {
            mos_sched_status_t lock;
            if(evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            uart_tx_tpl_cancel_timer(ctx);
            lock = mos_sched_lock(MOS_MAX_AO);
            uart_tx_tpl_release(ctx);
            ctx->sent_frames++;
            ctx->sent_bytes += ctx->active_len;
            ctx->active_ptr = NULL;
            ctx->active_len = 0u;
            ctx->tx_busy = false;
            mos_sched_unlock(lock);
            if(uart_tx_tpl_start_next(ao, ctx))
            {
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, UART_TX_TPL_S_IDLE);
        }

        case UART_TX_TPL_EVT_ERROR:
        {
            mos_sched_status_t lock;
            if(evt->arg != ctx->tx_seq)
            {
                return MOS_EVT_OK;
            }
            uart_tx_tpl_hw_stop(ctx);
            uart_tx_tpl_cancel_timer(ctx);
            lock = mos_sched_lock(MOS_MAX_AO);
            uart_tx_tpl_release(ctx);
            ctx->error_count++;
            ctx->active_ptr = NULL;
            ctx->active_len = 0u;
            ctx->tx_busy = false;
            mos_sched_unlock(lock);
            if(uart_tx_tpl_start_next(ao, ctx))
            {
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, UART_TX_TPL_S_IDLE);
        }

        case UART_TX_TPL_EVT_TIMEOUT:
        {
            mos_sched_status_t lock;
            if(evt->arg != ctx->tx_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->tx_timer = 0u;
            uart_tx_tpl_hw_stop(ctx);
            uart_tx_tpl_cancel_timer(ctx);
            lock = mos_sched_lock(MOS_MAX_AO);
            ctx->tx_timeout_count++;
            ctx->error_count++;
            uart_tx_tpl_release(ctx);
            ctx->active_ptr = NULL;
            ctx->active_len = 0u;
            ctx->tx_busy = false;
            mos_sched_unlock(lock);
            if(uart_tx_tpl_start_next(ao, ctx))
            {
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, UART_TX_TPL_S_IDLE);
        }

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_uart_tx_tpl_states[UART_TX_TPL_S_COUNT] = {
    [UART_TX_TPL_S_TOP]  = MOS_STATE(MOS_STATE_NONE, uart_tx_tpl_top),
    [UART_TX_TPL_S_IDLE] = MOS_STATE(UART_TX_TPL_S_TOP, uart_tx_tpl_idle),
    [UART_TX_TPL_S_BUSY] = MOS_STATE(UART_TX_TPL_S_TOP, uart_tx_tpl_busy)
};

/* 初始化发送槽队列并注册 AO；AO 由 mos_start() 统一启动。 */
bool mos_uart_tx_service_template_init(mos_uart_tx_service_template_t *ctx,
                                       mos_evt_t *queue_storage, uint8_t qsize,
                                       uint8_t prio, uint32_t tx_timeout_ms)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u ||
       tx_timeout_ms == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->tx_timeout_ms = tx_timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "uart_tx_tpl",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_uart_tx_tpl_states,
        .state_count = UART_TX_TPL_S_COUNT,
        .initial = UART_TX_TPL_S_IDLE,
        .prio = prio
    });
}

/* 仅限任务上下文调用（内部以调度锁串行化发送队列，不能从 ISR 调用）。 */
bool mos_uart_tx_service_template_send_copy(mos_uart_tx_service_template_t *ctx, const void *data, uint16_t len)
{
    mos_uart_tx_tpl_slot_t *slot;
    mos_sched_status_t lock;

    if(ctx == NULL)
    {
        return false;
    }
    lock = mos_sched_lock(MOS_MAX_AO);
    if(data == NULL || !uart_tx_tpl_push_copy(ctx, (const uint8_t *)data, len))
    {
        if(ctx->drop_count != UINT32_MAX)
        {
            ctx->drop_count++;
        }
        mos_sched_unlock(lock);
        return false;
    }
    if(!uart_tx_tpl_schedule_kick(ctx))
    {
        ctx->tail = (uint8_t)((ctx->tail + UART_TX_TPL_DEPTH - 1u) %
                              UART_TX_TPL_DEPTH);
        slot = &ctx->slots[ctx->tail];
        slot->used = 0u;
        slot->len = 0u;
        slot->ptr = NULL;
        ctx->count--;
        if(ctx->drop_count != UINT32_MAX)
        {
            ctx->drop_count++;
        }
        ctx->kick_pending = false;
        mos_sched_unlock(lock);
        return false;
    }
    mos_sched_unlock(lock);
    return true;
}

bool mos_uart_tx_service_template_tx_done_isr(mos_uart_tx_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_isr(&ctx->ao, UART_TX_TPL_EVT_DONE, ctx->tx_seq, NULL);
}

bool mos_uart_tx_service_template_tx_error_isr(mos_uart_tx_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_isr(&ctx->ao, UART_TX_TPL_EVT_ERROR, ctx->tx_seq, NULL);
}
