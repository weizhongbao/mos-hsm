/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * Flash / EEPROM 参数存储示例
 *
 * 设计重点：
 * - RAM 里维护一份 shadow 参数镜像，业务修改先写 RAM，不立刻落盘
 * - 通过延迟 flush 合并频繁修改，避免每次参数变化都擦写一次 Flash
 * - 真正写盘时先复制到 write_buf，避免写过程中业务继续改 shadow 导致数据撕裂
 * - 写完成后统一做校验，失败时按有限次数重试
 *
 * 适用场景：
 * - EEPROM 参数块
 * - Flash 配置页
 * - 小型 NVS / 出厂配置 / 校准参数
 */

enum {
    NV_TOPIC_REPORT = 0u
};

enum {
    NV_EVT_SET_DIRTY = 1u,
    NV_EVT_FLUSH_DELAY,
    NV_EVT_FORCE_FLUSH,
    NV_EVT_HW_DONE,
    NV_EVT_HW_FAIL,
    NV_EVT_REPORT_OK,
    NV_EVT_REPORT_FAIL
};

enum {
    NV_S_TOP = 0u,
    NV_S_CLEAN,
    NV_S_DIRTY_WAIT,
    NV_S_COMMIT,
    NV_S_FAILED,
    NV_S_COUNT
};

enum {
    NV_ERR_NONE = 0u,
    NV_ERR_HW,
    NV_ERR_VERIFY
};

#define NV_PARAM_IMAGE_MAX  64u

typedef struct {
    mos_ao_t       ao;
    mos_timer_id_t flush_timer;             /* 延迟合并提交句柄 */
    uint32_t       flush_generation;        /* 区分重置前已入队的延时事件 */
    uint8_t        shadow[NV_PARAM_IMAGE_MAX]; /* 当前待持久化镜像；AO 写入 */
    uint8_t        committed[NV_PARAM_IMAGE_MAX]; /* 最近一次已验证镜像 */
    uint8_t        write_buf[NV_PARAM_IMAGE_MAX]; /* 本次 Flash 写入稳定副本 */
    uint16_t       image_size;              /* 有效镜像长度，单位字节 */
    uint16_t       dirty_from;              /* 脏区首字节偏移 */
    uint16_t       dirty_to;                /* 脏区末尾后一偏移 */
    bool           dirty_valid;             /* 脏区范围有效；AO 写入 */
    bool           verify_fail_next;        /* 自测用一次性校验失败注入 */
    uint8_t        max_retry;               /* 单次提交的最大重试数 */
    uint8_t        retry_left;              /* 当前提交剩余重试数；AO 写入 */
    uint8_t        last_error;              /* 最近错误码 */
    uint32_t       flush_delay_ms;           /* 合并提交等待时间，单位毫秒 */
    uint32_t       timer_fail_count;         /* 定时器装载失败数；AO 饱和累计 */
    uint32_t       generation;               /* 镜像世代号；每次变更递增 */
    uint32_t       commit_count;              /* 成功提交次数；AO 饱和累计 */
    uint32_t       merge_count;               /* 合并写入次数；AO 饱和累计 */
    uint32_t       hw_fail_count;             /* 硬件写失败次数；AO 饱和累计 */
    uint32_t       verify_fail_count;         /* 回读校验失败数；AO 饱和累计 */
    volatile uint32_t write_seq;              /* 当前写入序号；ISR 读取 */
} mos_nv_param_demo_t;

static void nv_sat_inc(uint32_t *value)
{
    if(value != NULL && *value != UINT32_MAX)
    {
        (*value)++;
    }
}

/* 启动一次异步 Flash/EEPROM 写；示例中为空实现，实际工程对接外设。 */
static void nv_hw_begin_write(const uint8_t *data, uint16_t len)
{
    (void)data;
    (void)len;
    /* 真正工程里这里启动 EEPROM/Flash 异步写。 */
}

static void nv_hw_abort_write(void)
{
}

/* 读取回写区域逐字节比对；只在一次提交验证阶段调用。 */
static bool nv_hw_verify(mos_nv_param_demo_t *ctx, const uint8_t *data, uint16_t len)
{
    (void)data;
    (void)len;

    if(ctx == NULL)
    {
        return false;
    }
    if(ctx->verify_fail_next)
    {
        ctx->verify_fail_next = false;
        return false;
    }
    return true;
}

