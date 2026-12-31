/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖单 AO 启动/停止、组件退出顺序、内核资源清理、ISR/派发拒绝与重启；COOP、PREEMPT 共用。
 * 构建运行：
 * gcc -std=c99 -Wall -Wextra -Werror -I . -DMOS_KERNEL=MOS_KERNEL_COOP \
 *     mos_core.c mos_hsm.c mos_coop.c mos_preempt.c tests/mos_ao_lifecycle_selftest.c \
 *     -o /tmp/mos_ao_lifecycle_qv && /tmp/mos_ao_lifecycle_qv
 * gcc -std=c99 -Wall -Wextra -Werror -I . -DMOS_KERNEL=MOS_KERNEL_PREEMPT \
 *     mos_core.c mos_hsm.c mos_coop.c mos_preempt.c tests/mos_ao_lifecycle_selftest.c \
 *     -o /tmp/mos_ao_lifecycle_qk && /tmp/mos_ao_lifecycle_qk
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mos.h"
#include "mos_internal.h"

#if MOS_AO_MAX_COMP < 2u
#error "mos_ao_lifecycle_selftest requires at least two AO components"
#endif

enum
{
    SIG_NOOP = 1u,
    SIG_ADVANCE,
    SIG_TRY_STOP,
    SIG_EXIT_POSTED,
    SIG_TIMER,
    SIG_STOP_COMP1,
    SIG_COMP1_SELF_STOP,
    SIG_FANOUT_COMP,
    SIG_TRIGGER_CROSS_AO,
    SIG_CROSS_AO_ATTACK
};

enum
{
    ST_ROOT,
    ST_IDLE,
    ST_ACTIVE,
    ST_COUNT
};

enum
{
    TOPIC_LIFECYCLE = 0u
};

typedef struct
{
    mos_ao_t ao;
    mos_hsm_t comp1;
    mos_hsm_t comp2;
    mos_evt_t queue[8];
    uint8_t tag;
    uint8_t handled;
    uint8_t self_stop_result;
    uint8_t emit_on_exit;
    mos_timer_id_t exit_timer;
} lifecycle_ctx_t;

static lifecycle_ctx_t s_a;
static lifecycle_ctx_t s_b;
static lifecycle_ctx_t s_c;
static mos_ao_t s_unregistered;
static uint16_t s_trace[64];
static uint8_t s_trace_count;
static uint8_t s_discard_count;
static mos_sig_t s_discard_sig[16];
static uint32_t s_assert_count;
static uint8_t s_comp1_seen;
static uint8_t s_comp2_seen;
static uint8_t s_cross_checked;

#define CHECK(c_) do { if(!(c_)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c_); \
    exit(1); \
} } while(0)

static uint16_t trace_base(const mos_ao_t *ao)
{
    const lifecycle_ctx_t *ctx = (const lifecycle_ctx_t *)ao->user;
    const mos_hsm_t *hsm = mos_current_hsm();

    if(hsm == &ctx->comp1)
    {
        return (uint16_t)(ctx->tag * 100u + 20u);
    }
    if(hsm == &ctx->comp2)
    {
        return (uint16_t)(ctx->tag * 100u + 40u);
    }
    return (uint16_t)(ctx->tag * 100u);
}

static void trace_push(uint16_t value)
{
    CHECK(s_trace_count < (uint8_t)(sizeof(s_trace) / sizeof(s_trace[0])));
    s_trace[s_trace_count++] = value;
}

void mos_trace_entry(const mos_ao_t *ao, uint8_t state)
{
    trace_push((uint16_t)(trace_base(ao) + state));
}

void mos_trace_exit(const mos_ao_t *ao, uint8_t state)
{
    trace_push((uint16_t)(0x1000u + trace_base(ao) + state));
}

void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    s_assert_count++;
}

