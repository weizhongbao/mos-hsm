/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖启动、保留信号、迁移语义、定时器重试与 tickless 调度；COOP、PREEMPT 共用。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT  *       mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/tests/mos_semantics_selftest.c
 * 另需链接 mos/mos_pool.c mos/mos_ref.c（保留信号对 mos_ref_publish 也要被拒绝）
 * TICKLESS：额外加 -DMOS_ENABLE_TICKLESS=1
 */
#include "mos.h"
#include "mos_internal.h"
#include "mos_ref.h"
#include "mos_test_util.h"

#include <stdio.h>
#include <string.h>

enum
{
    SIG_EVENT = 1u,
    SIG_TRANSITION = 2u
};

enum
{
    STATE_ROOT = 0u,
    STATE_SUPER,
    STATE_LEAF,
    STATE_LEAF_ALT,
    STATE_COUNT
};

enum
{
    CASE_SELF = 1u,
    CASE_SUPER_SELF,
    CASE_SUPER_CHILD,
    CASE_CHILD,
    CASE_ROOT_SELF,
    CASE_TWO,
    CASE_UP
};

static unsigned g_assert_count;
static unsigned g_event_count;
static unsigned g_overflow_count;
static mos_ao_t *g_start_peer;
static bool g_start_peer_ok;

void mos_on_overflow(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    g_overflow_count++;
}
static unsigned g_entry_count;
static uint8_t g_case;
static char g_trace[64];
static uint8_t g_trace_len;

/* 断言钩子：统计断言次数，用于验证非法操作被断言拦截。 */
void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    g_assert_count++;
}

#if MOS_ENABLE_TICKLESS
/* tickless 空闲钩子：覆盖弱符号，测试不需要空闲动作，置空即可。 */
void mos_tickless_idle_hook(void)
{
}
#endif

#define CHECK(expr_) \
    do { \
        if(!(expr_)) \
        { \
            fprintf(stderr, "check failed at %s:%d: %s\n", __FILE__, __LINE__, #expr_); \
            return false; \
        } \
    } while(0)

/* 向迁移轨迹缓冲追加 "动作+状态号" 两个字符，容量满时丢弃。 */
static void trace_state(char action, uint8_t state)
{
    if((uint8_t)(g_trace_len + 2u) < sizeof(g_trace))
    {
        g_trace[g_trace_len++] = action;
        g_trace[g_trace_len++] = (char)('0' + state);
        g_trace[g_trace_len] = '\0';
    }
}

/* 简单计数状态处理：分别统计 ENTRY 与用户事件到达次数。 */
static mos_evt_rc_t start_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    if(evt->sig == MOS_SIG_ENTRY)
    {
        g_entry_count++;
    }
    else if(evt->sig == SIG_EVENT)
    {
        g_event_count++;
    }
    return MOS_EVT_IGNORED;
}

/* 注册一个 AO：统一用 mos_ao_cfg_t 描述，prio 即 AO 标识。 */
static bool init_ao(mos_ao_t *ao, const char *name, uint8_t prio, mos_evt_t *queue,
                    uint8_t qsize, const mos_state_t *states, uint8_t count, uint8_t initial)
{
    mos_ao_cfg_t cfg;

    memset(&cfg, 0, sizeof(cfg));
    cfg.name = name;
    cfg.queue_buf = queue;
    cfg.queue_size = qsize;
    cfg.states = states;
    cfg.state_count = count;
    cfg.initial = initial;
    cfg.prio = prio;
    if(!mos_ao_init(ao, &cfg))
    {
        return false;
    }
    mos_priv_ao_accept(ao);
    return true;
}

static const mos_state_t g_start_table[] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, start_handler)
};

/* 根状态：记录 ENTRY/EXIT 轨迹，INIT 迁移到 SUPER，
 * CASE_ROOT_SELF 时对 SIG_TRANSITION 做自迁移。 */
static mos_evt_rc_t root_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == MOS_SIG_ENTRY)
    {
        trace_state('E', STATE_ROOT);
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_EXIT)
    {
        trace_state('X', STATE_ROOT);
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_INIT)
    {
        (void)mos_hsm_transition(ao, STATE_SUPER);
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_TRANSITION && g_case == CASE_ROOT_SELF)
    {
        (void)mos_hsm_transition(ao, STATE_ROOT);
        return MOS_EVT_OK;
    }
    return MOS_EVT_SUPER;
}

