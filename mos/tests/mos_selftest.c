/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖内核 AO/HSM、队列、定时器与发布订阅行为；COOP、PREEMPT 两种内核共用。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT \
 *       mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/tests/mos_selftest.c
 * 需要“事件同时排队”的步骤用 test_hold()/test_flush()，见 mos_test_util.h。
 */
#include "mos.h"
#include "mos_internal.h"
#include "mos_test_util.h"

#include <stdio.h>
#include <string.h>

enum {
    EVT_BOOT = 1,
    EVT_GO,
    EVT_SELF,
    EVT_TICK,
    EVT_LOW,
    EVT_HIGH,
    EVT_PUB,
    EVT_SRC_PROBE,
    EVT_SRC_LATER,
    EVT_REENTER
};

enum {
    S_TOP = 0,
    S_IDLE,
    S_RUN,
    S_COUNT
};

enum {
    TOPIC_SAMPLE = 0
};

enum {
    PRIO_LO = 1,
    PRIO_LATE = 2,
    PRIO_HI = 3
};

typedef struct {
    mos_ao_t   ao;
    char       trace[128];
    uint8_t    pos;
    mos_ao_id_t last_pub_dst;
    mos_ao_id_t last_pub_src;
    uint32_t    last_pub_arg;
    void       *last_pub_ptr;
} test_ctx_t;

#define DISP_LOG_MAX 64u

static unsigned g_trace_post_count;
static unsigned g_trace_dispatch_count;
static unsigned g_trace_entry_count;
static unsigned g_trace_exit_count;
static unsigned g_trace_transition_count;
static unsigned g_overflow_count;
static unsigned g_assert_count;
static unsigned g_progress_count;
static uint8_t g_current_mismatch;
static uint8_t g_transition_during_entry;
static uint8_t g_transition_during_exit;
static uint8_t g_transition_during_init;
static uint8_t g_post_prio[DISP_LOG_MAX]; /* post 顺序日志：目标 AO 的 prio */
static mos_ao_id_t g_last_overflow_ao = MOS_AO_INVALID;
static mos_sig_t g_last_overflow_sig;
static uint8_t g_last_entry_state = MOS_STATE_NONE;
static uint8_t g_last_exit_state = MOS_STATE_NONE;
static uint8_t g_last_transition_from = MOS_STATE_NONE;
static uint8_t g_last_transition_to = MOS_STATE_NONE;
static uint8_t g_managed_acquire_count;
static uint8_t g_managed_release_count;
static uint8_t g_disp_prio[DISP_LOG_MAX]; /* 分发顺序日志：目标 AO 的 prio */
static mos_sig_t g_disp_sig[DISP_LOG_MAX]; /* 分发顺序日志：事件信号 */

/* 受管事件 acquire 回调：第二次调用返回 false，用于验证发布失败时的回滚。 */
static bool managed_acquire_fail_second(void *payload)
{
    (void)payload;
    g_managed_acquire_count++;
    return g_managed_acquire_count < 2u;
}

/* 受管事件 release 回调：仅计数调用次数以验证释放配对。 */
static void managed_release(void *payload)
{
    (void)payload;
    g_managed_release_count++;
}

/* 投递追踪钩子：统计 post 调用次数。 */
void mos_trace_post(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)evt;
    g_post_prio[g_trace_post_count % DISP_LOG_MAX] = ao->prio;
    g_trace_post_count++;
}

/* 分发追踪钩子：统计分发次数并记录分发顺序（目标 prio 与信号）。 */
void mos_trace_dispatch(const mos_ao_t *ao, const mos_evt_t *evt)
{
    if(g_trace_dispatch_count < DISP_LOG_MAX)
    {
        g_disp_prio[g_trace_dispatch_count] = ao->prio;
        g_disp_sig[g_trace_dispatch_count] = evt->sig;
    }
    g_trace_dispatch_count++;
}

/* 状态进入追踪钩子：统计次数并记录最近进入的状态。 */
void mos_trace_entry(const mos_ao_t *ao, uint8_t state)
{
    (void)ao;
    g_trace_entry_count++;
    g_last_entry_state = state;
}

/* 状态退出追踪钩子：统计次数并记录最近退出的状态。 */
void mos_trace_exit(const mos_ao_t *ao, uint8_t state)
{
    (void)ao;
    g_trace_exit_count++;
    g_last_exit_state = state;
}

/* 迁移追踪钩子：统计次数并记录最近一次迁移的源/目标状态。 */
void mos_trace_transition(const mos_ao_t *ao, uint8_t from, uint8_t to)
{
    (void)ao;
    g_trace_transition_count++;
    g_last_transition_from = from;
    g_last_transition_to = to;
}

/* 队列溢出钩子：统计溢出次数并记录溢出 AO 与信号。 */
void mos_on_overflow(const mos_ao_t *ao, const mos_evt_t *evt)
{
    g_overflow_count++;
    g_last_overflow_ao = (ao != NULL) ? ao->prio : MOS_AO_INVALID;
    g_last_overflow_sig = (evt != NULL) ? evt->sig : 0u;
}

/* 断言钩子：统计断言次数，用于验证非法操作被断言拦截。 */
void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    g_assert_count++;
}

/* 进度钩子：统计调用次数。 */
void mos_progress_hook(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    g_progress_count++;
}

