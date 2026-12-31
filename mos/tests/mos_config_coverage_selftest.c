/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 配置开关与公开 API 边界覆盖；COOP、PREEMPT 共用，配合 mos/tests/run_all.sh 或手动传入不同配置宏运行。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT \
 *       mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/tests/mos_config_coverage_selftest.c
 * PREEMPT 下 post 会立即运行目标 AO，因此全程持调度锁攒事件，用 run_events(n) 临时放行，
 * 并按 trace_dispatch 计数断言“本轮恰好处理了 n 个事件”，COOP/PREEMPT 语义一致。
 * 内部函数不再重复校验参数，所以不再做“篡改队列/表指针”类的注入用例；
 * 仍保留对公开 API 的参数、状态、边界的全部覆盖。
 */
#include "mos_internal.h"
#include "mos_test_util.h"

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#if MOS_MAX_AO < 3u
#error "this test needs MOS_MAX_AO >= 3"
#endif

#define CHECK(expr_) do { if(!(expr_)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr_); \
    return 1; \
} } while(0)

enum
{
    SIG_WORK = 1u,
    SIG_NEST,
    SIG_DEFERRED,
    SIG_TIMER,
    SIG_PUBLISHED,
    SIG_OTHER
};

static uint8_t s_events;
#if MOS_ENABLE_PUBSUB
static uint8_t s_acquire_calls;
static uint8_t s_release_calls;
#endif
static uint8_t s_nested_post_ok;
static uint8_t s_asserts;
static uint8_t s_transition_on_entry;
static uint8_t s_transition_on_exit;
static uint8_t s_transition_on_init;
static uint8_t s_init_transition_ok;
static uint8_t s_hsm_context_seen;
static uint8_t s_ao_context_seen;
static mos_sig_t s_last_sig;
static mos_ao_id_t s_last_src;
static jmp_buf s_run_env;
static uint8_t s_stop_run;
static unsigned s_dispatched;      /* trace_dispatch 计数：每分发一个事件加一 */
static mos_sched_status_t s_hold;  /* 全程持有的调度锁（COOP 下为空操作） */

#if MOS_ENABLE_PUBSUB
/* 受管事件 acquire 回调：第二次调用返回 false，用于覆盖获取失败分支。 */
static bool acquire_fails_second(void *payload)
{
    (void)payload;
    s_acquire_calls++;
    return s_acquire_calls != 2u;
}

/* 受管事件 release 回调：仅计数调用次数以验证释放配对。 */
static void release_count(void *payload)
{
    (void)payload;
    s_release_calls++;
}
#endif

/* 队列事件更新回调：用 ctx 指向的值覆盖事件 arg。 */
static void update_event(mos_evt_t *evt, void *ctx)
{
    evt->arg = *(uint32_t *)ctx;
}

/* 空闲钩子：借助 s_stop_run 控制，在 mos_run 空闲时 longjmp 跳出主循环。 */
void mos_idle_hook(void)
{
    if(s_stop_run == 2u)
    {
        s_stop_run = 1u; /* 第一次空闲正常返回，让 mos_run 继续循环；第二次再跳出 */
        return;
    }
    if(s_stop_run != 0u)
    {
        s_stop_run = 0u;
        longjmp(s_run_env, 1);
    }
}

/* 事件分发追踪钩子：统计已分发的事件个数。 */
void mos_trace_dispatch(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    s_dispatched++;
}

/* 断言钩子：统计断言触发次数，用于验证非法操作被断言拦截。 */
void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    s_asserts++;
}

#if MOS_ENABLE_TICKLESS
/* tickless 空闲钩子：直接转调 mos_idle_hook 以复用跳出逻辑。 */
void mos_tickless_idle_hook(void)
{
    mos_idle_hook();
}
#endif

/* 处理当前所有排队事件并断言恰好处理了 n 个。
 * COOP 循环 mos_run_once；PREEMPT 临时放行调度锁，激活链会把可运行事件全部处理完。 */
static bool run_events(unsigned n)
{
    unsigned before = s_dispatched;

#if MOS_KERNEL == MOS_KERNEL_COOP
    while(mos_run_once())
    {
    }
#else
    mos_sched_unlock(s_hold);
    s_hold = mos_sched_lock(MOS_MAX_AO);
#endif
    return (s_dispatched - before) == n;
}

/* ISR 上下文投递的封装：PREEMPT 要求 post_isr/notify_isr_once 处于 isr_enter/exit 之间。 */
static bool isr_post(mos_ao_t *ao, mos_sig_t sig, uint32_t arg)
{
    bool ok;

    mos_isr_enter();
    ok = mos_post_isr(ao, sig, arg, NULL);
    mos_isr_exit();
    return ok;
}