/* SUPER 状态：记录 ENTRY/EXIT 轨迹，INIT 迁移到 LEAF，
 * SIG_TRANSITION 按用例做自迁移或迁移到兄弟子状态 LEAF_ALT。 */
static mos_evt_rc_t super_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == MOS_SIG_ENTRY)
    {
        trace_state('E', STATE_SUPER);
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_EXIT)
    {
        trace_state('X', STATE_SUPER);
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_INIT)
    {
        (void)mos_hsm_transition(ao, STATE_LEAF);
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_TRANSITION)
    {
        if(g_case == CASE_SUPER_SELF)
        {
            (void)mos_hsm_transition(ao, STATE_SUPER);
            return MOS_EVT_OK;
        }
        if(g_case == CASE_SUPER_CHILD)
        {
            (void)mos_hsm_transition(ao, STATE_LEAF_ALT);
            return MOS_EVT_OK;
        }
    }
    return MOS_EVT_SUPER;
}

/* LEAF 状态：记录 ENTRY/EXIT 轨迹，SIG_TRANSITION 按用例触发
 * 自迁移、兄弟迁移、向上迁移或一次事件内连续两次迁移。 */
static mos_evt_rc_t leaf_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == MOS_SIG_ENTRY)
    {
        trace_state('E', STATE_LEAF);
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_EXIT)
    {
        trace_state('X', STATE_LEAF);
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_TRANSITION)
    {
        if(g_case == CASE_SELF)
        {
            (void)mos_hsm_transition(ao, STATE_LEAF);
            return MOS_EVT_OK;
        }
        if(g_case == CASE_CHILD)
        {
            (void)mos_hsm_transition(ao, STATE_LEAF_ALT);
            return MOS_EVT_OK;
        }
        if(g_case == CASE_UP)
        {
            (void)mos_hsm_transition(ao, STATE_SUPER);
            return MOS_EVT_OK;
        }
        if(g_case == CASE_TWO)
        {
            (void)mos_hsm_transition(ao, STATE_LEAF_ALT);
            (void)mos_hsm_transition(ao, STATE_LEAF);
            return MOS_EVT_OK;
        }
    }
    return MOS_EVT_SUPER;
}

/* LEAF_ALT 状态：仅记录 ENTRY/EXIT 轨迹，其余事件忽略。 */
static mos_evt_rc_t leaf_alt_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    if(evt->sig == MOS_SIG_ENTRY)
    {
        trace_state('E', STATE_LEAF_ALT);
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_EXIT)
    {
        trace_state('X', STATE_LEAF_ALT);
        return MOS_EVT_OK;
    }
    return MOS_EVT_IGNORED;
}

static const mos_state_t g_transition_table[STATE_COUNT] = {
    [STATE_ROOT] = MOS_STATE(MOS_HSM_ROOT_PARENT, root_handler),
    [STATE_SUPER] = MOS_STATE(STATE_ROOT, super_handler),
    [STATE_LEAF] = MOS_STATE(STATE_SUPER, leaf_handler),
    [STATE_LEAF_ALT] = MOS_STATE(STATE_SUPER, leaf_alt_handler)
};

/* 验证启动门控：AO 注册后默认未启动，启动前的投递/装载一律被拒绝并置故障位，
 * 不会留到启动后；启动后正常入队，停止后再次拒绝。 */