/* 向测试上下文的轨迹缓冲追加一个字符，容量满时丢弃。 */
static void trace_add(test_ctx_t *ctx, char ch)
{
    if(ctx != NULL && ctx->pos + 1u < sizeof(ctx->trace))
    {
        ctx->trace[ctx->pos++] = ch;
        ctx->trace[ctx->pos] = '\0';
    }
}

/* 取 AO 当前队列占用；通过按优先级枚举的快照接口查找。 */
static uint8_t queued(const mos_ao_t *ao)
{
    mos_ao_snapshot_t snap;
    uint8_t i;

    for(i = 0u; mos_ao_snapshot(i, &snap); i++)
    {
        if(snap.prio == ao->prio)
        {
            return snap.queue_count;
        }
    }
    return 0xFFu;
}

/* 顶层状态：记录进入标记；EVT_SELF 到达这里说明自迁移未终止冒泡。 */
static mos_evt_rc_t top_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            trace_add((test_ctx_t *)ao->user, 'T');
            return MOS_EVT_OK;
        case EVT_SELF:
            /* 自迁移必须终止派发，不能继续冒泡到这里。 */
            trace_add((test_ctx_t *)ao->user, 'x');
            return MOS_EVT_IGNORED;
        default:
            return MOS_EVT_IGNORED;
    }
}

/* IDLE 状态：记录生命周期标记，EVT_GO 迁移到 RUN，其余上交父状态。 */
static mos_evt_rc_t idle_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            trace_add((test_ctx_t *)ao->user, 'I');
            return MOS_EVT_OK;
        case MOS_SIG_INIT:
            trace_add((test_ctx_t *)ao->user, 'i');
            return MOS_EVT_OK;
        case EVT_GO:
            MOS_TRAN(ao, S_RUN);
        default:
            return MOS_EVT_SUPER;
    }
}

/* RUN 状态：记录各类事件的处理轨迹；覆盖生命周期中嵌套迁移被拒、
 * 自迁移终止冒泡、发布事件字段记录、mos_current_ao 校验、
 * 延迟投递与递归派发被拒等行为。 */
