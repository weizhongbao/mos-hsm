/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"
#include "mos_internal.h"
#include "mos_log.h"
#include "mos_port.h"

/* 分类别开关，避免在高频路径上一刀切关闭全部 trace。 */
static uint8_t s_log_post = 1u;
static uint8_t s_log_dispatch = 1u;
static uint8_t s_log_state = 1u;
static uint8_t s_log_overflow = 1u;

/* 开关各类跟踪日志：1=允许对应类别输出，0=屏蔽。 */
void mos_log_trace_set_mask(uint8_t enable_post, uint8_t enable_dispatch,
                            uint8_t enable_state, uint8_t enable_overflow)
{
    s_log_post = enable_post ? 1u : 0u;
    s_log_dispatch = enable_dispatch ? 1u : 0u;
    s_log_state = enable_state ? 1u : 0u;
    s_log_overflow = enable_overflow ? 1u : 0u;
}

/* 判断当前是否处于 ISR 上下文：mos_log 默认非 ISR 安全，中断中跳过格式化输出。 */
static bool log_trace_in_isr(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    bool in_isr = (mos_priv_ctx_now() == MOS_CTX_ISR);
    mos_critical_exit_restore(key);
    return in_isr;
}

#if MOS_ENABLE_TRACE
/* 下面这些强符号覆盖内核的 weak 默认 trace 钩子，转成文本日志输出。 */
void mos_trace_post(const mos_ao_t *ao, const mos_evt_t *evt)
{
    if(s_log_post == 0u || ao == NULL || evt == NULL || log_trace_in_isr())
    {
        return;
    }

    MOS_LOGD("mos", "[post] ao=%s prio=%u sig=%u src=%u dst=%u arg=%lu ptr=%p\r\n",
             (ao->name != NULL) ? ao->name : "-",
             (unsigned)ao->prio,
             (unsigned)evt->sig,
             (unsigned)evt->src,
             (unsigned)evt->dst,
             (unsigned long)evt->arg,
             evt->ptr);
}

/* 覆盖内核弱钩子：分发事件时输出一行 DEBUG 日志。
 * hsm 字段经 mos_current_hsm() 区分本行属于哪个 HSM：容器或组件。
 * 直接调用（无派发上下文）时 s_dispatch_hsm 为 NULL，打印 "-"。 */
void mos_trace_dispatch(const mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_hsm_t *hsm;

    if(s_log_dispatch == 0u || ao == NULL || evt == NULL)
    {
        return;
    }
    hsm = mos_current_hsm();
    (void)hsm;
    MOS_LOGD("mos", "[dispatch] ao=%s prio=%u sig=%u src=%u dst=%u arg=%lu ptr=%p hsm=%s %p\r\n",
             (ao->name != NULL) ? ao->name : "-",
             (unsigned)ao->prio,
             (unsigned)evt->sig,
             (unsigned)evt->src,
             (unsigned)evt->dst,
             (unsigned long)evt->arg,
             evt->ptr,
             (hsm == NULL) ? "-" : ((hsm == &ao->hsm) ? "main" : "comp"),
             (void *)hsm);
}

/* 覆盖内核弱钩子：状态 ENTRY 时输出一行 DEBUG 日志；hsm 字段区分容器/组件。 */
void mos_trace_entry(const mos_ao_t *ao, uint8_t state)
{
    mos_hsm_t *hsm;

    (void)state;
    if(s_log_state == 0u || ao == NULL)
    {
        return;
    }
    hsm = mos_current_hsm();
    (void)hsm;

    MOS_LOGD("mos", "[entry] ao=%s prio=%u state=%u hsm=%s %p\r\n",
             (ao->name != NULL) ? ao->name : "-",
             (unsigned)ao->prio,
             (unsigned)state,
             (hsm == NULL) ? "-" : ((hsm == &ao->hsm) ? "main" : "comp"),
             (void *)hsm);
}

/* 覆盖内核弱钩子：状态 EXIT 时输出一行 DEBUG 日志；hsm 字段区分容器/组件。 */
void mos_trace_exit(const mos_ao_t *ao, uint8_t state)
{
    mos_hsm_t *hsm;

    (void)state;
    if(s_log_state == 0u || ao == NULL)
    {
        return;
    }
    hsm = mos_current_hsm();
    (void)hsm;

    MOS_LOGD("mos", "[exit] ao=%s prio=%u state=%u hsm=%s %p\r\n",
             (ao->name != NULL) ? ao->name : "-",
             (unsigned)ao->prio,
             (unsigned)state,
             (hsm == NULL) ? "-" : ((hsm == &ao->hsm) ? "main" : "comp"),
             (void *)hsm);
}

/* 覆盖内核弱钩子：状态迁移时输出一行 INFO 日志（from->to）；hsm 字段区分容器/组件。 */
void mos_trace_transition(const mos_ao_t *ao, uint8_t from, uint8_t to)
{
    mos_hsm_t *hsm;

    if(s_log_state == 0u || ao == NULL)
    {
        return;
    }
    hsm = mos_current_hsm();

    MOS_LOGI("mos", "[tran] ao=%s prio=%u %u->%u hsm=%s %p\r\n",
             (ao->name != NULL) ? ao->name : "-",
             (unsigned)ao->prio,
             (unsigned)from,
             (unsigned)to,
             (hsm == NULL) ? "-" : ((hsm == &ao->hsm) ? "main" : "comp"),
             (void *)hsm);
}
#endif /* MOS_ENABLE_TRACE */

/* 覆盖内核弱钩子：满队/资源耗尽时输出一行 WARN 日志（ISR 中跳过以防阻塞/重入）。 */
void mos_on_overflow(const mos_ao_t *ao, const mos_evt_t *evt)
{
    if(s_log_overflow == 0u || log_trace_in_isr())
    {
        return;
    }

    MOS_LOGW("mos", "[overflow] ao=%s prio=%u sig=%u dst=%u\r\n",
             (ao != NULL && ao->name != NULL) ? ao->name : "-",
             (ao != NULL) ? (unsigned)ao->prio : (unsigned)MOS_AO_INVALID,
             (evt != NULL) ? (unsigned)evt->sig : 0u,
             (evt != NULL) ? (unsigned)evt->dst : (unsigned)MOS_AO_INVALID);
}

/* assert 钩子只负责打印，真正停机/复位策略仍由上层决定。 */
void mos_on_assert(const char *expr, const char *file, int line)
{
    MOS_LOGE("mos", "[assert] %s @ %s:%d\r\n",
             (expr != NULL) ? expr : "?",
             (file != NULL) ? file : "?",
             line);
}