static mos_evt_rc_t root_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t idle_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    lifecycle_ctx_t *ctx = (lifecycle_ctx_t *)ao->user;
    mos_hsm_t *hsm = mos_current_hsm();

    if(evt->sig == SIG_NOOP && hsm == &ao->hsm)
    {
        ctx->handled++;
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_TRY_STOP && hsm == &ao->hsm)
    {
        ctx->self_stop_result = mos_ao_stop(ao) ? 1u : 0u;
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_ADVANCE && hsm == &ao->hsm && ctx->tag == 1u)
    {
        CHECK(mos_hsm_transition_to(ao, &ao->hsm, ST_ACTIVE));
        CHECK(mos_hsm_transition_to(ao, &ctx->comp1, ST_ACTIVE));
        CHECK(mos_hsm_transition_to(ao, &ctx->comp2, ST_ACTIVE));
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_STOP_COMP1 && hsm == &ao->hsm && ctx->tag == 1u)
    {
        uint32_t before_assert = s_assert_count;
        /* 容器可停止空闲子组件，不可通过 mos_hsm_stop 停主 HSM。 */
        CHECK(!mos_hsm_stop(ao, &ao->hsm));
        CHECK(s_assert_count == before_assert + 1u);
        CHECK(mos_hsm_stop(ao, &ctx->comp1));
        CHECK(!mos_hsm_stop(ao, &ctx->comp1));
        CHECK(s_assert_count == before_assert + 1u);
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_COMP1_SELF_STOP && ctx->tag == 1u)
    {
        if(hsm == &ao->hsm)
        {
            mos_hsm_dispatch(ao, &ctx->comp1, evt);
        }
        else if(hsm == &ctx->comp1)
        {
            uint32_t before_assert = s_assert_count;
            CHECK(!mos_hsm_stop(ao, &ctx->comp1));
            CHECK(s_assert_count == before_assert + 1u);
        }
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_FANOUT_COMP && ctx->tag == 1u)
    {
        if(hsm == &ao->hsm)
        {
            mos_ao_comp_dispatch(ao, evt);
        }
        else if(hsm == &ctx->comp1)
        {
            s_comp1_seen++;
        }
        else if(hsm == &ctx->comp2)
        {
            s_comp2_seen++;
        }
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_TRIGGER_CROSS_AO && hsm == &ao->hsm && ctx->tag == 1u)
    {
        /* PREEMPT 下 s_b（高优先级）会在本 post 返回前同步抢占 s_a。 */
        CHECK(mos_post(&s_b.ao, SIG_CROSS_AO_ATTACK, 0u, NULL));
        CHECK(mos_ao_state(&s_a.ao) == ST_IDLE);
        CHECK(mos_hsm_state(&s_a.comp1) == ST_IDLE);
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_CROSS_AO_ATTACK && hsm == &ao->hsm && ctx->tag == 2u)
    {
        uint32_t before_assert = s_assert_count;
        CHECK(!mos_hsm_transition_to(&s_a.ao, &s_a.ao.hsm, ST_ACTIVE));
        CHECK(!mos_hsm_transition_to(&s_a.ao, &s_a.comp1, ST_ACTIVE));
        CHECK(!mos_hsm_stop(&s_a.ao, &s_a.comp1));
        CHECK(s_assert_count == before_assert + 3u);
        s_cross_checked++;
        return MOS_EVT_OK;
    }
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t active_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    lifecycle_ctx_t *ctx = (lifecycle_ctx_t *)ao->user;

    if(evt->sig == SIG_TRY_STOP && ctx->tag == 1u &&
       mos_current_hsm() == &ao->hsm)
    {
        ctx->self_stop_result = mos_ao_stop(ao) ? 1u : 0u;
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_EXIT && ctx->tag == 1u &&
       mos_current_hsm() == &ao->hsm && ctx->emit_on_exit != 0u)
    {
        /* stop 已先清启动标记：EXIT 里给自己投递/装载都被拒绝。 */
        CHECK(!mos_post(ao, SIG_EXIT_POSTED, 0u, NULL));
        ctx->exit_timer = mos_post_later(ao, 100u, SIG_TIMER, 0u, NULL);
        CHECK(ctx->exit_timer == 0u);
    }
    return MOS_EVT_IGNORED;
}

static const mos_state_t s_states[ST_COUNT] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, root_handler),
    MOS_STATE(ST_ROOT, idle_handler),
    MOS_STATE(ST_ROOT, active_handler)
};