/* ISR 上下文 notify 的封装：PREEMPT 要求 notify_isr_once 处于 isr_enter/exit 之间。 */
static bool isr_notify(mos_ao_t *ao, mos_sig_t sig, uint32_t arg)
{
    bool ok;

    mos_isr_enter();
    ok = mos_notify_isr_once(ao, sig, arg, NULL);
    mos_isr_exit();
    return ok;
}

/* 通用测试状态处理：记录上下文可见性与收到的事件，并按需
 * 在 ENTRY/EXIT/INIT 中触发迁移、在 SIG_NEST 中嵌套投递。 */
static mos_evt_rc_t state_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(mos_current_hsm() != NULL)
    {
        s_hsm_context_seen = 1u;
    }
    if(mos_current_ao() == ao)
    {
        s_ao_context_seen = 1u;
    }
    if(evt->sig == MOS_SIG_ENTRY && s_transition_on_entry != 0u)
    {
        s_transition_on_entry = 0u;
        (void)mos_hsm_transition(ao, 0u);
    }
    if(evt->sig == MOS_SIG_EXIT && s_transition_on_exit != 0u)
    {
        s_transition_on_exit = 0u;
        (void)mos_hsm_transition(ao, 0u);
    }
    if(evt->sig == MOS_SIG_INIT && s_transition_on_init != 0u)
    {
        s_transition_on_init = 0u;
        (void)mos_hsm_transition(ao, 0u);
    }
    if(evt->sig == SIG_NEST)
    {
        s_nested_post_ok = mos_post(ao, SIG_WORK, 0u, NULL) ? 1u : 0u;
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_WORK || evt->sig == SIG_DEFERRED ||
       evt->sig == SIG_TIMER || evt->sig == SIG_PUBLISHED)
    {
        s_events++;
        s_last_sig = evt->sig;
        s_last_src = evt->src;
    }
    return MOS_EVT_OK;
}

static const mos_state_t s_states[] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, state_handler)
};
static const mos_state_t s_null_handler_states[] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, NULL)
};
static const mos_state_t s_bad_parent[] = {
    MOS_STATE(1u, state_handler)
};
static const mos_state_t s_bad_chain[] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, state_handler),
    MOS_STATE(1u, state_handler)
};
static const mos_state_t s_no_root[] = {
    MOS_STATE(0u, state_handler)
};
static const mos_state_t s_nonzero_root[] = {
    MOS_STATE(1u, state_handler),
    MOS_STATE(MOS_HSM_ROOT_PARENT, state_handler)
};
static const mos_state_t s_cycle_states[] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, state_handler),
    MOS_STATE(2u, state_handler),
    MOS_STATE(1u, state_handler)
};

/* INIT 中迁移到严格子状态的测试状态处理函数。 */
static mos_evt_rc_t init_child_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == MOS_SIG_INIT)
    {
        s_init_transition_ok = mos_hsm_transition(ao, 1u) ? 1u : 0u;
        return MOS_EVT_OK;
    }
    return state_handler(ao, evt);
}

static const mos_state_t s_init_child_states[] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, init_child_handler),
    MOS_STATE(0u, state_handler)
};

/* 填写 AO 配置，pthre 默认等于 prio。 */
static mos_ao_cfg_t make_cfg(const char *name, uint8_t prio, mos_evt_t *queue, uint8_t qsize,
                             const mos_state_t *states, uint8_t count, uint8_t initial)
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
    return cfg;
}

/* 查询内部就绪位图，判断指定 AO 是否处于可运行状态。 */
static bool is_ready(const mos_ao_t *ao)
{
    return (mos_priv_ready_set & ((uint32_t)1u << (ao->prio - 1u))) != 0u;
}

/* 主测试：覆盖配置开关与公开 API 边界，包括参数校验、HSM 启动/迁移
 * 约束、投递/通知/队列更新、定时器取消与重试、就绪位图和运行循环等。 */
