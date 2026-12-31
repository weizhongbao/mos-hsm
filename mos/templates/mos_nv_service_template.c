/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_nv_service_template.h"
#include "../../mos_common/mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * NV 参数服务模板
 *
 * 适用场景：
 * - EEPROM 参数块
 * - Flash 配置页
 * - RAM shadow + 延迟合并写
 */

enum {
    NV_TPL_EVT_SET_DIRTY = 1u,
    NV_TPL_EVT_FLUSH_DELAY,
    NV_TPL_EVT_FORCE_FLUSH,
    NV_TPL_EVT_HW_DONE,
    NV_TPL_EVT_HW_FAIL,
    NV_TPL_EVT_COMMIT_TIMEOUT
};

enum {
    NV_TPL_S_TOP = 0u,
    NV_TPL_S_CLEAN,
    NV_TPL_S_DIRTY_WAIT,
    NV_TPL_S_COMMIT,
    NV_TPL_S_FAILED,
    NV_TPL_S_COUNT
};

/* 通过应用端口启动写入，避免模板绑定具体 EEPROM/Flash 外设。 */
static void nv_tpl_hw_begin_write(mos_nv_service_template_t *ctx,
                                  const uint8_t *data, uint16_t len)
{
    mos_nv_service_template_port_begin_write(ctx, data, len);
}

/* abort 返回后驱动不得上报该写入 DONE/FAIL，因为序号只过滤已排队事件。 */
static void nv_tpl_hw_abort_write(mos_nv_service_template_t *ctx)
{
    mos_nv_service_template_port_abort_write(ctx);
}

static void nv_tpl_cancel_commit(mos_nv_service_template_t *ctx)
{
    ctx->commit_generation++;
    if(ctx->commit_timer != 0u)
    {
        (void)mos_time_cancel(ctx->commit_timer);
        ctx->commit_timer = 0u;
    }
}

static bool nv_tpl_arm_commit(mos_ao_t *ao, mos_nv_service_template_t *ctx)
{
    nv_tpl_cancel_commit(ctx);
    ctx->commit_timer = mos_post_later(ao, ctx->commit_timeout_ms,
                                       NV_TPL_EVT_COMMIT_TIMEOUT,
                                       ctx->commit_generation, NULL);
    if(ctx->commit_timer != 0u)
    {
        return true;
    }
    if(ctx->timer_fail_count != UINT32_MAX)
    {
        ctx->timer_fail_count++;
    }
    return false;
}

static mos_evt_rc_t nv_tpl_enter_commit(mos_ao_t *ao,
                                        mos_nv_service_template_t *ctx)
{
    if(!nv_tpl_arm_commit(ao, ctx))
    {
        ctx->fail_count++;
        ctx->dirty = true;
        MOS_TRAN(ao, NV_TPL_S_FAILED);
    }
    ctx->timer_handoff = true;
    MOS_TRAN(ao, NV_TPL_S_COMMIT);
}

static mos_evt_rc_t nv_tpl_commit_fail(mos_ao_t *ao,
                                       mos_nv_service_template_t *ctx)
{
    ctx->fail_count++;
    ctx->dirty = true;
    if(ctx->retry_left > 0u)
    {
        ctx->retry_left--;
        return nv_tpl_enter_commit(ao, ctx);
    }
    MOS_TRAN(ao, NV_TPL_S_FAILED);
}

/* 取消或失效当前合并窗口；已经入队的旧事件由 generation 忽略。 */
static void nv_tpl_cancel_flush(mos_nv_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }
    ctx->flush_generation++;
    if(ctx->flush_timer != 0u)
    {
        (void)mos_time_cancel(ctx->flush_timer);
        ctx->flush_timer = 0u;
    }
}

/* 重置合并提交窗口；定时器耗尽时立即投递，避免脏数据一直等到下次修改。 */
static void nv_tpl_arm_flush(mos_ao_t *ao, mos_nv_service_template_t *ctx)
{
    if(ao == NULL || ctx == NULL)
    {
        return;
    }
    ctx->flush_generation++;
    if(ctx->flush_delay_ms == 0u)
    {
        if(!mos_post_latest(ao, NV_TPL_EVT_FLUSH_DELAY, ctx->flush_generation, NULL) &&
           (ctx->timer_fail_count != UINT32_MAX))
        {
            ctx->timer_fail_count++;
        }
        return;
    }

    ctx->flush_timer = mos_post_later(ao, ctx->flush_delay_ms, NV_TPL_EVT_FLUSH_DELAY,
                                      ctx->flush_generation, NULL);
    if(ctx->flush_timer == 0u)
    {
        if(ctx->timer_fail_count != UINT32_MAX)
        {
            ctx->timer_fail_count++;
        }
        (void)mos_post_latest(ao, NV_TPL_EVT_FLUSH_DELAY, ctx->flush_generation, NULL);
    }
}