static void init_ctx(lifecycle_ctx_t *ctx, uint8_t prio, uint8_t tag,
                     uint8_t with_components)
{
    mos_ao_cfg_t cfg;

    memset(ctx, 0, sizeof(*ctx));
    ctx->tag = tag;
    cfg.name = "lifecycle";
    cfg.user = ctx;
    cfg.prio = prio;
    cfg.pthre = prio;
    cfg.queue_buf = ctx->queue;
    cfg.queue_size = (uint8_t)(sizeof(ctx->queue) / sizeof(ctx->queue[0]));
    cfg.states = s_states;
    cfg.state_count = ST_COUNT;
    cfg.initial = ST_IDLE;
    CHECK(mos_ao_init(&ctx->ao, &cfg));
    if(with_components != 0u)
    {
        CHECK(mos_ao_comp_init(&ctx->ao, &ctx->comp1, s_states, ST_COUNT, ST_IDLE));
        CHECK(mos_ao_comp_init(&ctx->ao, &ctx->comp2, s_states, ST_COUNT, ST_IDLE));
    }
}

/* mos_ao_stop 丢弃的每个事件/定时器都必须交给应用。 */
void mos_on_discard(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    if(s_discard_count < (uint8_t)(sizeof(s_discard_sig) / sizeof(s_discard_sig[0])))
    {
        s_discard_sig[s_discard_count] = evt->sig;
    }
    s_discard_count++;
}