int main(void)
{
    mos_ao_t ao;
    mos_ao_t null_handler_ao;
    mos_ao_t init_ao;
    mos_ao_t extra_ao[MOS_MAX_AO];
    mos_ao_t overflow_ao;
    mos_ao_t unregistered_ao;
    mos_hsm_t hsm;
    mos_hsm_t invalid_hsm;
    mos_ao_cfg_t cfg;
    mos_state_t deep_states[MOS_MAX_HSM_DEPTH + 1u];
    mos_evt_t queue[4];
    mos_evt_t peeked;
    mos_ao_snapshot_t snapshot;
    mos_evt_t extra_queues[MOS_MAX_AO][1];
    mos_evt_t overflow_queue[1];
    mos_evt_t null_handler_queue[1];
    mos_evt_t init_queue[1];
    mos_timer_id_t timer;
    mos_timer_id_t timers[MOS_MAX_TIMERS];
    uint32_t update_arg = 0x12345678u;
    uint8_t previous_events;
    uint8_t asserts_before;
    uint8_t extra_count;
    uint8_t i;
#if MOS_ENABLE_DEFER
    mos_defer_t defer = {0};
    mos_defer_t invalid_defer = {0};
    mos_evt_t deferred[2];
    mos_evt_t evt;
#endif
#if MOS_ENABLE_STATS
    mos_stats_t stats;
#else
    mos_stats_t stats_off;
#endif

    CHECK(mos_init());
    s_hold = test_hold();

    /* mos_ao_init 的参数与配置校验：全部失败且不占用 AO 槽。 */
    cfg = make_cfg("null", 1u, queue, 1u, s_states, 1u, 0u);
    CHECK(!mos_ao_init(NULL, &cfg));
    CHECK(!mos_ao_init(&overflow_ao, NULL));
    cfg = make_cfg("null storage", 1u, NULL, 1u, s_states, 1u, 0u);
    CHECK(!mos_ao_init(&overflow_ao, &cfg));
    cfg = make_cfg("zero queue", 1u, overflow_queue, 0u, s_states, 1u, 0u);
    CHECK(!mos_ao_init(&overflow_ao, &cfg));
    cfg = make_cfg("bad table", 1u, overflow_queue, 1u, s_bad_parent, 1u, 0u);
    CHECK(!mos_ao_init(&overflow_ao, &cfg));
    cfg = make_cfg("bad initial", 1u, overflow_queue, 1u, s_states, 1u, 1u);
    CHECK(!mos_ao_init(&overflow_ao, &cfg));
    cfg = make_cfg("prio 0", 0u, overflow_queue, 1u, s_states, 1u, 0u);
    CHECK(!mos_ao_init(&overflow_ao, &cfg));
    cfg = make_cfg("prio max+1", (uint8_t)(MOS_MAX_AO + 1u), overflow_queue, 1u, s_states, 1u, 0u);
    CHECK(!mos_ao_init(&overflow_ao, &cfg));
    cfg = make_cfg("pthre low", 2u, overflow_queue, 1u, s_states, 1u, 0u);
    cfg.pthre = 1u;
    CHECK(!mos_ao_init(&overflow_ao, &cfg));
    cfg = make_cfg("pthre high", 1u, overflow_queue, 1u, s_states, 1u, 0u);
    cfg.pthre = (uint8_t)(MOS_MAX_AO + 1u);
    CHECK(!mos_ao_init(&overflow_ao, &cfg));
    CHECK(mos_ao_count() == 0u);
    CHECK(!mos_run_once());
    CHECK(mos_start());

#if MOS_ENABLE_PUBSUB
    CHECK(mos_topic_count() == MOS_TOPIC_MAX);
#endif
    memset(&unregistered_ao, 0, sizeof(unregistered_ao));
    CHECK(mos_queue_high_water(&unregistered_ao) == 0u);
    CHECK(!mos_post(NULL, SIG_WORK, 0u, NULL));
    CHECK(!mos_post(&unregistered_ao, SIG_WORK, 0u, NULL));
    CHECK(!isr_post(NULL, SIG_WORK, 0u));
    CHECK(!isr_post(&unregistered_ao, SIG_WORK, 0u));
    CHECK(!isr_notify(NULL, SIG_WORK, 0u));
    CHECK(!isr_notify(&unregistered_ao, SIG_WORK, 0u));
    CHECK(!mos_queue_update_first(NULL, SIG_WORK, update_event, &update_arg));
    CHECK(!mos_queue_update_first(&unregistered_ao, SIG_WORK, update_event, &update_arg));
    CHECK(!mos_queue_update_first(&unregistered_ao, SIG_WORK, NULL, &update_arg));
    mos_stats_snapshot(NULL);
    CHECK(!mos_hsm_init(NULL, s_states, 1u, 0u));
    CHECK(!mos_hsm_init(&hsm, NULL, 1u, 0u));
    CHECK(!mos_hsm_init(&hsm, s_states, 0u, 0u));
    CHECK(!mos_hsm_init(&hsm, s_states, 1u, 1u));
    CHECK(!mos_hsm_init(&hsm, s_bad_parent, 1u, 0u));
    CHECK(!mos_hsm_init(&hsm, s_bad_chain, 2u, 0u));
    CHECK(!mos_hsm_init(&hsm, s_no_root, 1u, 0u));
    CHECK(!mos_hsm_init(&hsm, s_nonzero_root, 2u, 0u));
    CHECK(!mos_hsm_init(&hsm, s_cycle_states, 3u, 0u));
    for(i = 0u; i < (uint8_t)(MOS_MAX_HSM_DEPTH + 1u); i++)
    {
        deep_states[i].parent = (i == 0u) ? MOS_HSM_ROOT_PARENT : (uint8_t)(i - 1u);
        deep_states[i].on_event = state_handler;
    }
    CHECK(!mos_hsm_init(&hsm, deep_states,
                        (uint8_t)(MOS_MAX_HSM_DEPTH + 1u), 0u));
    CHECK(!mos_hsm_start(NULL, &hsm));
    mos_hsm_dispatch(NULL, NULL, NULL);
    CHECK(mos_hsm_state(NULL) == MOS_STATE_NONE);
    CHECK(mos_ao_state(NULL) == MOS_STATE_NONE);

    cfg = make_cfg("coverage", MOS_MAX_AO, queue, 4u, s_states, 1u, 0u);
    CHECK(mos_ao_init(&ao, &cfg));
    mos_priv_ao_accept(&ao);
    cfg = make_cfg("duplicate", 1u, queue, 4u, s_states, 1u, 0u);
    CHECK(!mos_ao_init(&ao, &cfg));
    CHECK(!mos_queue_update_first(&ao, SIG_WORK, NULL, &update_arg));
    CHECK(!mos_queue_update_first(&ao, SIG_WORK, update_event, &update_arg));
    CHECK(!mos_queue_update_first(&ao, MOS_SIG_CANCELLED, update_event, &update_arg));
    CHECK(mos_queue_high_water(&ao) == 0u);
    CHECK(mos_queue_high_water(NULL) == 0u);
    CHECK(!mos_ao_snapshot(0u, NULL));
    CHECK(!mos_ao_snapshot(1u, &snapshot));
    CHECK(!mos_ao_snapshot(MOS_MAX_AO, &snapshot));
    CHECK(!mos_ao_peek_front(0u, NULL));
    CHECK(!mos_ao_peek_front(MOS_MAX_AO, &peeked));
    CHECK(!mos_ao_peek_front(0u, &peeked));

    /* 组件 HSM 启动的参数校验：未初始化、表非法、重复启动。 */
    memset(&invalid_hsm, 0, sizeof(invalid_hsm));
    CHECK(!mos_hsm_start(&ao, NULL));
    CHECK(!mos_hsm_start(&unregistered_ao, &hsm));
    CHECK(!mos_hsm_start(&ao, &invalid_hsm));
    invalid_hsm.states = s_states;
    CHECK(!mos_hsm_start(&ao, &invalid_hsm));
    invalid_hsm.state_count = 1u;
    invalid_hsm.initial = 1u;
    CHECK(!mos_hsm_start(&ao, &invalid_hsm));
    CHECK(s_asserts == 0u);

    /* 主 HSM 未启动时：迁移被拒绝并断言，派发被忽略。 */
    CHECK(!mos_hsm_transition(&ao, 0u));
    CHECK(s_asserts == 1u);
    mos_hsm_dispatch(&ao, &ao.hsm, &queue[0]);
    mos_hsm_dispatch(&ao, &ao.hsm, NULL);
    mos_hsm_dispatch(&unregistered_ao, &unregistered_ao.hsm, &queue[0]);
    CHECK(mos_ao_snapshot(0u, &snapshot) && snapshot.started == 0u);

    /* 状态表被破坏（initial 越界）的 AO：mos_start 报告失败且不断言，修复后可正常启动。 */
    ao.hsm.initial = 1u;
    CHECK(!mos_start());
    CHECK(s_asserts == 1u);
    ao.hsm.initial = 0u;

    /* ENTRY/INIT 里的嵌套迁移各被拒绝一次；重复启动再断言一次。 */
    s_transition_on_entry = 1u;
    s_transition_on_init = 1u;
    CHECK(mos_start());
    CHECK(mos_ao_state(&ao) == 0u);
    CHECK(s_asserts == 3u);
    CHECK(mos_ao_snapshot(0u, &snapshot) && snapshot.started != 0u && snapshot.queue_count == 0u);
    CHECK(!mos_hsm_start(&ao, &ao.hsm));
    CHECK(s_asserts == 4u);
    CHECK(s_hsm_context_seen != 0u);
    CHECK(mos_current_hsm() == NULL);
    CHECK(mos_start());

    s_transition_on_exit = 1u;
    CHECK(mos_hsm_transition(&ao, 0u));
    CHECK(s_asserts == 5u);
    ao.hsm.current = 1u;
    CHECK(!mos_hsm_transition(&ao, 0u));
    CHECK(s_asserts == 6u);
    ao.hsm.current = 0u;
    ao.hsm.source = 1u;
    CHECK(!mos_hsm_transition(&ao, 0u));
    CHECK(s_asserts == 7u);
    ao.hsm.source = MOS_STATE_NONE;
    CHECK(!mos_hsm_transition(NULL, 0u));
    asserts_before = s_asserts;
    CHECK(!mos_hsm_transition(&unregistered_ao, 0u));
    CHECK(s_asserts == asserts_before + 1u);
    CHECK(!mos_hsm_transition(&ao, 1u));
    CHECK(s_asserts == asserts_before + 2u);
    ao.hsm.flags |= MOS_HSM_F_DISPATCHING;
    mos_hsm_dispatch(&ao, &ao.hsm, &queue[0]);
    CHECK(s_asserts == asserts_before + 3u);
    ao.hsm.flags &= (uint8_t)~MOS_HSM_F_DISPATCHING;
    CHECK(mos_current_ao() == NULL);
    CHECK(mos_now_ms() == 0u);
    CHECK(mos_ao_count() == 1u);

    /* on_event 为 NULL 的状态被跳过；INIT 里允许迁移到严格子状态。 */
    cfg = make_cfg("null-handler", (uint8_t)(MOS_MAX_AO - 1u), null_handler_queue, 1u,
                   s_null_handler_states, 1u, 0u);
    CHECK(mos_ao_init(&null_handler_ao, &cfg));
    mos_priv_ao_accept(&null_handler_ao);
    cfg = make_cfg("init-child", (uint8_t)(MOS_MAX_AO - 2u), init_queue, 1u,
                   s_init_child_states, 2u, 0u);
    CHECK(mos_ao_init(&init_ao, &cfg));
    mos_priv_ao_accept(&init_ao);
    CHECK(mos_ao_snapshot(1u, &snapshot) && snapshot.prio == null_handler_ao.prio &&
          snapshot.started == 0u);
    s_init_transition_ok = 0u;
    CHECK(mos_post(&null_handler_ao, SIG_WORK, 0u, NULL));
    CHECK(run_events(0u));
    CHECK(mos_start());
    CHECK(s_init_transition_ok != 0u && mos_ao_state(&init_ao) == 1u);
    CHECK(run_events(1u));
    timer = mos_post_later(&null_handler_ao, 0u, SIG_TIMER, 0u, NULL);
    CHECK(timer != 0u);
    mos_tick_advance(0u);
    CHECK(mos_post(&ao, SIG_OTHER, 0u, NULL));
    CHECK(run_events(2u));
    CHECK(!mos_time_cancel(timer));

    extra_count = (uint8_t)(MOS_MAX_AO - 3u);
    for(i = 0u; i < extra_count; i++)
    {
        cfg = make_cfg("extra", (uint8_t)(i + 1u), extra_queues[i], 1u, s_states, 1u, 0u);
        CHECK(mos_ao_init(&extra_ao[i], &cfg));
        mos_priv_ao_accept(&extra_ao[i]);
    }
    CHECK(mos_ao_count() == MOS_MAX_AO);
    cfg = make_cfg("overflow", (uint8_t)(MOS_MAX_AO + 1u), overflow_queue, 1u, s_states, 1u, 0u);
    CHECK(!mos_ao_init(&overflow_ao, &cfg));
    cfg = make_cfg("full", 1u, overflow_queue, 1u, s_states, 1u, 0u);
    CHECK(!mos_ao_init(&overflow_ao, &cfg));
    /* 注册表已满（每个 prio 都被占用）时，按优先级枚举应覆盖全部 AO，最高的是 ao。 */
    for(i = 0u; i < MOS_MAX_AO; i++)
    {
        CHECK(mos_ao_snapshot(i, &snapshot) && snapshot.prio == (uint8_t)(MOS_MAX_AO - i));
    }
    CHECK(!mos_ao_snapshot(MOS_MAX_AO, &snapshot));

#if MOS_ENABLE_TICKLESS
    /* 已注册但未启动的 AO 不可分发，不阻止休眠；已启动 AO 有排队事件则必须报告 0。 */
    CHECK(extra_count != 0u);
    CHECK(mos_post(&extra_ao[0], SIG_OTHER, 0u, NULL));
    CHECK(mos_idle_timeout(10u) == 10u);
    CHECK(mos_priv_get(&extra_ao[0], &queue[0]));
    CHECK(mos_post(&ao, SIG_OTHER, 0u, NULL));
    CHECK(mos_idle_timeout(10u) == 0u);
    CHECK(mos_priv_get(&ao, &queue[0]));
    CHECK(mos_idle_timeout(0u) == 0u);
#endif

    /* mos_queue_update_first：只改 arg/ptr，不改信封。 */
    CHECK(!mos_post(NULL, SIG_WORK, 0u, NULL));
    CHECK(!mos_queue_update_first(&ao, SIG_WORK, update_event, &update_arg));
    CHECK(mos_post(&ao, SIG_WORK, 0u, NULL));
    CHECK(!mos_queue_update_first(&ao, SIG_OTHER, update_event, &update_arg));
    CHECK(mos_queue_update_first(&ao, SIG_WORK, update_event, &update_arg));
    CHECK(ao.queue.buf[ao.queue.head].arg == update_arg);
    CHECK(is_ready(&ao));
    CHECK(mos_ao_snapshot(0u, &snapshot));
    CHECK(snapshot.prio == ao.prio && snapshot.pthre == ao.prio && snapshot.started != 0u &&
          snapshot.queue_count == 1u);
    CHECK(mos_ao_peek_front(0u, &peeked));
    CHECK(peeked.arg == update_arg && peeked.sig == SIG_WORK);
    CHECK(mos_priv_get(&ao, &queue[0]));
    CHECK(!mos_priv_get(&ao, &queue[0]));
    for(i = 0u; i < 4u; i++)
    {
        CHECK(mos_post(&ao, SIG_WORK, i, NULL));
    }
    CHECK(!isr_post(&ao, SIG_WORK, 0u));
    for(i = 0u; i < 4u; i++)
    {
        CHECK(mos_priv_get(&ao, &queue[0]));
    }
    CHECK(isr_post(&ao, SIG_WORK, 1u));
    CHECK(is_ready(&ao));
    CHECK(mos_queue_high_water(&ao) == 4u);
    CHECK(mos_priv_get(&ao, &queue[0]));
    CHECK(!is_ready(&ao));
    CHECK(isr_notify(&ao, SIG_WORK, 1u));
    CHECK(isr_notify(&ao, SIG_WORK, 2u));
    CHECK(ao.queue.count == 1u);
    CHECK(mos_priv_get(&ao, &queue[0]));

    CHECK(mos_post(&ao, SIG_NEST, 0u, NULL));
    CHECK(run_events(2u));
    CHECK(s_nested_post_ok != 0u);
    CHECK(s_ao_context_seen != 0u);
    CHECK(s_events == 1u && s_last_sig == SIG_WORK);
    CHECK(s_last_src == ao.prio);

    timer = mos_post_later(&ao, 1u, SIG_TIMER, 0u, NULL);
    CHECK(timer != 0u);
    mos_tick_advance(1u);
    CHECK(run_events(1u));
    CHECK(s_events == 2u && s_last_sig == SIG_TIMER);
    CHECK(!mos_time_cancel(timer));
    mos_tick_advance(UINT32_MAX - 2u);
    timer = mos_post_later(&ao, 2u, SIG_TIMER, 0u, NULL);
    CHECK(timer != 0u);
    mos_tick_advance(1u);
    CHECK(run_events(0u));
    mos_tick_advance(1u);
    CHECK(run_events(1u));
    CHECK(s_events == 3u && s_last_sig == SIG_TIMER);

    /* 已入队的到期事件不能撤回，cancel 失败后仍应分发。 */
    timer = mos_post_later(&ao, 0u, SIG_OTHER, 0u, NULL);
    CHECK(timer != 0u);
    mos_tick_advance(0u);
    CHECK(!mos_time_cancel(timer));
    CHECK(mos_ao_peek_front(0u, &peeked) && peeked.sig == SIG_OTHER);
    CHECK(run_events(1u));
    CHECK(s_events == 3u && s_last_sig == SIG_TIMER);

    timer = mos_post_later(&ao, 2u, SIG_TIMER, 0u, NULL);
    CHECK(timer != 0u && mos_time_cancel(timer));
    CHECK(!mos_time_cancel(timer));
    CHECK(!mos_time_cancel(0u));
    CHECK(!mos_post_later(NULL, 0u, SIG_TIMER, 0u, NULL));
    CHECK(mos_post_later(&ao, MOS_MAX_DELAY_MS + 1u, SIG_TIMER, 0u, NULL) == 0u);
    timer = mos_post_later(&ao, MOS_MAX_DELAY_MS, SIG_TIMER, 0u, NULL);
    CHECK(timer != 0u && mos_time_cancel(timer));
    for(i = 0u; i < MOS_MAX_TIMERS; i++)
    {
        timers[i] = mos_post_later(&ao, MOS_MAX_DELAY_MS, SIG_TIMER, i, NULL);
        CHECK(timers[i] != 0u);
    }
    CHECK(mos_timer_active_count() == MOS_MAX_TIMERS);
    CHECK(mos_post_later(&ao, 0u, SIG_TIMER, 0u, NULL) == 0u);
    for(i = 0u; i < MOS_MAX_TIMERS; i++)
    {
        CHECK(mos_time_cancel(timers[i]));
    }
    CHECK(mos_timer_active_count() == 0u);
    mos_tick_advance(0u);
    CHECK(mos_now_ms() == 0u);

    /* 目标队列满：到期定时器首次即被丢弃并释放槽。 */
    for(i = 0u; i < 4u; i++)
    {
        CHECK(mos_post(&ao, SIG_OTHER, i, NULL));
    }
    timer = mos_post_later(&ao, 0u, SIG_TIMER, 0u, NULL);
    CHECK(timer != 0u);
    mos_tick_advance(0u);
    CHECK(mos_timer_active_count() == 0u);
    for(i = 0u; i < 4u; i++)
    {
        CHECK(mos_priv_get(&ao, &queue[0]));
    }

#if MOS_ENABLE_PUBSUB
    CHECK(!mos_subscribe(NULL, 0u));
    CHECK(!mos_subscribe(&unregistered_ao, 0u));
    CHECK(!mos_unsubscribe(NULL, 0u));
    CHECK(!mos_unsubscribe(&unregistered_ao, 0u));
    CHECK(!mos_unsubscribe(&ao, MOS_TOPIC_MAX));
    CHECK(!mos_topic_is_subscribed(MOS_TOPIC_MAX, ao.prio));
    CHECK(!mos_topic_is_subscribed(0u, MOS_AO_INVALID));
    CHECK(!mos_topic_is_subscribed(0u, (uint8_t)(MOS_MAX_AO + 1u)));
    CHECK(!mos_topic_is_subscribed(0u, MOS_AO_ISR));
    CHECK(mos_publish(0u, SIG_PUBLISHED, 0u, NULL));
    for(i = 0u; i < MOS_TOPIC_MAX; i++)
    {
        CHECK(mos_subscribe(&ao, i));
    }
    CHECK(!mos_subscribe(&ao, MOS_TOPIC_MAX));
    CHECK(mos_topic_is_subscribed(0u, ao.prio));
    CHECK(mos_subscribe(&ao, 0u));
    CHECK(mos_unsubscribe(&ao, 0u));
    CHECK(!mos_topic_is_subscribed(0u, ao.prio));
    CHECK(mos_unsubscribe(&ao, 0u));
    CHECK(mos_subscribe(&ao, 0u));
    CHECK(!mos_publish(MOS_TOPIC_MAX, SIG_PUBLISHED, 0u, NULL));
    CHECK(!mos_publish(0u, MOS_SIG_CANCELLED, 0u, NULL));
    CHECK(mos_subscribe(&null_handler_ao, 0u));
    CHECK(mos_post(&null_handler_ao, SIG_OTHER, 0u, NULL));
    CHECK(!mos_publish(0u, SIG_PUBLISHED, 0u, NULL));
    CHECK(ao.queue.count == 0u);
    CHECK(mos_priv_get(&null_handler_ao, &peeked));
    s_acquire_calls = 0u;
    s_release_calls = 0u;
    CHECK(!mos_priv_publish_managed(0u, SIG_PUBLISHED, 0u, NULL,
                                    acquire_fails_second, NULL));
    CHECK(!mos_priv_publish_managed(0u, SIG_PUBLISHED, 0u, NULL,
                                    acquire_fails_second, release_count));
    CHECK(s_acquire_calls == 2u && s_release_calls == 1u);
    CHECK(ao.queue.count == 0u && null_handler_ao.queue.count == 0u);
    CHECK(mos_unsubscribe(&null_handler_ao, 0u));
    CHECK(mos_publish(0u, SIG_PUBLISHED, 0u, NULL));
    CHECK(run_events(1u));
    CHECK(s_events == 4u);
    CHECK(s_last_sig == SIG_PUBLISHED);
#endif

#if MOS_ENABLE_DEFER
    CHECK(mos_defer_count(NULL) == 0u);
    evt.sig = SIG_DEFERRED;
    evt.src = MOS_AO_INVALID;
    evt.dst = ao.prio;
    evt.arg = 0u;
    evt.ptr = NULL;
    CHECK(!mos_defer(&ao, &invalid_defer, &evt));
    invalid_defer.queue.buf = deferred;
    CHECK(!mos_defer(&ao, &invalid_defer, &evt));
    CHECK(!mos_recall(&ao, &invalid_defer));
    CHECK(!mos_recall(&ao, &defer));
    CHECK(!mos_defer_init(NULL, deferred, 1u));
    CHECK(!mos_defer_init(&defer, NULL, 1u));
    CHECK(!mos_defer_init(&defer, deferred, 0u));
    CHECK(mos_defer_init(&defer, deferred, 2u));
    CHECK(!mos_defer(NULL, &defer, &evt));
    CHECK(!mos_defer(&unregistered_ao, &defer, &evt));
    CHECK(!mos_defer(&ao, NULL, &evt));
    CHECK(!mos_defer(&ao, &defer, NULL));
    evt.sig = MOS_SIG_ENTRY;
    CHECK(!mos_defer(&ao, &defer, &evt));
    evt.sig = SIG_DEFERRED;
    CHECK(mos_defer(&ao, &defer, &evt));
    CHECK(mos_defer_count(&defer) == 1u);
    CHECK(!mos_recall(NULL, &defer));
    CHECK(!mos_recall(&unregistered_ao, &defer));
    CHECK(!mos_recall(&ao, NULL));
    CHECK(mos_recall(&ao, &defer));
    CHECK(run_events(1u));
    CHECK(mos_defer_count(&defer) == 0u);
    CHECK(!mos_recall(&ao, &defer));
    for(i = 0u; i < 4u; i++)
    {
        CHECK(mos_post(&ao, SIG_WORK, i, NULL));
    }
    CHECK(mos_defer(&ao, &defer, &evt));
    CHECK(!mos_recall(&ao, &defer));
    CHECK(mos_defer_count(&defer) == 1u);
    for(i = 0u; i < 4u; i++)
    {
        CHECK(mos_priv_get(&ao, &queue[0]));
    }
    CHECK(mos_recall(&ao, &defer));
    CHECK(run_events(1u));
    CHECK(mos_defer(&ao, &defer, &evt));
    CHECK(mos_defer(&ao, &defer, &evt));
    CHECK(!mos_defer(&ao, &defer, &evt));
    CHECK(mos_defer_count(&defer) == 2u);
    CHECK(mos_recall(&ao, &defer));
    CHECK(mos_recall(&ao, &defer));
    CHECK(run_events(2u));
#endif

#if !MOS_ENABLE_STATS
    memset(&stats_off, 0xA5, sizeof(stats_off));
    mos_stats_snapshot(&stats_off);
    CHECK(stats_off.post_ok_count == 0u && stats_off.fault_flags == 0u);
#endif
#if MOS_ENABLE_STATS
    mos_stats_snapshot(&stats);
    CHECK(stats.dispatch_count >= 3u);
    mos_stats_reset();
    mos_stats_snapshot(&stats);
    CHECK(stats.dispatch_count == 0u && stats.post_ok_count == 0u && stats.fault_flags == 0u);
#endif
#if MOS_ENABLE_TICKLESS
    CHECK(mos_idle_timeout(10u) == 10u);
    CHECK(mos_idle_timeout(UINT32_MAX) == MOS_MAX_DELAY_MS);
    timer = mos_post_later(&ao, 5u, SIG_OTHER, 0u, NULL);
    CHECK(timer != 0u);
    CHECK(mos_idle_timeout(10u) == 5u);
    CHECK(mos_time_cancel(timer));
    timer = mos_post_later(&ao, 20u, SIG_OTHER, 0u, NULL);
    CHECK(timer != 0u);
    CHECK(mos_idle_timeout(10u) == 10u);
    CHECK(mos_time_cancel(timer));
    timer = mos_post_later(&ao, 0u, SIG_OTHER, 0u, NULL);
    CHECK(timer != 0u);
    CHECK(mos_idle_timeout(10u) == 0u);
    CHECK(mos_time_cancel(timer));
#endif
#if MOS_ENABLE_PM_LOCK
    CHECK(!mos_pm_unlock());
    CHECK(!mos_pm_is_locked());
    CHECK(mos_pm_lock());
    CHECK(mos_pm_is_locked());
#if MOS_ENABLE_TICKLESS
    CHECK(mos_idle_timeout(10u) == 0u);
#endif
    CHECK(mos_pm_unlock());
    CHECK(!mos_pm_is_locked());
    for(i = 0u; i < UINT8_MAX; i++)
    {
        CHECK(mos_pm_lock());
    }
    CHECK(!mos_pm_lock());
    CHECK(!mos_pm_lock());
    CHECK(!mos_pm_unlock());
    CHECK(mos_pm_is_locked());
#endif

    /* 放开调度锁后 mos_run()：先分发 post 的事件，空闲时进入 idle hook 并经 longjmp 退出。 */
    mos_sched_unlock(s_hold);
    previous_events = s_events;
    if(setjmp(s_run_env) == 0)
    {
        s_stop_run = 2u;
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
        /* PREEMPT 下 post 会立即运行目标 AO；在 ISR 窗口内只入队，让 mos_run 自己取走事件。 */
        mos_isr_enter();
        CHECK(mos_post_isr(&ao, SIG_WORK, 0u, NULL));
#else
        CHECK(mos_post(&ao, SIG_WORK, 0u, NULL));
#endif
        mos_run();
        CHECK(false);
    }
    CHECK(s_stop_run == 0u && s_events == (uint8_t)(previous_events + 1u));
    CHECK(s_asserts == (uint8_t)(asserts_before + 3u));
    puts("mos config coverage selftest ok");
    return 0;
}