static bool test_start_gate(void)
{
    mos_ao_t ao;
    mos_evt_t queue[2];
    mos_ao_cfg_t cfg;
    mos_sched_status_t hold;
#if MOS_ENABLE_STATS
    mos_stats_t st;
#endif

    CHECK(mos_init());
    g_event_count = 0u;
    g_entry_count = 0u;
    memset(&cfg, 0, sizeof(cfg));
    cfg.name = "start";
    cfg.queue_buf = queue;
    cfg.queue_size = 2u;
    cfg.states = g_start_table;
    cfg.state_count = 1u;
    cfg.prio = 1u;
    CHECK(mos_ao_init(&ao, &cfg));
    CHECK(!mos_post(&ao, SIG_EVENT, 0u, NULL));
    CHECK(!mos_post_latest(&ao, SIG_EVENT, 0u, NULL));
    CHECK(mos_post_later(&ao, 1u, SIG_EVENT, 0u, NULL) == 0u);
    CHECK(ao.queue.count == 0u);
    CHECK(mos_timer_active_count() == 0u);
#if MOS_ENABLE_STATS
    mos_stats_snapshot(&st);
    CHECK((st.fault_flags & MOS_FAULT_POST_STOPPED) != 0u);
    CHECK((st.fault_flags & MOS_FAULT_QUEUE_OVERFLOW) == 0u);
#endif
    CHECK(!mos_run_once());
    CHECK(g_entry_count == 0u);

    /* 持调度锁启动：PREEMPT 下投递后不会立即分发，两种内核行为一致。 */
    hold = test_hold();
    CHECK(mos_start());
    CHECK(g_entry_count == 1u);
    CHECK(mos_post(&ao, SIG_EVENT, 0u, NULL));
    CHECK(g_event_count == 0u);
    CHECK(ao.queue.count == 1u);
    test_flush(hold);
    CHECK(g_event_count == 1u);
    CHECK(ao.queue.count == 0u);

    CHECK(mos_ao_stop(&ao));
    CHECK(!mos_post(&ao, SIG_EVENT, 0u, NULL));
    CHECK(ao.queue.count == 0u);
    return true;
}

/* 高优先级 AO 在 ENTRY 里给同一批尚未执行 ENTRY 的低优先级 AO 投递：
 * mos_start 先给整批置启动标记，因此投递成功，事件在低优先级 AO 启动后处理。 */
static mos_evt_rc_t peer_entry_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    if((evt->sig == MOS_SIG_ENTRY) && (g_start_peer != NULL))
    {
        g_start_peer_ok = mos_post(g_start_peer, SIG_EVENT, 0u, NULL);
    }
    return MOS_EVT_IGNORED;
}

static const mos_state_t g_peer_table[] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, peer_entry_handler)
};

static bool test_start_batch_peer_post(void)
{
    mos_ao_t hi;
    mos_ao_t lo;
    mos_evt_t qh[2];
    mos_evt_t ql[2];
    mos_ao_cfg_t cfg;
    mos_sched_status_t hold;

    CHECK(mos_init());
    g_event_count = 0u;
    memset(&cfg, 0, sizeof(cfg));
    cfg.name = "hi";
    cfg.queue_buf = qh;
    cfg.queue_size = 2u;
    cfg.states = g_peer_table;
    cfg.state_count = 1u;
    cfg.prio = 2u;
    CHECK(mos_ao_init(&hi, &cfg));
    cfg.name = "lo";
    cfg.queue_buf = ql;
    cfg.states = g_start_table;
    cfg.prio = 1u;
    CHECK(mos_ao_init(&lo, &cfg));
    g_start_peer = &lo;
    g_start_peer_ok = false;
    hold = test_hold();
    CHECK(mos_start());
    g_start_peer = NULL;
    CHECK(g_start_peer_ok);
    CHECK(lo.queue.count == 1u);
    test_flush(hold);
    CHECK(lo.queue.count == 0u);
    CHECK(g_event_count == 1u);
    return true;
}

/* 验证保留信号（CANCELLED/ENTRY/EXIT/INIT）被所有投递路径拒绝，
 * 而普通用户信号（0xFFFB）可正常投递。 */
static bool test_reserved_signals(void)
{
    mos_ao_t ao;
    mos_evt_t queue[4];
    mos_sig_t reserved[] = {
        MOS_SIG_CANCELLED,
        MOS_SIG_ENTRY,
        MOS_SIG_EXIT,
        MOS_SIG_INIT
    };
    uint8_t i;
#if MOS_ENABLE_DEFER
    mos_defer_t defer;
    mos_evt_t defer_queue[2];
    mos_evt_t evt;
#endif

    CHECK(mos_init());
    CHECK(init_ao(&ao, "signals", 1u, queue, 4u, g_start_table, 1u, 0u));
#if MOS_ENABLE_PUBSUB
    CHECK(mos_subscribe(&ao, 0u));
#endif
#if MOS_ENABLE_DEFER
    CHECK(mos_defer_init(&defer, defer_queue, 2u));
#endif

    for(i = 0u; i < (uint8_t)(sizeof(reserved) / sizeof(reserved[0])); i++)
    {
        mos_sig_t sig = reserved[i];

        CHECK(!mos_post(&ao, sig, 0u, NULL));
        CHECK(!mos_post_isr(&ao, sig, 0u, NULL));
        CHECK(!mos_notify_isr_once(&ao, sig, 0u, NULL));
#if MOS_ENABLE_PUBSUB
        CHECK(!mos_publish(0u, sig, 0u, NULL));
        CHECK(!mos_ref_publish(0u, sig, 0u, NULL));
#endif
        CHECK(mos_post_later(&ao, 0u, sig, 0u, NULL) == 0u);
#if MOS_ENABLE_DEFER
        memset(&evt, 0, sizeof(evt));
        evt.sig = sig;
        CHECK(!mos_defer(&ao, &defer, &evt));
        CHECK(mos_defer_count(&defer) == 0u);
#endif
        CHECK(ao.queue.count == 0u);
    }

    CHECK(mos_post(&ao, 0xFFFBu, 0u, NULL));
    CHECK(ao.queue.count == 1u);
    return true;
}

