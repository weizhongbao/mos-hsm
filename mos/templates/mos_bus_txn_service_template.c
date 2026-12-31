/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_bus_txn_service_template.h"
#include "../../mos_common/mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * I2C/SPI 异步事务服务模板（纯请求驱动）
 *
 * 适用场景：传感器读、EEPROM、SPI Flash 等“提交一笔 → ISR 完成 → 取结果”。
 * 与 mos_i2c_async_demo 的区别：无自动周期 poll；若需要周期采样，由另一
 * 定时器 AO 到期后调用 submit_*（或 mos_post REQ）即可。
 *
 * 任务上下文 submit_xfer / submit_read / submit_write；队满返回 false。
 * ISR：done_isr / error_isr（外层须 mos_isr_enter/exit）。
 * submit/take_result 只由单一任务调用或由调用方串行化；
 *    它们与 AO 共享队列状态且不加锁，不能从 ISR 调用。
 *    结果是单一 mailbox；未取走的结果会被覆盖并计数，不排队。
 *
 * 队列：最多 BUS_TPL_QDEPTH 槽；submit 成功即预留槽位，直到该笔完成才释放。
 */

enum
{
    BUS_TPL_EVT_REQ = 1u,
    BUS_TPL_EVT_DONE,
    BUS_TPL_EVT_ERROR,
    BUS_TPL_EVT_TIMEOUT
};

enum
{
    BUS_TPL_S_TOP = 0u,
    BUS_TPL_S_IDLE,
    BUS_TPL_S_BUSY,
    BUS_TPL_S_COUNT
};

/* 通过应用端口启动事务，避免模板绑定具体 I2C/SPI 外设。 */
static void bus_tpl_hw_start(mos_bus_txn_service_template_t *ctx,
                             const mos_bus_txn_tpl_req_t *req)
{
    mos_bus_txn_service_template_port_start(ctx, req);
}

/* 中止返回后驱动不得上报该事务 DONE/ERROR，因为序号只过滤已排队事件。 */
static void bus_tpl_hw_abort(mos_bus_txn_service_template_t *ctx)
{
    mos_bus_txn_service_template_port_abort(ctx);
}

static void bus_tpl_sat_inc(uint32_t *c)
{
    if((c != NULL) && (*c != UINT32_MAX))
    {
        (*c)++;
    }
}

static void bus_tpl_cancel_timeout(mos_bus_txn_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }
    ctx->timeout_generation++;
    if(ctx->timeout_timer != 0u)
    {
        (void)mos_time_cancel(ctx->timeout_timer);
        ctx->timeout_timer = 0u;
    }
}

/* 装载事务超时；失败则 mos_post TIMEOUT，再失败则同步记错并返回 false。 */
static bool bus_tpl_arm_timeout(mos_ao_t *ao, mos_bus_txn_service_template_t *ctx)
{
    if((ao == NULL) || (ctx == NULL) || (ctx->timeout_ms == 0u))
    {
        return false;
    }

    /* 连续开下一笔时先撤旧句柄，避免占满定时器池。 */
    if(ctx->timeout_timer != 0u)
    {
        (void)mos_time_cancel(ctx->timeout_timer);
        ctx->timeout_timer = 0u;
    }
    ctx->timeout_generation++;
    ctx->timeout_timer = mos_post_later(ao, ctx->timeout_ms, BUS_TPL_EVT_TIMEOUT,
                                        ctx->timeout_generation, NULL);
    if(ctx->timeout_timer != 0u)
    {
        return true;
    }

    bus_tpl_sat_inc(&ctx->timer_fail_count);
    if(mos_post(ao, BUS_TPL_EVT_TIMEOUT, ctx->timeout_generation, NULL))
    {
        return true;
    }

    /* 无法事件化超时：同步失败，避免永久停在 BUSY。 */
    bus_tpl_sat_inc(&ctx->error_count);
    return false;
}

static void bus_tpl_publish_result(mos_bus_txn_service_template_t *ctx,
                                   uint8_t status)
{
    mos_sched_status_t lock;

    if(ctx == NULL)
    {
        return;
    }
    lock = mos_sched_lock(MOS_MAX_AO);
    if(ctx->response_ready)
    {
        bus_tpl_sat_inc(&ctx->result_overwrite_count);
    }
    ctx->result_status = status;
    if(ctx->active_valid)
    {
        ctx->result_len = ctx->slots[ctx->active].len;
        ctx->result_tag = ctx->slots[ctx->active].tag;
    }
    else
    {
        ctx->result_len = 0u;
        ctx->result_tag = 0u;
    }
    ctx->response_ready = true;
    mos_sched_unlock(lock);
}