static mos_evt_rc_t run_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    test_ctx_t *ctx = (test_ctx_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            trace_add(ctx, 'R');
            if(g_transition_during_entry != 0u)
            {
                g_transition_during_entry = 0u;
                mos_hsm_transition(ao, S_IDLE);
            }
            return MOS_EVT_OK;
        case MOS_SIG_EXIT:
            trace_add(ctx, 'r');
            if(g_transition_during_exit != 0u)
            {
                g_transition_during_exit = 0u;
                mos_hsm_transition(ao, S_IDLE);
            }
            return MOS_EVT_OK;
        case MOS_SIG_INIT:
            trace_add(ctx, 'n');
            if(g_transition_during_init != 0u)
            {
                g_transition_during_init = 0u;
                mos_hsm_transition(ao, S_IDLE);
            }
            return MOS_EVT_OK;
        case EVT_SELF:
            mos_hsm_transition(ao, S_RUN);
            /* 故意返回 SUPER，验证内核按迁移标志停止冒泡。 */
            return MOS_EVT_SUPER;
        case EVT_TICK:
            trace_add(ctx, 'k');
            return MOS_EVT_OK;
        case EVT_HIGH:
            trace_add(ctx, 'H');
            return MOS_EVT_OK;
        case EVT_LOW:
            trace_add(ctx, 'L');
            return MOS_EVT_OK;
        case EVT_PUB:
            ctx->last_pub_dst = evt->dst;
            ctx->last_pub_src = evt->src;
            ctx->last_pub_arg = evt->arg;
            ctx->last_pub_ptr = evt->ptr;
            trace_add(ctx, 'P');
            return MOS_EVT_OK;
        case EVT_SRC_PROBE:
            if(mos_current_ao() != ao)
            {
                g_current_mismatch = 1u;
            }
            (void)mos_post(ao, EVT_PUB, 77u, NULL);
            return MOS_EVT_OK;
        case EVT_SRC_LATER:
            (void)mos_post_later(ao, 1u, EVT_PUB, 66u, NULL);
            return MOS_EVT_OK;
        case EVT_REENTER:
            /* 同一 HSM 的递归派发必须被内核拒绝，不能覆盖外层派发标志。 */
            mos_hsm_dispatch(ao, &ao->hsm, evt);
            return MOS_EVT_OK;
        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_states[S_COUNT] = {
    [S_TOP]  = MOS_STATE(MOS_HSM_ROOT_PARENT, top_handler),
    [S_IDLE] = MOS_STATE(S_TOP, idle_handler),
    [S_RUN]  = MOS_STATE(S_TOP, run_handler)
};

/* 填写 AO 配置：固定使用测试状态表，initial 为 S_IDLE。 */
static mos_ao_cfg_t make_cfg(test_ctx_t *ctx, const char *name, uint8_t prio,
                             mos_evt_t *queue, uint8_t qsize)
{
    mos_ao_cfg_t cfg;

    memset(&cfg, 0, sizeof(cfg));
    cfg.name = name;
    cfg.user = ctx;
    cfg.queue_buf = queue;
    cfg.states = g_states;
    cfg.queue_size = qsize;
    cfg.state_count = S_COUNT;
    cfg.initial = S_IDLE;
    cfg.prio = prio;
    return cfg;
}

/* 主测试：覆盖 AO 注册（重复/优先级冲突）、HSM 启动与迁移轨迹、
 * ISR/延迟投递、优先级分发顺序、发布订阅与受管发布回滚、
 * 队列溢出钩子、defer/recall 及各 trace 钩子计数。 */
int main(void)
{
    test_ctx_t hi;
    test_ctx_t lo;
    test_ctx_t late;
    mos_ao_cfg_t cfg;
    mos_ao_snapshot_t snap;
    mos_evt_t hi_q[4];
    mos_evt_t lo_q[4];
    mos_evt_t late_q[4];
    mos_evt_t defer_q[2];
    unsigned post_before;
    unsigned dispatch_before;
    unsigned overflow_before;
    unsigned assert_before;
    unsigned entry_before;
    unsigned exit_before;
    unsigned transition_before;
    mos_hsm_t bad_hsm;
    mos_defer_t defer_box;
    mos_sched_status_t hold;
    int delayed_payload = 1234;

    memset(&hi, 0, sizeof(hi));
    memset(&lo, 0, sizeof(lo));
    memset(&late, 0, sizeof(late));
    memset(&bad_hsm, 0, sizeof(bad_hsm));
    memset(&defer_box, 0, sizeof(defer_box));

    if(!mos_init())
    {
        return 10;
    }

    cfg = make_cfg(&hi, "hi", PRIO_HI, hi_q, 4u);
    if(!mos_ao_init(&hi.ao, &cfg) || !mos_start())
    {
        return 11;
    }
    {
        uint8_t ao_count_before = mos_ao_count();
        mos_evt_t duplicate_q[1];
        mos_ao_t original_ao;
        mos_ao_t other_ao;
        mos_ao_t other_copy;
        mos_ao_cfg_t dup_cfg = make_cfg(&hi, "duplicate", 7u, duplicate_q, 1u);
        mos_ao_cfg_t clash_cfg = make_cfg(&hi, "clash", PRIO_HI, duplicate_q, 1u);

        memcpy(&original_ao, &hi.ao, sizeof(original_ao));
        memset(&other_ao, 0x5A, sizeof(other_ao));
        memcpy(&other_copy, &other_ao, sizeof(other_copy));

        /* 同一对象重复注册（换 prio）与不同对象 prio 冲突都必须失败且不改动任何一方。 */
        if(mos_ao_init(&hi.ao, &dup_cfg) ||
           mos_ao_count() != ao_count_before ||
           memcmp(&hi.ao, &original_ao, sizeof(original_ao)) != 0)
        {
            fprintf(stderr, "duplicate ao_init changed the registered AO\n");
            return 111;
        }
        if(mos_ao_init(&other_ao, &clash_cfg) ||
           mos_ao_count() != ao_count_before ||
           memcmp(&other_ao, &other_copy, sizeof(other_ao)) != 0)
        {
            fprintf(stderr, "prio clash ao_init was accepted or modified the AO\n");
            return 112;
        }
    }

    cfg = make_cfg(&lo, "lo", PRIO_LO, lo_q, 4u);
    if(!mos_ao_init(&lo.ao, &cfg))
    {
        return 12;
    }
    mos_priv_ao_accept(&lo.ao);
    if(!mos_defer_init(&defer_box, defer_q, 2u))
    {
        return 121;
    }
    if(strcmp(hi.trace, "TIi") != 0)
    {
        fprintf(stderr, "start trace mismatch:%s\n", hi.trace);
        return 13;
    }
    /* 快照按优先级从高到低枚举：hi 是 0 号。 */
    if(!mos_ao_snapshot(0u, &snap) ||
       snap.prio != PRIO_HI ||
       snap.pthre != PRIO_HI ||
       snap.name == NULL || strcmp(snap.name, "hi") != 0 ||
       snap.queue_count != 0u ||
       snap.started == 0u ||
       snap.state != S_IDLE ||
       mos_ao_state(&hi.ao) != S_IDLE)
    {
        fprintf(stderr, "ao snapshot mismatch\n");
        return 131;
    }
    if(!mos_ao_snapshot(1u, &snap) || snap.prio != PRIO_LO || snap.started != 0u ||
       mos_ao_snapshot(2u, &snap))
    {
        fprintf(stderr, "unstarted ao snapshot mismatch\n");
        return 135;
    }

    hold = test_hold();
    mos_post(&hi.ao, EVT_GO, 0u, NULL);
    if(queued(&hi.ao) != 1u)
    {
        return 132;
    }
    {
        mos_evt_t peek_evt;
        if(!mos_ao_peek_front(0u, &peek_evt) || peek_evt.sig != EVT_GO ||
           peek_evt.dst != PRIO_HI)
        {
            fprintf(stderr, "peek evt mismatch:%u\n", (unsigned)peek_evt.sig);
            return 133;
        }
    }
    entry_before = g_trace_entry_count;
    exit_before = g_trace_exit_count;
    transition_before = g_trace_transition_count;
    dispatch_before = g_trace_dispatch_count;
    test_flush(hold);
    if(strcmp(hi.trace, "TIiRn") != 0)
    {
        fprintf(stderr, "go trace mismatch:%s\n", hi.trace);
        return 14;
    }
    if(g_trace_dispatch_count != dispatch_before + 1u || mos_run_once())
    {
        fprintf(stderr, "duplicate AO post was dispatched more than once\n");
        return 134;
    }
    if(g_trace_transition_count != transition_before + 1u ||
       g_trace_exit_count != exit_before + 1u ||
       g_trace_entry_count != entry_before + 1u ||
       g_last_transition_from != S_IDLE ||
       g_last_transition_to != S_RUN ||
       g_last_exit_state != S_IDLE ||
       g_last_entry_state != S_RUN)
    {
        fprintf(stderr, "go hsm trace mismatch\n");
        return 141;
    }

    entry_before = g_trace_entry_count;
    exit_before = g_trace_exit_count;
    transition_before = g_trace_transition_count;
    mos_post(&hi.ao, EVT_SELF, 0u, NULL);
    test_drain();
    if(strcmp(hi.trace, "TIiRnrRn") != 0)
    {
        fprintf(stderr, "self trace mismatch:%s\n", hi.trace);
        return 15;
    }
    if(g_trace_transition_count != transition_before + 1u ||
       g_trace_exit_count != exit_before + 1u ||
       g_trace_entry_count != entry_before + 1u ||
       g_last_transition_from != S_RUN ||
       g_last_transition_to != S_RUN ||
       g_last_exit_state != S_RUN ||
       g_last_entry_state != S_RUN)
    {
        fprintf(stderr, "self hsm trace mismatch\n");
        return 151;
    }

    mos_isr_enter();
    if(!mos_post_isr(&hi.ao, EVT_TICK, 0u, NULL))
    {
        return 16;
    }
    mos_isr_exit();
    test_drain();
    if(strcmp(hi.trace, "TIiRnrRnk") != 0)
    {
        fprintf(stderr, "isr trace mismatch:%s\n", hi.trace);
        return 17;
    }

    if(mos_post_later(&hi.ao, 5u, EVT_TICK, 0u, NULL) == 0u)
    {
        return 18;
    }
    if(mos_post_later(&hi.ao, MOS_MAX_DELAY_MS + 1u, EVT_TICK, 0u, NULL) != 0u)
    {
        return 183;
    }
    if(mos_timer_active_count() != 1u)
    {
        return 181;
    }
    mos_tick_advance(5u);
    if(mos_now_ms() != 5u || mos_timer_active_count() != 0u)
    {
        return 182;
    }
    test_drain();
    if(strcmp(hi.trace, "TIiRnrRnkk") != 0)
    {
        fprintf(stderr, "timer trace mismatch:%s\n", hi.trace);
        return 19;
    }

    if(mos_post_later(&hi.ao, 2u, EVT_PUB, 33u, &delayed_payload) == 0u)
    {
        return 191;
    }
    mos_tick_advance(7u);
    test_drain();
    if(hi.trace[hi.pos - 1u] != 'P' ||
       hi.last_pub_dst != hi.ao.prio ||
       hi.last_pub_src != MOS_AO_INVALID ||
       hi.last_pub_arg != 33u ||
       hi.last_pub_ptr != &delayed_payload)
    {
        fprintf(stderr, "post later dispatch mismatch:%s\n", hi.trace);
        return 193;
    }

    /* 注册后未启动的 AO 只排队不分发；mos_start 之后才开始处理，且不重复启动 hi。 */
    if(!mos_post(&lo.ao, EVT_GO, 0u, NULL) || queued(&lo.ao) != 1u)
    {
        return 340;
    }
    dispatch_before = g_trace_dispatch_count;
    test_drain();
    if(g_trace_dispatch_count != dispatch_before || lo.trace[0] != '\0')
    {
        fprintf(stderr, "unstarted AO was dispatched\n");
        return 342;
    }
    if(!mos_start() || strncmp(lo.trace, "TIi", 3u) != 0 || strcmp(hi.trace, "TIiRnrRnkkP") != 0)
    {
        fprintf(stderr, "mos_start restarted a started AO or missed the new one\n");
        return 341;
    }
    test_drain();
    if(strcmp(lo.trace, "TIiRn") != 0)
    {
        fprintf(stderr, "queued event before start mismatch:%s\n", lo.trace);
        return 343;
    }

    hold = test_hold();
    mos_post(&lo.ao, EVT_GO, 0u, NULL);
    mos_post(&lo.ao, EVT_LOW, 0u, NULL);
    mos_post(&hi.ao, EVT_HIGH, 0u, NULL);
    dispatch_before = g_trace_dispatch_count;
    test_flush(hold);
    /* 高优先级 AO 先分发，低优先级 AO 内部保持 FIFO。 */
    if(g_trace_dispatch_count != dispatch_before + 3u ||
       g_disp_prio[dispatch_before] != PRIO_HI || g_disp_sig[dispatch_before] != EVT_HIGH ||
       g_disp_prio[dispatch_before + 1u] != PRIO_LO || g_disp_sig[dispatch_before + 1u] != EVT_GO ||
       g_disp_prio[dispatch_before + 2u] != PRIO_LO || g_disp_sig[dispatch_before + 2u] != EVT_LOW ||
       hi.trace[hi.pos - 1u] != 'H')
    {
        fprintf(stderr, "prio dispatch mismatch:%s\n", hi.trace);
        return 21;
    }
    if(strcmp(lo.trace, "TIiRnL") != 0)
    {
        fprintf(stderr, "low dispatch mismatch:%s\n", lo.trace);
        return 23;
    }

    if(!mos_subscribe(&hi.ao, TOPIC_SAMPLE) || !mos_subscribe(&lo.ao, TOPIC_SAMPLE))
    {
        return 26;
    }
    if(!mos_topic_is_subscribed(TOPIC_SAMPLE, hi.ao.prio) ||
       !mos_topic_is_subscribed(TOPIC_SAMPLE, lo.ao.prio) ||
       mos_topic_is_subscribed(TOPIC_SAMPLE, PRIO_LATE) ||
       mos_topic_is_subscribed(TOPIC_SAMPLE, MOS_AO_INVALID))
    {
        return 261;
    }

    post_before = g_trace_post_count;
    dispatch_before = g_trace_dispatch_count;
    if(!mos_publish(TOPIC_SAMPLE, EVT_PUB, 7u, NULL))
    {
        return 27;
    }
    test_drain();
    if(g_trace_post_count != post_before + 2u)
    {
        fprintf(stderr, "publish post trace mismatch:%u\n", g_trace_post_count - post_before);
        return 29;
    }
    if(g_post_prio[post_before % DISP_LOG_MAX] != lo.ao.prio ||
       g_post_prio[(post_before + 1u) % DISP_LOG_MAX] != hi.ao.prio)
    {
        fprintf(stderr, "publish post order mismatch:%u,%u\n",
                (unsigned)g_post_prio[post_before % DISP_LOG_MAX],
                (unsigned)g_post_prio[(post_before + 1u) % DISP_LOG_MAX]);
        return 291;
    }
    if(g_trace_dispatch_count != dispatch_before + 2u)
    {
        fprintf(stderr, "publish dispatch trace mismatch:%u\n", g_trace_dispatch_count - dispatch_before);
        return 30;
    }
    if(hi.last_pub_dst != hi.ao.prio || lo.last_pub_dst != lo.ao.prio)
    {
        fprintf(stderr, "publish dst mismatch:%u,%u\n",
                (unsigned)hi.last_pub_dst, (unsigned)lo.last_pub_dst);
        return 31;
    }
    if(hi.trace[hi.pos - 1u] != 'P' || lo.trace[lo.pos - 1u] != 'P')
    {
        fprintf(stderr, "publish trace mismatch:%s|%s\n", hi.trace, lo.trace);
        return 32;
    }

    g_managed_acquire_count = 0u;
    g_managed_release_count = 0u;
    if(mos_priv_publish_managed(TOPIC_SAMPLE, EVT_PUB, 8u, NULL,
                                managed_acquire_fail_second, managed_release) ||
       g_managed_acquire_count != 2u || g_managed_release_count != 1u ||
       queued(&hi.ao) != 0u || queued(&lo.ao) != 0u)
    {
        fprintf(stderr, "managed publish retain rollback mismatch\n");
        return 203;
    }

    if(!mos_unsubscribe(&lo.ao, TOPIC_SAMPLE))
    {
        return 33;
    }
    if(mos_topic_is_subscribed(TOPIC_SAMPLE, lo.ao.prio))
    {
        return 331;
    }

    post_before = g_trace_post_count;
    dispatch_before = g_trace_dispatch_count;
    if(!mos_publish(TOPIC_SAMPLE, EVT_PUB, 9u, NULL))
    {
        return 34;
    }
    test_drain();
    if(g_trace_dispatch_count != dispatch_before + 1u)
    {
        fprintf(stderr, "unexpected extra event after unsubscribe\n");
        return 36;
    }
    if(g_trace_post_count != post_before + 1u)
    {
        fprintf(stderr, "unsubscribe post trace mismatch:%u\n", g_trace_post_count - post_before);
        return 37;
    }
    if(hi.last_pub_arg != 9u || lo.last_pub_arg != 7u)
    {
        fprintf(stderr, "unsubscribe delivery mismatch:%s|%s\n", hi.trace, lo.trace);
        return 38;
    }

    overflow_before = g_overflow_count;
    hold = test_hold();
    if(!mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
       !mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
       !mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
       !mos_post(&hi.ao, EVT_LOW, 0u, NULL))
    {
        return 39;
    }
    if(mos_post(&hi.ao, EVT_LOW, 0u, NULL))
    {
        fprintf(stderr, "overflow was not triggered\n");
        return 40;
    }
    if(g_overflow_count != overflow_before + 1u ||
       g_last_overflow_ao != hi.ao.prio ||
       g_last_overflow_sig != EVT_LOW)
    {
        fprintf(stderr, "overflow hook mismatch:%u,%u,%u\n",
                g_overflow_count - overflow_before,
                (unsigned)g_last_overflow_ao,
                (unsigned)g_last_overflow_sig);
        return 41;
    }
    dispatch_before = g_trace_dispatch_count;
    test_flush(hold);
    if(g_trace_dispatch_count != dispatch_before + 4u)
    {
        return 42;
    }

    assert_before = g_assert_count;
    if(mos_hsm_init(&bad_hsm, NULL, 1u, 0u) ||
       g_assert_count != assert_before)
    {
        fprintf(stderr, "invalid HSM init asserted or succeeded\n");
        return 43;
    }
    if(bad_hsm.states != NULL || bad_hsm.state_count != 0u ||
       bad_hsm.current != MOS_STATE_NONE ||
       bad_hsm.initial != MOS_STATE_NONE ||
       bad_hsm.source != MOS_STATE_NONE)
    {
        return 44;
    }

    hold = test_hold();
    if(!mos_defer(&hi.ao, &defer_box, &(mos_evt_t){ EVT_PUB, lo.ao.prio, hi.ao.prio, 55u, &delayed_payload }))
    {
        return 46;
    }
    if(mos_defer_count(&defer_box) != 1u)
    {
        return 47;
    }
    if(!mos_post(&hi.ao, EVT_LOW, 0u, NULL))
    {
        return 48;
    }
    if(!mos_recall(&hi.ao, &defer_box))
    {
        return 49;
    }
    if(mos_defer_count(&defer_box) != 0u)
    {
        return 50;
    }
    test_flush(hold);
    /* recall 回收的事件先于队列里已有的普通事件被处理。 */
    if(hi.trace[hi.pos - 2u] != 'P' || hi.trace[hi.pos - 1u] != 'L' ||
       hi.last_pub_src != lo.ao.prio ||
       hi.last_pub_dst != hi.ao.prio ||
       hi.last_pub_arg != 55u ||
       hi.last_pub_ptr != &delayed_payload)
    {
        fprintf(stderr, "defer recall order/pub mismatch:%s\n", hi.trace);
        return 52;
    }

    /* publish 全有或全无：任一订阅者满则谁都不入队。 */
    {
        uint8_t lo_pos_before;
        unsigned overflow_pub;

        if(!mos_subscribe(&lo.ao, TOPIC_SAMPLE))
        {
            return 55;
        }
        hold = test_hold();
        if(!mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
           !mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
           !mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
           !mos_post(&hi.ao, EVT_LOW, 0u, NULL))
        {
            return 56;
        }
        lo_pos_before = lo.pos;
        overflow_pub = g_overflow_count;
        if(mos_publish(TOPIC_SAMPLE, EVT_PUB, 1u, NULL))
        {
            fprintf(stderr, "publish should fail when one subscriber is full\n");
            return 57;
        }
        if(g_overflow_count != overflow_pub + 1u || queued(&lo.ao) != 0u)
        {
            fprintf(stderr, "publish all-or-nothing mismatch\n");
            return 58;
        }
        test_flush(hold);
        if(lo.pos != lo_pos_before)
        {
            fprintf(stderr, "publish all-or-nothing leaked to lo\n");
            return 59;
        }
    }

    /* 队列满时到期定时器直接丢弃并报告（计数 + 故障位 + overflow 钩子），不在内核内重试。 */
    {
#if MOS_ENABLE_STATS
        mos_stats_t drop_before;
        mos_stats_t drop_after;
#endif
        hold = test_hold();
        if(!mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
           !mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
           !mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
           !mos_post(&hi.ao, EVT_LOW, 0u, NULL))
        {
            return 60;
        }
#if MOS_ENABLE_STATS
        mos_stats_snapshot(&drop_before);
#endif
        if(mos_post_later(&hi.ao, 1u, EVT_TICK, 0u, NULL) == 0u)
        {
            return 61;
        }
        mos_tick_advance(1u);
        if(mos_timer_active_count() != 0u)
        {
            fprintf(stderr, "full-queue timer must be dropped, not retried\n");
            return 62;
        }
#if MOS_ENABLE_STATS
        mos_stats_snapshot(&drop_after);
        if((drop_after.timer_drop_count != drop_before.timer_drop_count + 1u) ||
           ((drop_after.fault_flags & MOS_FAULT_TIMER_DROP) == 0u))
        {
            fprintf(stderr, "timer drop not reported\n");
            return 64;
        }
#endif
        test_flush(hold);
        test_drain();
    }

    /* 非法配置不得占用 AO 槽，也不得改动传入的对象。 */
    {
        uint8_t ao_before = mos_ao_count();
        mos_ao_t tmp_ao;
        mos_ao_t tmp_copy;
        mos_evt_t tmp_q[1];
        mos_hsm_t cycle_hsm;
        mos_ao_cfg_t bad;
        static const mos_state_t cycle_table[3] = {
            MOS_STATE(MOS_HSM_ROOT_PARENT, top_handler),
            MOS_STATE(2u, top_handler),
            MOS_STATE(1u, top_handler)
        };
        static const mos_state_t two_root_table[2] = {
            MOS_STATE(MOS_HSM_ROOT_PARENT, top_handler),
            MOS_STATE(MOS_HSM_ROOT_PARENT, top_handler)
        };
        unsigned i;
#if MOS_MAX_HSM_DEPTH < 255u
        mos_hsm_t deep_hsm;
        mos_state_t deep_table[MOS_MAX_HSM_DEPTH + 1u];
        uint8_t deep_i;
#endif

        memset(&tmp_ao, 0x3C, sizeof(tmp_ao));
        memcpy(&tmp_copy, &tmp_ao, sizeof(tmp_copy));
        for(i = 0u; i < 11u; i++)
        {
            bad = make_cfg(&late, "bad", 4u, tmp_q, 1u);
            switch(i)
            {
                case 0: bad.states = NULL; break;
                case 1: bad.states = cycle_table; bad.state_count = 3u; break;
                case 2: bad.states = two_root_table; bad.state_count = 2u; break;
                case 3: bad.initial = S_COUNT; break;
                case 4: bad.prio = 0u; break;
                case 5: bad.prio = (uint8_t)(MOS_MAX_AO + 1u); break;
                case 6: bad.prio = 4u; bad.pthre = 3u; break;
                case 7: bad.pthre = (uint8_t)(MOS_MAX_AO + 1u); break;
                case 8: bad.queue_size = 0u; break;
                case 9: bad.queue_buf = NULL; break;
                default: bad.state_count = 0u; break;
            }
            if(mos_ao_init(&tmp_ao, &bad) || memcmp(&tmp_ao, &tmp_copy, sizeof(tmp_ao)) != 0 ||
               mos_ao_count() != ao_before)
            {
                fprintf(stderr, "invalid ao cfg #%u was accepted or changed state\n", i);
                return 71;
            }
        }
        if(mos_ao_init(NULL, &cfg) || mos_ao_init(&tmp_ao, NULL))
        {
            return 72;
        }
        memset(&cycle_hsm, 0, sizeof(cycle_hsm));
        if(mos_hsm_init(&cycle_hsm, cycle_table, 3u, 1u))
        {
            fprintf(stderr, "cyclic hsm table was accepted\n");
            return 73;
        }
#if MOS_MAX_HSM_DEPTH < 255u
        memset(&deep_hsm, 0, sizeof(deep_hsm));
        for(deep_i = 0u; deep_i <= MOS_MAX_HSM_DEPTH; deep_i++)
        {
            deep_table[deep_i].parent = (deep_i == 0u) ? MOS_HSM_ROOT_PARENT : (uint8_t)(deep_i - 1u);
            deep_table[deep_i].on_event = top_handler;
        }
        if(mos_hsm_init(&deep_hsm, deep_table, (uint8_t)(MOS_MAX_HSM_DEPTH + 1u),
                        MOS_MAX_HSM_DEPTH))
        {
            fprintf(stderr, "over-depth hsm table was accepted\n");
            return 74;
        }
#endif
    }

    /* 第三个 AO 在运行期注册并延迟启动，pthre 默认等于 prio，显式 pthre 保存原值。 */
    cfg = make_cfg(&late, "late", PRIO_LATE, late_q, 4u);
    cfg.pthre = PRIO_HI;
    if(!mos_ao_init(&late.ao, &cfg) || late.ao.pthre != PRIO_HI || hi.ao.pthre != PRIO_HI ||
       lo.ao.pthre != PRIO_LO)
    {
        return 75;
    }
    if(!mos_ao_snapshot(1u, &snap) || snap.prio != PRIO_LATE || snap.pthre != PRIO_HI ||
       snap.started != 0u || mos_ao_count() != 3u)
    {
        return 76;
    }
    if(!mos_start() || !mos_ao_snapshot(1u, &snap) || snap.started == 0u ||
       strcmp(late.trace, "TIi") != 0)
    {
        return 77;
    }

    hi.last_pub_src = 0x12u;
    if(!mos_post(&hi.ao, EVT_SRC_PROBE, 0u, NULL))
    {
        return 80;
    }
    test_drain();
    if(hi.last_pub_src != hi.ao.prio || hi.last_pub_arg != 77u ||
       g_current_mismatch != 0u || mos_current_ao() != NULL)
    {
        fprintf(stderr, "task src stamp mismatch:%u\n", (unsigned)hi.last_pub_src);
        return 82;
    }
    mos_isr_enter();
    if(!mos_post_isr(&hi.ao, EVT_PUB, 88u, NULL))
    {
        return 83;
    }
    mos_isr_exit();
    test_drain();
    if(hi.last_pub_src != MOS_AO_ISR || !MOS_EVT_SRC_IS_ISR(hi.last_pub_src) ||
       MOS_EVT_SRC_IS_AO(hi.last_pub_src))
    {
        fprintf(stderr, "isr src stamp mismatch:%u\n", (unsigned)hi.last_pub_src);
        return 85;
    }
    if(!mos_post(&hi.ao, EVT_PUB, 99u, NULL))
    {
        return 86;
    }
    test_drain();
    if(hi.last_pub_src != MOS_AO_INVALID)
    {
        fprintf(stderr, "idle src stamp mismatch:%u\n", (unsigned)hi.last_pub_src);
        return 88;
    }
    hi.last_pub_src = 0x12u;
    if(!mos_post(&hi.ao, EVT_SRC_LATER, 0u, NULL))
    {
        return 89;
    }
    test_drain();
    mos_tick_advance(2u);
    test_drain();
    if(hi.last_pub_src != hi.ao.prio || hi.last_pub_arg != 66u ||
       !MOS_EVT_SRC_IS_AO(hi.last_pub_src))
    {
        fprintf(stderr, "delayed src stamp mismatch:%u\n", (unsigned)hi.last_pub_src);
        return 92;
    }

    /* ENTRY/EXIT/INIT 中嵌套迁移必须被拒绝，重复 start 也不能再次执行入口链。 */
    assert_before = g_assert_count;
    g_transition_during_entry = 1u;
    g_transition_during_exit = 1u;
    g_transition_during_init = 1u;
    if(!mos_post(&hi.ao, EVT_SELF, 0u, NULL))
    {
        return 93;
    }
    test_drain();
    if((g_assert_count != assert_before + 3u) ||
       (mos_ao_state(&hi.ao) != S_RUN))
    {
        fprintf(stderr, "nested lifecycle transition was not rejected\n");
        return 94;
    }
    assert_before = g_assert_count;
    entry_before = g_trace_entry_count;
    if(mos_hsm_start(&hi.ao, &hi.ao.hsm) || (g_assert_count != assert_before + 1u) ||
       (g_trace_entry_count != entry_before) || (mos_ao_state(&hi.ao) != S_RUN))
    {
        fprintf(stderr, "duplicate hsm start was not rejected\n");
        return 95;
    }

    assert_before = g_assert_count;
    if(mos_hsm_transition(&hi.ao, S_COUNT) ||
       (g_assert_count != assert_before + 1u) ||
       (mos_ao_state(&hi.ao) != S_RUN))
    {
        fprintf(stderr, "invalid transition did not report failure\n");
        return 200;
    }

    assert_before = g_assert_count;
    mos_hsm_dispatch(&hi.ao, &hi.ao.hsm,
                     &(mos_evt_t){ EVT_REENTER, MOS_AO_INVALID, hi.ao.prio, 0u, NULL });
    if((g_assert_count != assert_before + 1u) ||
       ((hi.ao.hsm.flags & MOS_HSM_F_DISPATCHING) != 0u) ||
       (mos_ao_state(&hi.ao) != S_RUN))
    {
        fprintf(stderr, "recursive dispatch was not rejected\n");
        return 201;
    }

    /* ISR 满队必须留下粘滞诊断；定时器达到重试上限后必须释放槽位。 */
    hold = test_hold();
    {
        mos_stats_t stats_before;
        mos_stats_t stats_after;

        if(!mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
           !mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
           !mos_post(&hi.ao, EVT_LOW, 0u, NULL) ||
           !mos_post(&hi.ao, EVT_LOW, 0u, NULL))
        {
            return 96;
        }
        mos_stats_snapshot(&stats_before);
        mos_isr_enter();
        if(mos_post_isr(&hi.ao, EVT_HIGH, 0u, NULL))
        {
            fprintf(stderr, "full ISR post unexpectedly succeeded\n");
            return 97;
        }
        mos_isr_exit();
        if(mos_post_later(&hi.ao, 1u, EVT_TICK, 0u, NULL) == 0u)
        {
            return 98;
        }
        mos_tick_advance(1u);
        mos_stats_snapshot(&stats_after);
        if((mos_timer_active_count() != 0u) ||
           (stats_after.isr_overflow_count <= stats_before.isr_overflow_count) ||
           (stats_after.timer_drop_count != stats_before.timer_drop_count + 1u) ||
           ((stats_after.fault_flags & (MOS_FAULT_QUEUE_OVERFLOW |
                                        MOS_FAULT_ISR_OVERFLOW |
                                        MOS_FAULT_TIMER_DROP)) !=
            (MOS_FAULT_QUEUE_OVERFLOW | MOS_FAULT_ISR_OVERFLOW |
             MOS_FAULT_TIMER_DROP)))
        {
            fprintf(stderr, "bounded timer/ISR overflow diagnostics mismatch\n");
            return 99;
        }
    }

    /* defer/recall 满队同样必须设置通用满队故障位，并保留待回收事件（hi 队列此时仍是满的）。 */
    {
        mos_stats_t stats;

        mos_stats_reset();
        if(!mos_defer_init(&defer_box, defer_q, 2u) ||
           !mos_defer(&hi.ao, &defer_box,
                      &(mos_evt_t){ EVT_LOW, lo.ao.prio, hi.ao.prio, 0u, NULL }) ||
           !mos_defer(&hi.ao, &defer_box,
                      &(mos_evt_t){ EVT_HIGH, lo.ao.prio, hi.ao.prio, 0u, NULL }) ||
           mos_defer(&hi.ao, &defer_box,
                     &(mos_evt_t){ EVT_PUB, lo.ao.prio, hi.ao.prio, 0u, NULL }))
        {
            fprintf(stderr, "defer full-queue setup mismatch\n");
            return 101;
        }
        mos_stats_snapshot(&stats);
        if((stats.post_fail_count != 1u) ||
           ((stats.fault_flags & MOS_FAULT_QUEUE_OVERFLOW) == 0u) ||
           (stats.last_overflow_ao != hi.ao.prio) ||
           (stats.last_overflow_sig != EVT_PUB))
        {
            fprintf(stderr, "defer overflow diagnostics mismatch\n");
            return 102;
        }

        if(!mos_defer_init(&defer_box, defer_q, 2u) ||
           !mos_defer(&hi.ao, &defer_box,
                      &(mos_evt_t){ EVT_PUB, lo.ao.prio, hi.ao.prio, 0u, NULL }) ||
           mos_recall(&hi.ao, &defer_box))
        {
            fprintf(stderr, "recall full-queue setup mismatch\n");
            return 103;
        }
        mos_stats_snapshot(&stats);
        if((mos_defer_count(&defer_box) != 1u) ||
           (stats.post_fail_count != 2u) ||
           ((stats.fault_flags & MOS_FAULT_QUEUE_OVERFLOW) == 0u) ||
           (stats.last_overflow_ao != hi.ao.prio) ||
           (stats.last_overflow_sig != EVT_PUB))
        {
            fprintf(stderr, "recall overflow diagnostics mismatch\n");
            return 104;
        }
    }
    test_flush(hold);

    if(g_progress_count == 0u)
    {
        fprintf(stderr, "progress hook was not called\n");
        return 100;
    }

    puts("mos selftest ok");
    return 0;
}