/* 向订阅者广播一次提交结果事件。 */
static void nv_publish(mos_nv_param_demo_t *ctx, mos_sig_t sig, uint32_t arg)
{
    if(ctx == NULL)
    {
        return;
    }

    (void)mos_publish(NV_TOPIC_REPORT, sig, arg, NULL);
}

/* 清空脏区范围标记。 */
static void nv_dirty_reset(mos_nv_param_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return;
    }

    ctx->dirty_valid = false;
    ctx->dirty_from = 0u;
    ctx->dirty_to = 0u;
}

/* 查询当前是否存在未提交脏区。 */
static bool nv_has_dirty(const mos_nv_param_demo_t *ctx)
{
    return (ctx != NULL) && ctx->dirty_valid;
}

/* 将写入区间并入脏范围；范围使用首字节和末尾后一偏移表示。 */
static void nv_mark_dirty_range(mos_nv_param_demo_t *ctx, uint16_t offset, uint16_t len)
{
    uint16_t end;

    if(ctx == NULL || len == 0u)
    {
        return;
    }

    end = (uint16_t)(offset + len - 1u);
    if(!ctx->dirty_valid)
    {
        ctx->dirty_valid = true;
        ctx->dirty_from = offset;
        ctx->dirty_to = end;
        return;
    }

    if(offset < ctx->dirty_from)
    {
        ctx->dirty_from = offset;
    }
    if(end > ctx->dirty_to)
    {
        ctx->dirty_to = end;
    }
}

/* 将整个镜像标记为脏区。 */
static void nv_mark_all_dirty(mos_nv_param_demo_t *ctx)
{
    if(ctx == NULL || ctx->image_size == 0u)
    {
        return;
    }

    ctx->dirty_valid = true;
    ctx->dirty_from = 0u;
    ctx->dirty_to = (uint16_t)(ctx->image_size - 1u);
}

/* 取消延迟提交定时器并清空句柄。 */
static void nv_cancel_flush(mos_nv_param_demo_t *ctx)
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

/* 重新开始合并窗口；先取消旧句柄以保证仅有一个提交到期事件。 */
static bool nv_arm_flush(mos_ao_t *ao, mos_nv_param_demo_t *ctx)
{
    if(ao == NULL || ctx == NULL)
    {
        return false;
    }

    ctx->flush_generation++;
    ctx->flush_timer = mos_post_later(ao, ctx->flush_delay_ms, NV_EVT_FLUSH_DELAY,
                                      ctx->flush_generation, NULL);
    if(ctx->flush_timer == 0u)
    {
        nv_sat_inc(&ctx->timer_fail_count);
        return false;
    }
    return true;
}