/* 运行一次迁移用例：启动 HSM 后投递 SIG_TRANSITION，
 * 比对 ENTRY/EXIT 轨迹串与期望序列。 */
static bool transition_case(uint8_t test_case, const char *expected)
{
    mos_ao_t ao;
    mos_evt_t queue[2];

    CHECK(mos_init());
    CHECK(init_ao(&ao, "transition", 1u, queue, 2u, g_transition_table, STATE_COUNT, STATE_ROOT));
    g_case = test_case;
    CHECK(mos_start());
    g_trace_len = 0u;
    g_trace[0] = '\0';
    CHECK(mos_post(&ao, SIG_TRANSITION, 0u, NULL));
    test_drain();
    CHECK(strcmp(g_trace, expected) == 0);
    return true;
}

/* 验证各种迁移形态的 ENTRY/EXIT 序列：自迁移、父级自迁移、
 * 兄弟迁移、跨级迁移到根、单次事件双迁移和向上迁移。 */
static bool test_transitions(void)
{
    CHECK(transition_case(CASE_SELF, "X2E2"));
    CHECK(transition_case(CASE_SUPER_SELF, "X2X1E1E2"));
    CHECK(transition_case(CASE_SUPER_CHILD, "X2E3"));
    CHECK(transition_case(CASE_CHILD, "X2E3"));
    CHECK(transition_case(CASE_ROOT_SELF, "X2X1X0E0E1E2"));
    CHECK(transition_case(CASE_TWO, "X2E3X3E2"));
    CHECK(transition_case(CASE_UP, "X2X1E1E2"));
    return true;
}

/* 验证到期定时器遇满队不重试：首次到期即丢弃、释放槽、计数并置故障位，
 * 由 mos_on_overflow 暴露给应用。 */
static bool test_timer_retry_by_time(void)
{
    mos_ao_t ao;
    mos_evt_t queue[1];
    mos_stats_t before;
    mos_stats_t after;
    mos_timer_id_t id;

    CHECK(mos_init());
    CHECK(init_ao(&ao, "drop", 1u, queue, 1u, g_start_table, 1u, 0u));
    CHECK(mos_ao_start(&ao));
    {
        mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);

        CHECK(mos_post(&ao, SIG_EVENT, 0u, NULL));
        mos_stats_snapshot(&before);
        id = mos_post_later(&ao, 0u, SIG_EVENT, 0u, NULL);
        CHECK(id != 0u);
        g_overflow_count = 0u;
        mos_tick_advance(0u);
        mos_stats_snapshot(&after);
        CHECK(g_overflow_count == 1u);
        CHECK(after.timer_drop_count == before.timer_drop_count + 1u);
        CHECK((after.fault_flags & MOS_FAULT_TIMER_DROP) != 0u);
        CHECK(mos_timer_active_count() == 0u);
        CHECK(!mos_time_cancel(id));
        mos_sched_unlock(lock);
    }
    return true;
}

/* 验证定时器到期投递撞上满队列时按普通队列溢出统计，
 * 不误报为 ISR 溢出。 */