static void bus_tpl_release_active(mos_bus_txn_service_template_t *ctx)
{
    mos_sched_status_t lock;

    if(ctx == NULL)
    {
        return;
    }
    lock = mos_sched_lock(MOS_MAX_AO);
    if(!ctx->active_valid)
    {
        mos_sched_unlock(lock);
        return;
    }
    ctx->slots[ctx->active].used = 0u;
    ctx->slots[ctx->active].tx = NULL;
    ctx->slots[ctx->active].rx = NULL;
    ctx->slots[ctx->active].len = 0u;
    ctx->slots[ctx->active].addr = 0u;
    ctx->slots[ctx->active].tag = 0u;
    ctx->head = (uint8_t)((ctx->active + 1u) % BUS_TPL_QDEPTH);
    if(ctx->count > 0u)
    {
        ctx->count--;
    }
    ctx->active_valid = false;
    mos_sched_unlock(lock);
}

static bool bus_tpl_peek_next(mos_bus_txn_service_template_t *ctx,
                              uint8_t *out_idx)
{
    if((ctx == NULL) || (out_idx == NULL) || (ctx->count == 0u))
    {
        return false;
    }
    *out_idx = ctx->head;
    return ctx->slots[ctx->head].used != 0u;
}

static bool bus_tpl_begin_active(mos_ao_t *ao, mos_bus_txn_service_template_t *ctx)
{
    uint8_t idx;
    mos_sched_status_t lock;

    for(;;)
    {
        lock = mos_sched_lock(MOS_MAX_AO);
        if(!bus_tpl_peek_next(ctx, &idx))
        {
            mos_sched_unlock(lock);
            return false;
        }
        ctx->active = idx;
        ctx->active_valid = true;
        mos_sched_unlock(lock);

        if(bus_tpl_arm_timeout(ao, ctx))
        {
            ctx->txn_seq++;
            MOS_COMMON_MEMORY_BARRIER();
            bus_tpl_hw_start(ctx, &ctx->slots[idx]);
            return true;
        }
        /* 定时器与兜底投递皆失败：同步记错、释放槽并继续排空后续队列，避免残留项永久搁浅。 */
        bus_tpl_publish_result(ctx, BUS_TPL_ST_ERROR);
        bus_tpl_release_active(ctx);
    }
}