/* 顶层状态：公共父状态兜底，返回 mos_evt_rc_t，默认忽略未处理事件。 */
static mos_evt_rc_t nv_tpl_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 干净态接收配置变更并启动延迟提交。 */
static mos_evt_rc_t nv_tpl_clean(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_nv_service_template_t *ctx = (mos_nv_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            nv_tpl_cancel_commit(ctx);
            return MOS_EVT_OK;

        case NV_TPL_EVT_SET_DIRTY:
            ctx->dirty = true;
            MOS_TRAN(ao, NV_TPL_S_DIRTY_WAIT);

        case NV_TPL_EVT_FORCE_FLUSH:
            if(ctx->dirty)
            {
                ctx->retry_left = ctx->max_retry;
                return nv_tpl_enter_commit(ao, ctx);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 脏数据等待期继续合并变更；到期后才进入写入流程。 */
static mos_evt_rc_t nv_tpl_dirty_wait(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_nv_service_template_t *ctx = (mos_nv_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            nv_tpl_cancel_commit(ctx);
            nv_tpl_arm_flush(ao, (mos_nv_service_template_t *)ao->user);
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            nv_tpl_cancel_flush((mos_nv_service_template_t *)ao->user);
            return MOS_EVT_OK;
        }

        case NV_TPL_EVT_SET_DIRTY:
            ctx->dirty = true;
            nv_tpl_cancel_flush(ctx);
            nv_tpl_arm_flush(ao, ctx);
            return MOS_EVT_OK;

        case NV_TPL_EVT_FLUSH_DELAY:
            if(evt->arg != ctx->flush_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->flush_timer = 0u;
            ctx->retry_left = ctx->max_retry;
            return nv_tpl_enter_commit(ao, ctx);

        case NV_TPL_EVT_FORCE_FLUSH:
            ctx->retry_left = ctx->max_retry;
            return nv_tpl_enter_commit(ao, ctx);

        default:
            return MOS_EVT_SUPER;
    }
}

/* 用稳定副本执行有界重试；耗尽后保持脏状态等待显式触发。 */
static mos_evt_rc_t nv_tpl_commit(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_nv_service_template_t *ctx = (mos_nv_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);

            memcpy(ctx->write_buf, ctx->shadow, ctx->image_size);
            /* 本次快照开始写入后清 dirty/force_pending；写入期间的新请求会重新置位。 */
            ctx->dirty = false;
            ctx->force_pending = false;
            mos_sched_unlock(lock);
            ctx->timer_handoff = false;
            ctx->hw_active = true;
            ctx->commit_seq++;
            MOS_COMMON_MEMORY_BARRIER();
            nv_tpl_hw_begin_write(ctx, ctx->write_buf, ctx->image_size);
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
            if(!ctx->timer_handoff)
            {
                nv_tpl_cancel_commit(ctx);
            }
            ctx->timer_handoff = false;
            if(ctx->hw_active)
            {
                ctx->hw_active = false;
                nv_tpl_hw_abort_write(ctx);
            }
            return MOS_EVT_OK;

        case NV_TPL_EVT_SET_DIRTY:
            ctx->dirty = true;
            return MOS_EVT_OK;

        case NV_TPL_EVT_FORCE_FLUSH:
            ctx->force_pending = true;
            return MOS_EVT_OK;

        case NV_TPL_EVT_HW_DONE:
            if(evt->arg != ctx->commit_seq)
            {
                return MOS_EVT_OK;
            }
            ctx->hw_active = false;
            ctx->commit_count++;
            if(ctx->dirty)
            {
                if(ctx->force_pending)
                {
                    ctx->force_pending = false;
                    ctx->retry_left = ctx->max_retry;
                    return nv_tpl_enter_commit(ao, ctx);
                }
                MOS_TRAN(ao, NV_TPL_S_DIRTY_WAIT);
            }
            else
            {
                ctx->force_pending = false;
                MOS_TRAN(ao, NV_TPL_S_CLEAN);
            }

        case NV_TPL_EVT_HW_FAIL:
            if(evt->arg != ctx->commit_seq)
            {
                return MOS_EVT_OK;
            }
            ctx->hw_active = false;
            return nv_tpl_commit_fail(ao, ctx);

        case NV_TPL_EVT_COMMIT_TIMEOUT:
            if(evt->arg != ctx->commit_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->commit_timer = 0u;
            ctx->hw_active = false;
            nv_tpl_hw_abort_write(ctx);
            return nv_tpl_commit_fail(ao, ctx);

        default:
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t nv_tpl_failed(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_nv_service_template_t *ctx = (mos_nv_service_template_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            nv_tpl_cancel_commit(ctx);
            return MOS_EVT_OK;

        case NV_TPL_EVT_SET_DIRTY:
            ctx->dirty = true;
            MOS_TRAN(ao, NV_TPL_S_DIRTY_WAIT);

        case NV_TPL_EVT_FORCE_FLUSH:
            if(ctx->dirty)
            {
                ctx->retry_left = ctx->max_retry;
                return nv_tpl_enter_commit(ao, ctx);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_nv_tpl_states[NV_TPL_S_COUNT] = {
    [NV_TPL_S_TOP]        = MOS_STATE(MOS_STATE_NONE, nv_tpl_top),
    [NV_TPL_S_CLEAN]      = MOS_STATE(NV_TPL_S_TOP, nv_tpl_clean),
    [NV_TPL_S_DIRTY_WAIT] = MOS_STATE(NV_TPL_S_TOP, nv_tpl_dirty_wait),
    [NV_TPL_S_COMMIT]     = MOS_STATE(NV_TPL_S_TOP, nv_tpl_commit),
    [NV_TPL_S_FAILED]     = MOS_STATE(NV_TPL_S_TOP, nv_tpl_failed)
};

/* 初始化参数镜像与提交策略并注册 AO；AO 由 mos_start() 统一启动。 */
bool mos_nv_service_template_init(mos_nv_service_template_t *ctx,
                                  mos_evt_t *queue_storage, uint8_t qsize,
                                  uint8_t prio, uint16_t image_size,
                                  uint32_t flush_delay_ms,
                                  uint8_t max_retry, uint32_t commit_timeout_ms)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u || image_size == 0u ||
       image_size > NV_TPL_IMAGE_MAX || commit_timeout_ms == 0u)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->image_size = image_size;
    ctx->flush_delay_ms = flush_delay_ms;
    ctx->max_retry = max_retry;
    ctx->commit_timeout_ms = commit_timeout_ms;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "nv_tpl",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_nv_tpl_states,
        .state_count = NV_TPL_S_COUNT,
        .initial = NV_TPL_S_CLEAN,
        .prio = prio
    });
}

/* 成功投递脏标记后更新 shadow；失败或参数无效时返回 false，shadow 保持不变。 */
bool mos_nv_service_template_set(mos_nv_service_template_t *ctx, uint16_t offset, const void *data, uint16_t len)
{
    mos_sched_status_t lock;
    bool ok;

    if(ctx == NULL || data == NULL || len == 0u || (uint32_t)offset + len > ctx->image_size)
    {
        return false;
    }

    lock = mos_sched_lock(MOS_MAX_AO);
    ok = mos_post_latest(&ctx->ao, NV_TPL_EVT_SET_DIRTY, 0u, NULL);
    if(ok)
    {
        memcpy(&ctx->shadow[offset], data, len);
    }
    mos_sched_unlock(lock);
    return ok;
}

bool mos_nv_service_template_force_flush(mos_nv_service_template_t *ctx)
{
    return (ctx != NULL) &&
           mos_post_latest(&ctx->ao, NV_TPL_EVT_FORCE_FLUSH, 0u, NULL);
}

bool mos_nv_service_template_hw_done_isr(mos_nv_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_isr(&ctx->ao, NV_TPL_EVT_HW_DONE, ctx->commit_seq, NULL);
}

bool mos_nv_service_template_hw_fail_isr(mos_nv_service_template_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }
    return mos_post_isr(&ctx->ao, NV_TPL_EVT_HW_FAIL, ctx->commit_seq, NULL);
}