static bool test_timer_overflow_context(void)
{
    mos_ao_t ao;
    mos_evt_t queue[1];
    mos_stats_t before;
    mos_stats_t after;

    CHECK(mos_init());
    CHECK(init_ao(&ao, "overflow", 1u, queue, 1u, g_start_table, 1u, 0u));
    CHECK(mos_post(&ao, SIG_EVENT, 0u, NULL));
    mos_stats_snapshot(&before);
    CHECK(mos_post_later(&ao, 0u, SIG_EVENT, 0u, NULL) != 0u);
    mos_tick_advance(1u);
    mos_stats_snapshot(&after);
    CHECK(after.isr_overflow_count == before.isr_overflow_count);
    CHECK(after.post_fail_count == before.post_fail_count + 1u);
    CHECK((after.fault_flags & MOS_FAULT_ISR_OVERFLOW) == 0u);
    CHECK((after.fault_flags & MOS_FAULT_QUEUE_OVERFLOW) != 0u);
    return true;
}

/* 断言 mos_hsm_init 对给定参数失败、不触发断言且输出状态被复位。 */
static bool check_hsm_init_failure(mos_hsm_t *hsm,
                                   const mos_state_t *states,
                                   uint8_t state_count,
                                   uint8_t initial)
{
    unsigned assertions = g_assert_count;

    if(!mos_hsm_init(hsm, states, state_count, initial))
    {
        if(hsm != NULL &&
           (hsm->current != MOS_STATE_NONE ||
            hsm->initial != MOS_STATE_NONE ||
            hsm->source != MOS_STATE_NONE))
        {
            return false;
        }
    }
    else
    {
        return false;
    }
    return g_assert_count == assertions;
}

/* 验证 mos_hsm_init 各类非法参数（NULL hsm/表、count 为 0、
 * initial 越界、表首项非根父）均静默失败。 */
static bool test_hsm_init_errors(void)
{
    mos_hsm_t hsm;
    const mos_state_t invalid_table[] = {
        MOS_STATE(0u, start_handler)
    };

    memset(&hsm, 0xA5, sizeof(hsm));
    CHECK(check_hsm_init_failure(NULL, g_start_table, 1u, 0u));
    CHECK(check_hsm_init_failure(&hsm, NULL, 1u, 0u));
    CHECK(check_hsm_init_failure(&hsm, g_start_table, 0u, 0u));
    CHECK(check_hsm_init_failure(&hsm, g_start_table, 1u, 1u));
    CHECK(check_hsm_init_failure(&hsm, invalid_table, 1u, 0u));
    return true;
}

/* 验证 mos_idle_timeout：未启动 AO 的排队事件不阻止休眠，
 * 已启动 AO 有待分发事件时报告 0，排空后恢复超时值。 */
static bool test_tickless_dispatchable(void)
{
#if MOS_ENABLE_TICKLESS
    mos_ao_t ao;
    mos_evt_t queue[2];
    mos_sched_status_t hold;

    /* 已注册但未启动的 AO 不可分发，排队事件不应阻止休眠。 */
    CHECK(mos_init());
    CHECK(init_ao(&ao, "plain", 1u, queue, 2u, g_start_table, 1u, 0u));
    CHECK(mos_post(&ao, SIG_EVENT, 0u, NULL));
    CHECK(mos_idle_timeout(100u) != 0u);

    /* 已启动的 AO 有排队事件就必须报告 0。 */
    CHECK(mos_init());
    CHECK(init_ao(&ao, "started", 1u, queue, 2u, g_start_table, 1u, 0u));
    CHECK(mos_start());
    hold = test_hold();
    CHECK(mos_post(&ao, SIG_EVENT, 0u, NULL));
    CHECK(mos_idle_timeout(100u) == 0u);
    test_flush(hold);
    CHECK(mos_idle_timeout(100u) == 100u);
#endif
    return true;
}

/* 主测试：依次运行启动门控、保留信号、迁移序列、定时器重试、
 * 定时器溢出上下文、HSM 初始化错误和 tickless 可分发性七组用例。 */
int main(void)
{
    if(!test_start_gate() ||
       !test_start_batch_peer_post() ||
       !test_reserved_signals() ||
       !test_transitions() ||
       !test_timer_retry_by_time() ||
       !test_timer_overflow_context() ||
       !test_hsm_init_errors() ||
       !test_tickless_dispatchable())
    {
        return 1;
    }
    printf("mos_semantics_selftest PASS (asserts=%u, tickless=%u)\n",
           g_assert_count, (unsigned)MOS_ENABLE_TICKLESS);
    return 0;
}