/* 顶层兜底状态：忽略全部事件，仅作状态树根父态（返回 MOS_EVT_IGNORED）。 */
static mos_evt_rc_t nv_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 干净态收到变更后标记脏区并启动延迟提交。 */
static mos_evt_rc_t nv_clean(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_nv_param_demo_t *ctx = (mos_nv_param_demo_t *)ao->user;

    switch(evt->sig)
    {
        case NV_EVT_SET_DIRTY:
            ctx->retry_left = ctx->max_retry;
            if(ctx->flush_delay_ms == 0u)
            {
                MOS_TRAN(ao, NV_S_COMMIT);
            }
            MOS_TRAN(ao, NV_S_DIRTY_WAIT);

        case NV_EVT_FORCE_FLUSH:
            if(nv_has_dirty(ctx))
            {
                ctx->retry_left = ctx->max_retry;
                MOS_TRAN(ao, NV_S_COMMIT);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

/* 脏数据等待期合并后续改动，到期事件才开始写入。 */
static mos_evt_rc_t nv_dirty_wait(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_nv_param_demo_t *ctx = (mos_nv_param_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            /* 含 commit 后仍 dirty 的路径：进入等待态时必须重新装载 flush。 */
            if(ctx->flush_delay_ms == 0u || !nv_arm_flush(ao, ctx))
            {
                ctx->retry_left = ctx->max_retry;
                MOS_TRAN(ao, NV_S_COMMIT);
            }
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            nv_cancel_flush((mos_nv_param_demo_t *)ao->user);
            return MOS_EVT_OK;
        }

        case NV_EVT_SET_DIRTY:
            nv_sat_inc(&ctx->merge_count);
            nv_cancel_flush(ctx);
            if(ctx->flush_delay_ms == 0u || !nv_arm_flush(ao, ctx))
            {
                ctx->retry_left = ctx->max_retry;
                MOS_TRAN(ao, NV_S_COMMIT);
            }
            return MOS_EVT_OK;

        case NV_EVT_FLUSH_DELAY:
            if(evt->arg != ctx->flush_generation)
            {
                return MOS_EVT_OK;
            }
            ctx->flush_timer = 0u;
            ctx->retry_left = ctx->max_retry;
            MOS_TRAN(ao, NV_S_COMMIT);

        case NV_EVT_FORCE_FLUSH:
            ctx->retry_left = ctx->max_retry;
            MOS_TRAN(ao, NV_S_COMMIT);

        default:
            return MOS_EVT_SUPER;
    }
}

/* 用固定副本执行写入、回读和有界重试；仅验证成功才更新已提交镜像。 */
static mos_evt_rc_t nv_commit(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_nv_param_demo_t *ctx = (mos_nv_param_demo_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            mos_nv_param_demo_t *ctx = (mos_nv_param_demo_t *)ao->user;

            memcpy(ctx->write_buf, ctx->shadow, ctx->image_size);
            nv_dirty_reset(ctx);
            ctx->write_seq++;
            nv_hw_begin_write(ctx->write_buf, ctx->image_size);
            return MOS_EVT_OK;
        }

        case NV_EVT_SET_DIRTY:
            return MOS_EVT_OK;

        case NV_EVT_FORCE_FLUSH:
            return MOS_EVT_OK;

        case NV_EVT_HW_DONE:
            if(evt->arg != ctx->write_seq)
            {
                return MOS_EVT_OK;
            }
            if(nv_hw_verify(ctx, ctx->write_buf, ctx->image_size))
            {
                memcpy(ctx->committed, ctx->write_buf, ctx->image_size);
                ctx->generation++;
                nv_sat_inc(&ctx->commit_count);
                ctx->last_error = NV_ERR_NONE;
                nv_publish(ctx, NV_EVT_REPORT_OK, ctx->generation);
                if(nv_has_dirty(ctx))
                {
                    MOS_TRAN(ao, NV_S_DIRTY_WAIT);
                }
                else
                {
                    MOS_TRAN(ao, NV_S_CLEAN);
                }
            }
            else
            {
                nv_sat_inc(&ctx->verify_fail_count);
                ctx->last_error = NV_ERR_VERIFY;
                nv_mark_all_dirty(ctx);
                if(ctx->retry_left > 0u)
                {
                    ctx->retry_left--;
                    MOS_TRAN(ao, NV_S_COMMIT);
                }
                else
                {
                    nv_publish(ctx, NV_EVT_REPORT_FAIL, NV_ERR_VERIFY);
                    MOS_TRAN(ao, NV_S_FAILED);
                }
            }
            return MOS_EVT_OK;

        case NV_EVT_HW_FAIL:
            if(evt->arg != ctx->write_seq)
            {
                return MOS_EVT_OK;
            }
            nv_hw_abort_write();
            nv_sat_inc(&ctx->hw_fail_count);
            ctx->last_error = NV_ERR_HW;
            nv_mark_all_dirty(ctx);
            if(ctx->retry_left > 0u)
            {
                ctx->retry_left--;
                MOS_TRAN(ao, NV_S_COMMIT);
            }
            else
            {
                nv_publish(ctx, NV_EVT_REPORT_FAIL, NV_ERR_HW);
                MOS_TRAN(ao, NV_S_FAILED);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t nv_failed(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_nv_param_demo_t *ctx = (mos_nv_param_demo_t *)ao->user;

    switch(evt->sig)
    {
        case NV_EVT_SET_DIRTY:
        case NV_EVT_FORCE_FLUSH:
            if(nv_has_dirty(ctx))
            {
                ctx->retry_left = ctx->max_retry;
                MOS_TRAN(ao, NV_S_COMMIT);
            }
            return MOS_EVT_OK;

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_nv_states[NV_S_COUNT] = {
    [NV_S_TOP]        = MOS_STATE(MOS_STATE_NONE, nv_top),
    [NV_S_CLEAN]      = MOS_STATE(NV_S_TOP, nv_clean),
    [NV_S_DIRTY_WAIT] = MOS_STATE(NV_S_TOP, nv_dirty_wait),
    [NV_S_COMMIT]     = MOS_STATE(NV_S_TOP, nv_commit),
    [NV_S_FAILED]     = MOS_STATE(NV_S_TOP, nv_failed)
};

/* 初始化并注册 NV 参数 AO；仅注册不启动，由 mos_start 启动运行。 */
bool mos_nv_param_demo_init(mos_nv_param_demo_t *ctx, mos_evt_t *queue_storage,
                            uint8_t qsize, uint16_t image_size,
                            uint32_t flush_delay_ms, uint8_t max_retry)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u ||
       image_size == 0u || image_size > NV_PARAM_IMAGE_MAX)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->image_size = image_size;
    ctx->flush_delay_ms = flush_delay_ms;
    ctx->max_retry = max_retry;
    ctx->last_error = NV_ERR_NONE;
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "nv_param",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_nv_states,
        .state_count = NV_S_COUNT,
        .initial = NV_S_CLEAN,
        .prio = 5u
    });
}

/* 更新 shadow 镜像一段区间，标记脏区并触发延迟提交。 */
bool mos_nv_param_demo_update(mos_nv_param_demo_t *ctx, uint16_t offset, const void *data, uint16_t len)
{
    const uint8_t *src = (const uint8_t *)data;
    uint8_t previous[NV_PARAM_IMAGE_MAX];
    uint16_t previous_from;
    uint16_t previous_to;
    bool previous_dirty;

    if(ctx == NULL || src == NULL || len == 0u || (uint32_t)offset + len > ctx->image_size)
    {
        return false;
    }
    if(memcmp(&ctx->shadow[offset], src, len) == 0)
    {
        return true;
    }

    memcpy(previous, &ctx->shadow[offset], len);
    previous_from = ctx->dirty_from;
    previous_to = ctx->dirty_to;
    previous_dirty = ctx->dirty_valid;
    memcpy(&ctx->shadow[offset], src, len);
    nv_mark_dirty_range(ctx, offset, len);
    if(!mos_post(&ctx->ao, NV_EVT_SET_DIRTY, 0u, NULL))
    {
        memcpy(&ctx->shadow[offset], previous, len);
        ctx->dirty_from = previous_from;
        ctx->dirty_to = previous_to;
        ctx->dirty_valid = previous_dirty;
        return false;
    }
    return true;
}

/* 投递强制提交请求，跳过合并等待窗口。 */
bool mos_nv_param_demo_force_flush(mos_nv_param_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post(&ctx->ao, NV_EVT_FORCE_FLUSH, 0u, NULL);
}

/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_nv_param_demo_complete_isr(mos_nv_param_demo_t *ctx, bool ok)
{
    if(ctx == NULL)
    {
        return false;
    }

    return mos_post_isr(&ctx->ao, ok ? NV_EVT_HW_DONE : NV_EVT_HW_FAIL,
                        ctx->write_seq, NULL);
}

/* 注入一次性校验失败，用于自测错误路径。 */
void mos_nv_param_demo_inject_verify_fail(mos_nv_param_demo_t *ctx)
{
    if(ctx != NULL)
    {
        ctx->verify_fail_next = true;
    }
}

/* 从 shadow 镜像读取一段区间到 out。 */
bool mos_nv_param_demo_read(const mos_nv_param_demo_t *ctx, uint16_t offset, void *out, uint16_t len)
{
    if(ctx == NULL || out == NULL || len == 0u || (uint32_t)offset + len > ctx->image_size)
    {
        return false;
    }

    memcpy(out, &ctx->shadow[offset], len);
    return true;
}

/* 读取镜像世代号。 */
uint32_t mos_nv_param_demo_generation(const mos_nv_param_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->generation;
}

/* 读取成功提交累计数。 */
uint32_t mos_nv_param_demo_commit_count(const mos_nv_param_demo_t *ctx)
{
    return (ctx == NULL) ? 0u : ctx->commit_count;
}

/* 读取硬件写失败与校验失败累计数之和。 */
uint32_t mos_nv_param_demo_fail_count(const mos_nv_param_demo_t *ctx)
{
    if(ctx == NULL)
    {
        return 0u;
    }
    return ctx->hw_fail_count + ctx->verify_fail_count;
}

/* 读取最近一次错误码。 */
uint8_t mos_nv_param_demo_last_error(const mos_nv_param_demo_t *ctx)
{
    return (ctx == NULL) ? NV_ERR_HW : ctx->last_error;
}