int main(void)
{
    mos_sched_status_t lock;
    mos_timer_id_t queued_timer;
    mos_timer_id_t other_timer;
    mos_timer_id_t idle_timer;
    uint8_t high_water;
    uint8_t i;
    static const uint16_t start_order[] = {
        100u, 101u, 120u, 121u, 140u, 141u, 200u, 201u
    };
    static const uint16_t stop_order[] = {
        0x108Eu, 0x108Cu, 0x107Au, 0x1078u, 0x1066u, 0x1064u
    };
    static const uint16_t restart_order[] = {
        100u, 101u, 120u, 121u, 140u, 141u
    };

    CHECK(mos_init());
    init_ctx(&s_a, 1u, 1u, 1u);
    init_ctx(&s_b, 2u, 2u, 0u);
    init_ctx(&s_c, 3u, 3u, 0u);

    CHECK(!mos_ao_start(NULL));
    CHECK(!mos_ao_stop(NULL));
    CHECK(!mos_ao_start(&s_unregistered));
    CHECK(!mos_ao_stop(&s_unregistered));

    /* B 尚未启动时投递被拒绝，不会留到启动后；手动启动顺序 A、B 决定 ENTRY 顺序。 */
    CHECK(!mos_post(&s_b.ao, SIG_NOOP, 0u, NULL));
    CHECK(s_b.ao.queue.count == 0u && s_b.handled == 0u);
    CHECK(mos_ao_start(&s_a.ao));
    CHECK((s_b.ao.hsm.flags & MOS_HSM_F_STARTED) == 0u);
    CHECK(!mos_post(&s_b.ao, SIG_NOOP, 0u, NULL));
    CHECK(!mos_run_once());
    CHECK(mos_ao_start(&s_b.ao));
    CHECK(mos_post(&s_b.ao, SIG_NOOP, 0u, NULL));
#if MOS_KERNEL == MOS_KERNEL_COOP
    CHECK(mos_run_once());
#endif
    CHECK(s_b.handled == 1u);
    CHECK(s_trace_count == (uint8_t)(sizeof(start_order) / sizeof(start_order[0])));
    for(i = 0u; i < s_trace_count; i++)
    {
        CHECK(s_trace[i] == start_order[i]);
    }

    i = s_trace_count;
    CHECK(mos_ao_start(&s_a.ao));
    CHECK(mos_ao_start(&s_b.ao));
    CHECK(s_trace_count == i);

    /* 未启动 AO：投递和装载都被拒绝；stop 照常清订阅，不执行 EXIT，无事件可丢。 */
    CHECK(!mos_post(&s_c.ao, SIG_NOOP, 0u, NULL));
    idle_timer = mos_post_later(&s_c.ao, 100u, SIG_TIMER, 0u, NULL);
    CHECK(idle_timer == 0u);
    s_discard_count = 0u;
#if MOS_ENABLE_PUBSUB
    CHECK(mos_subscribe(&s_c.ao, TOPIC_LIFECYCLE));
#endif
    CHECK(mos_ao_stop(&s_c.ao));
    CHECK(s_c.ao.queue.head == 0u && s_c.ao.queue.tail == 0u &&
          s_c.ao.queue.count == 0u);
    CHECK(s_c.ao.q_high_water == 0u);
    CHECK(s_discard_count == 0u);
    CHECK(!mos_time_cancel(idle_timer));
#if MOS_ENABLE_PUBSUB
    CHECK(!mos_topic_is_subscribed(TOPIC_LIFECYCLE, s_c.ao.prio));
#endif

    CHECK(mos_post(&s_a.ao, SIG_ADVANCE, 0u, NULL));
#if MOS_KERNEL == MOS_KERNEL_COOP
    CHECK(mos_run_once());
#endif
    CHECK(s_a.ao.hsm.current == ST_ACTIVE);
    CHECK(s_a.comp1.current == ST_ACTIVE && s_a.comp2.current == ST_ACTIVE);

    /* Handler 与 ISR 中停止都必须拒绝。 */
    s_a.self_stop_result = 1u;
    CHECK(mos_post(&s_a.ao, SIG_TRY_STOP, 0u, NULL));
#if MOS_KERNEL == MOS_KERNEL_COOP
    CHECK(mos_run_once());
#endif
    CHECK(s_a.self_stop_result == 0u);
    CHECK((s_a.ao.hsm.flags & MOS_HSM_F_STARTED) != 0u);

    mos_isr_enter();
    CHECK(!mos_ao_stop(&s_a.ao));
    mos_isr_exit();

    /* 排队事件、到期前定时器、订阅，以及 EXIT 自己产生的资源都应在 stop 后清空。 */
#if MOS_ENABLE_PUBSUB
    CHECK(mos_subscribe(&s_a.ao, TOPIC_LIFECYCLE));
#endif
    lock = mos_sched_lock(MOS_MAX_AO);
    CHECK(mos_post(&s_a.ao, SIG_NOOP, 0u, NULL));
    CHECK(mos_post(&s_a.ao, SIG_NOOP, 1u, NULL));
    queued_timer = mos_post_later(&s_a.ao, 500u, SIG_TIMER, 0u, NULL);
    other_timer = mos_post_later(&s_b.ao, 500u, SIG_TIMER, 0u, NULL);
    CHECK(queued_timer != 0u && other_timer != 0u);
#if MOS_ENABLE_PUBSUB
    CHECK(mos_publish(TOPIC_LIFECYCLE, SIG_NOOP, 0u, NULL));
#endif
    s_a.emit_on_exit = 1u;
    high_water = s_a.ao.q_high_water;
    s_trace_count = 0u;
    s_discard_count = 0u;
    CHECK(mos_ao_stop(&s_a.ao));
    s_a.emit_on_exit = 0u;
    mos_sched_unlock(lock);

    CHECK(s_trace_count == (uint8_t)(sizeof(stop_order) / sizeof(stop_order[0])));
    for(i = 0u; i < s_trace_count; i++)
    {
        CHECK(s_trace[i] == stop_order[i]);
    }
    CHECK(s_a.ao.queue.head == 0u && s_a.ao.queue.tail == 0u &&
          s_a.ao.queue.count == 0u);
    CHECK(s_a.ao.q_high_water == high_water);
    /* 两个 post + 一个 publish 在队列里，加一个未到期定时器：全部交给 mos_on_discard。 */
#if MOS_ENABLE_PUBSUB
    CHECK(s_discard_count == 4u);
    CHECK(s_discard_sig[0] == SIG_NOOP && s_discard_sig[1] == SIG_NOOP &&
          s_discard_sig[2] == SIG_NOOP && s_discard_sig[3] == SIG_TIMER);
#else
    CHECK(s_discard_count == 3u);
    CHECK(s_discard_sig[2] == SIG_TIMER);
#endif
    CHECK(!mos_post(&s_a.ao, SIG_NOOP, 0u, NULL));
    CHECK((mos_priv_ready_set & ((uint32_t)1u << (s_a.ao.prio - 1u))) == 0u);
    CHECK((s_a.ao.hsm.flags & MOS_HSM_F_STARTED) == 0u);
    CHECK((s_a.comp1.flags & MOS_HSM_F_STARTED) == 0u);
    CHECK((s_a.comp2.flags & MOS_HSM_F_STARTED) == 0u);
    CHECK(s_a.ao.hsm.current == MOS_STATE_NONE && s_a.comp1.current == MOS_STATE_NONE &&
          s_a.comp2.current == MOS_STATE_NONE);
    CHECK(s_a.ao.hsm.source == MOS_STATE_NONE &&
          s_a.comp1.source == MOS_STATE_NONE && s_a.comp2.source == MOS_STATE_NONE);
    CHECK(s_a.exit_timer == 0u);
    CHECK(!mos_time_cancel(queued_timer));
    CHECK(mos_timer_active_count() == 1u);
    CHECK(mos_time_cancel(other_timer));
#if MOS_ENABLE_PUBSUB
    CHECK(!mos_topic_is_subscribed(TOPIC_LIFECYCLE, s_a.ao.prio));
    CHECK(mos_publish(TOPIC_LIFECYCLE, SIG_NOOP, 0u, NULL));
#endif
    CHECK(s_a.ao.queue.count == 0u);

    /* 停止后重新启动，从 initial 状态重新执行主 HSM 与组件 ENTRY。 */
    s_trace_count = 0u;
    CHECK(mos_ao_start(&s_a.ao));
    CHECK(s_a.ao.hsm.current == ST_IDLE && s_a.comp1.current == ST_IDLE &&
          s_a.comp2.current == ST_IDLE);
    CHECK(s_trace_count == (uint8_t)(sizeof(restart_order) / sizeof(restart_order[0])));
    for(i = 0u; i < s_trace_count; i++)
    {
        CHECK(s_trace[i] == restart_order[i]);
    }

    /* 独立组件 stop/restart、自停拒绝、跨 AO 强迁/停机拒绝与 ISR 拒绝。 */
    {
        uint32_t before_assert;

        s_cross_checked = 0u;
        CHECK(mos_post(&s_a.ao, SIG_TRIGGER_CROSS_AO, 0u, NULL));
        while(mos_run_once()) { }
        CHECK(s_cross_checked == 1u);
        CHECK(mos_ao_state(&s_a.ao) == ST_IDLE && mos_hsm_state(&s_a.comp1) == ST_IDLE);

        CHECK(mos_post(&s_a.ao, SIG_COMP1_SELF_STOP, 0u, NULL));
        while(mos_run_once()) { }
        CHECK(mos_hsm_state(&s_a.comp1) == ST_IDLE);

        CHECK(mos_post(&s_a.ao, SIG_STOP_COMP1, 0u, NULL));
        while(mos_run_once()) { }
        CHECK(mos_ao_comp_count(&s_a.ao) == 2u);
        CHECK(mos_ao_state(&s_a.ao) == ST_IDLE);
        CHECK(mos_hsm_state(&s_a.comp1) == MOS_STATE_NONE);
        CHECK(mos_hsm_state(&s_a.comp2) == ST_IDLE);

        s_comp1_seen = 0u;
        s_comp2_seen = 0u;
        CHECK(mos_post(&s_a.ao, SIG_FANOUT_COMP, 0u, NULL));
        while(mos_run_once()) { }
        CHECK(s_comp1_seen == 0u && s_comp2_seen == 1u);

        CHECK(mos_hsm_start(&s_a.ao, &s_a.comp1));
        CHECK(mos_hsm_state(&s_a.comp1) == ST_IDLE);
        CHECK(mos_post(&s_a.ao, SIG_FANOUT_COMP, 0u, NULL));
        while(mos_run_once()) { }
        CHECK(s_comp1_seen == 1u && s_comp2_seen == 2u);

        CHECK(!mos_hsm_stop(NULL, &s_a.comp1));
        CHECK(!mos_hsm_stop(&s_a.ao, NULL));
        CHECK(!mos_hsm_stop(&s_unregistered, &s_a.comp1));

        before_assert = s_assert_count;
        mos_isr_enter();
        CHECK(!mos_hsm_transition_to(&s_a.ao, &s_a.ao.hsm, ST_ACTIVE));
        CHECK(!mos_hsm_stop(&s_a.ao, &s_a.comp1));
        mos_isr_exit();
        CHECK(s_assert_count == before_assert + 2u);
    }

    puts("mos_ao_lifecycle_selftest ok");
    return 0;
}