static mos_evt_rc_t bus_tpl_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t bus_tpl_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_bus_txn_service_template_t *ctx =
        (mos_bus_txn_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case BUS_TPL_EVT_REQ:
            if(bus_tpl_begin_active(ao, ctx))
            {
                MOS_TRAN(ao, BUS_TPL_S_BUSY);
            }
            return MOS_EVT_OK;

        case BUS_TPL_EVT_DONE:
        case BUS_TPL_EVT_ERROR:
        case BUS_TPL_EVT_TIMEOUT:
            /* 空闲时迟到完成/超时：忽略。 */
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t bus_tpl_busy(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_bus_txn_service_template_t *ctx =
        (mos_bus_txn_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            /* begin_active 已在 IDLE→BUSY 前装载超时并启动硬件。 */
            return MOS_EVT_OK;

        case MOS_SIG_EXIT:
            bus_tpl_cancel_timeout(ctx);
            bus_tpl_hw_abort(ctx);
            bus_tpl_release_active(ctx);
            return MOS_EVT_OK;

        case BUS_TPL_EVT_DONE:
            if(evt->arg != ctx->txn_seq)
            {
                return MOS_EVT_OK;
            }
            bus_tpl_sat_inc(&ctx->ok_count);
            bus_tpl_publish_result(ctx, BUS_TPL_ST_OK);
            bus_tpl_release_active(ctx);
            if(bus_tpl_begin_active(ao, ctx))
            {
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, BUS_TPL_S_IDLE);

        case BUS_TPL_EVT_ERROR:
            if(evt->arg != ctx->txn_seq)
            {
                return MOS_EVT_OK;
            }
            bus_tpl_hw_abort(ctx);
            bus_tpl_sat_inc(&ctx->error_count);
            bus_tpl_publish_result(ctx, BUS_TPL_ST_ERROR);
            bus_tpl_release_active(ctx);
            if(bus_tpl_begin_active(ao, ctx))
            {
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, BUS_TPL_S_IDLE);

        case BUS_TPL_EVT_TIMEOUT:
            if(evt->arg != ctx->timeout_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->timeout_timer = 0u;
            bus_tpl_sat_inc(&ctx->timeout_count);
            bus_tpl_hw_abort(ctx);
            bus_tpl_publish_result(ctx, BUS_TPL_ST_TIMEOUT);
            bus_tpl_release_active(ctx);
            if(bus_tpl_begin_active(ao, ctx))
            {
                return MOS_EVT_OK;
            }
            MOS_TRAN(ao, BUS_TPL_S_IDLE);

        case BUS_TPL_EVT_REQ:
            /* 队内已有预留槽；BUSY 中仅确认 kick，不重复开事务。 */
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_bus_tpl_states[BUS_TPL_S_COUNT] = {
    [BUS_TPL_S_TOP] = MOS_STATE(MOS_STATE_NONE, bus_tpl_top),
    [BUS_TPL_S_IDLE] = MOS_STATE(BUS_TPL_S_TOP, bus_tpl_idle),
    [BUS_TPL_S_BUSY] = MOS_STATE(BUS_TPL_S_TOP, bus_tpl_busy)
};

bool mos_bus_txn_service_template_init(mos_bus_txn_service_template_t *ctx,
                                       mos_evt_t *queue_storage, uint8_t qsize,
                                       uint8_t prio, uint32_t timeout_ms)
{
    if((ctx == NULL) || (queue_storage == NULL) || (qsize == 0u) ||
       (timeout_ms == 0u))
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->timeout_ms = timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
                                     .name = "bus_txn_tpl",
                                     .user = ctx,
                                     .queue_buf = queue_storage,
                                     .queue_size = qsize,
                                     .states = g_bus_tpl_states,
                                     .state_count = BUS_TPL_S_COUNT,
                                     .initial = BUS_TPL_S_IDLE,
                                     .prio = prio});
}

static bool bus_tpl_submit(mos_bus_txn_service_template_t *ctx,
                           const uint8_t *tx, uint8_t *rx, uint16_t len,
                           uint16_t addr, uint32_t tag)
{
    mos_bus_txn_tpl_req_t *slot;
    mos_sched_status_t lock;

    if((ctx == NULL) || (len == 0u) || ((tx == NULL) && (rx == NULL)))
    {
        return false;
    }
    lock = mos_sched_lock(MOS_MAX_AO);
    if(ctx->count >= BUS_TPL_QDEPTH)
    {
        bus_tpl_sat_inc(&ctx->queue_drop_count);
        mos_sched_unlock(lock);
        return false;
    }

    slot = &ctx->slots[ctx->tail];
    if(slot->used != 0u)
    {
        bus_tpl_sat_inc(&ctx->queue_drop_count);
        mos_sched_unlock(lock);
        return false;
    }

    slot->tx = tx;
    slot->rx = rx;
    slot->len = len;
    slot->addr = addr;
    slot->tag = tag;
    slot->used = 1u;
    ctx->tail = (uint8_t)((ctx->tail + 1u) % BUS_TPL_QDEPTH);
    ctx->count++;

    if(!mos_post(&ctx->ao, BUS_TPL_EVT_REQ, 0u, NULL))
    {
        /* 投递失败：回滚预留，避免槽永久占用。 */
        ctx->tail = (uint8_t)((ctx->tail + BUS_TPL_QDEPTH - 1u) % BUS_TPL_QDEPTH);
        ctx->count--;
        slot->used = 0u;
        slot->tx = NULL;
        slot->rx = NULL;
        slot->len = 0u;
        slot->addr = 0u;
        slot->tag = 0u;
        bus_tpl_sat_inc(&ctx->queue_drop_count);
        mos_sched_unlock(lock);
        return false;
    }
    mos_sched_unlock(lock);
    return true;
}

/* submit_* 与 AO 共享队列且不加锁；只由单一任务调用或由调用方串行化，不能从 ISR 调用。 */
bool mos_bus_txn_service_template_submit_xfer(mos_bus_txn_service_template_t *ctx,
                                              const uint8_t *tx, uint8_t *rx,
                                              uint16_t len, uint16_t addr,
                                              uint32_t tag)
{
    return bus_tpl_submit(ctx, tx, rx, len, addr, tag);
}

bool mos_bus_txn_service_template_submit_read(mos_bus_txn_service_template_t *ctx,
                                              uint8_t *rx, uint16_t len,
                                              uint16_t addr, uint32_t tag)
{
    return bus_tpl_submit(ctx, NULL, rx, len, addr, tag);
}

bool mos_bus_txn_service_template_submit_write(
    mos_bus_txn_service_template_t *ctx, const uint8_t *tx, uint16_t len,
    uint16_t addr, uint32_t tag)
{
    return bus_tpl_submit(ctx, tx, NULL, len, addr, tag);
}

/* ISR：外层须 mos_isr_enter() / mos_isr_exit()。 */
bool mos_bus_txn_service_template_done_isr(mos_bus_txn_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_isr(&ctx->ao, BUS_TPL_EVT_DONE, ctx->txn_seq, NULL);
}

bool mos_bus_txn_service_template_error_isr(mos_bus_txn_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_isr(&ctx->ao, BUS_TPL_EVT_ERROR, ctx->txn_seq, NULL);
}

/* 只由单一任务调用或由调用方串行化；结果邮箱与 AO 共享且不加锁，不能从 ISR 调用。 */
bool mos_bus_txn_service_template_take_result(
    mos_bus_txn_service_template_t *ctx, uint8_t *status, uint16_t *len,
    uint32_t *tag)
{
    mos_sched_status_t lock;

    if((ctx == NULL) || (status == NULL) || (len == NULL) || (tag == NULL))
    {
        return false;
    }
    lock = mos_sched_lock(MOS_MAX_AO);
    if(!ctx->response_ready)
    {
        mos_sched_unlock(lock);
        return false;
    }
    *status = ctx->result_status;
    *len = ctx->result_len;
    *tag = ctx->result_tag;
    ctx->response_ready = false;
    mos_sched_unlock(lock);
    return true;
}
