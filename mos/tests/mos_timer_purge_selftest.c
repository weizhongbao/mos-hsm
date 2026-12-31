/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 白盒回归：有序定时器链表、回绕、重试与取消语义；COOP、PREEMPT 共用。
 * 本文件直接包含 mos_core.c，构建时不能再链接 mos_core.c：
 *   gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT \
 *       mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/tests/mos_timer_purge_selftest.c
 */
#include "mos_core.c"

#include <assert.h>
#include <stdio.h>

#if MOS_ENABLE_TICKLESS
void mos_tickless_idle_hook(void)
{
}
#endif

enum
{
    SIG_TIMER = 1u,
    SIG_FILL
};

#define TEST_QUEUE_SIZE 32u

typedef struct
{
    mos_ao_t ao;
} test_ctx_t;

static mos_evt_rc_t test_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_OK;
}

static const mos_state_t test_states[1] =
{
    MOS_STATE(MOS_HSM_ROOT_PARENT, test_handler)
};

static void register_ao(test_ctx_t *ctx, mos_evt_t *queue, uint8_t qsize)
{
    mos_ao_cfg_t cfg = { 0 };

    cfg.name = "timer-test";
    cfg.user = ctx;
    cfg.queue_buf = queue;
    cfg.states = test_states;
    cfg.queue_size = qsize;
    cfg.state_count = 1u;
    cfg.prio = 1u;
    assert(mos_ao_init(&ctx->ao, &cfg));
    mos_priv_ao_accept(&ctx->ao);
}

static void init_ao(test_ctx_t *ctx, mos_evt_t *queue, uint8_t qsize)
{
    assert(mos_init());
    register_ao(ctx, queue, qsize);
}

static void test_deadline_order_and_fifo(void)
{
    test_ctx_t ctx = { 0 };
    mos_evt_t queue[TEST_QUEUE_SIZE];
    mos_evt_t evt;

    init_ao(&ctx, queue, TEST_QUEUE_SIZE);
    assert(mos_post_later(&ctx.ao, 30u, SIG_TIMER, 3u, NULL) != 0u);
    assert(mos_post_later(&ctx.ao, 10u, SIG_TIMER, 1u, NULL) != 0u);
    assert(mos_post_later(&ctx.ao, 20u, SIG_TIMER, 2u, NULL) != 0u);
    assert(mos_post_later(&ctx.ao, 20u, SIG_TIMER, 4u, NULL) != 0u);
    assert(mos_timer_active_count() == 4u);

    mos_tick_advance(30u);
    assert(mos_timer_active_count() == 0u);
    assert(mos_priv_get(&ctx.ao, &evt) && evt.arg == 1u);
    assert(mos_priv_get(&ctx.ao, &evt) && evt.arg == 2u);
    assert(mos_priv_get(&ctx.ao, &evt) && evt.arg == 4u);
    assert(mos_priv_get(&ctx.ao, &evt) && evt.arg == 3u);
    assert(!mos_priv_get(&ctx.ao, &evt));
}

static void test_tick_wraparound(void)
{
    test_ctx_t ctx = { 0 };
    mos_evt_t queue[TEST_QUEUE_SIZE];
    mos_evt_t evt;

    init_ao(&ctx, queue, TEST_QUEUE_SIZE);
    s_now_ms = UINT32_MAX - 4u;
    assert(mos_post_later(&ctx.ao, 8u, SIG_TIMER, 3u, NULL) != 0u);
    assert(mos_post_later(&ctx.ao, 2u, SIG_TIMER, 1u, NULL) != 0u);
    assert(mos_post_later(&ctx.ao, 5u, SIG_TIMER, 2u, NULL) != 0u);

    mos_tick_advance(2u);
    assert(mos_priv_get(&ctx.ao, &evt) && evt.arg == 1u);
    assert(!mos_priv_get(&ctx.ao, &evt));
    mos_tick_advance(3u);
    assert(mos_priv_get(&ctx.ao, &evt) && evt.arg == 2u);
    assert(!mos_priv_get(&ctx.ao, &evt));
    mos_tick_advance(3u);
    assert(mos_priv_get(&ctx.ao, &evt) && evt.arg == 3u);
    assert(!mos_priv_get(&ctx.ao, &evt));
    assert(mos_timer_active_count() == 0u);
}

static void test_slot_reuse_and_queued_cancel(void)
{
    test_ctx_t ctx = { 0 };
    mos_evt_t queue[TEST_QUEUE_SIZE];
    mos_evt_t evt;
    mos_timer_id_t old_id;
    mos_timer_id_t new_id;

    init_ao(&ctx, queue, TEST_QUEUE_SIZE);
    old_id = mos_post_later(&ctx.ao, 100u, SIG_TIMER, 1u, NULL);
    assert(old_id != 0u && (old_id & 0xFFu) != 0u);
    assert(mos_time_cancel(old_id));
    new_id = mos_post_later(&ctx.ao, 100u, SIG_TIMER, 2u, NULL);
    assert(new_id != 0u && new_id != old_id);
    assert((new_id & 0xFFu) == (old_id & 0xFFu));
    assert(!mos_time_cancel(old_id));
    assert(mos_timer_active_count() == 1u);
    assert(mos_time_cancel(new_id));
    assert(mos_timer_active_count() == 0u);

    new_id = mos_post_later(&ctx.ao, 0u, SIG_TIMER, 3u, NULL);
    assert(new_id != 0u);
    mos_tick_advance(0u);
    assert(mos_timer_active_count() == 0u);
    assert(!mos_time_cancel(new_id));
    assert(mos_priv_get(&ctx.ao, &evt) && evt.sig == SIG_TIMER && evt.arg == 3u);
    assert(!mos_priv_get(&ctx.ao, &evt));
}

static void test_full_queue_retry_and_exhaustion(void)
{
    test_ctx_t ctx = { 0 };
    mos_evt_t queue[1];
    mos_timer_id_t timer_id;
    uint32_t i;

    init_ao(&ctx, queue, 1u);
    assert(mos_post(&ctx.ao, SIG_FILL, 0u, NULL));
    timer_id = mos_post_later(&ctx.ao, 0u, SIG_TIMER, 9u, NULL);
    assert(timer_id != 0u);
    mos_tick_advance(0u);
    assert(mos_timer_active_count() == 0u);

    init_ao(&ctx, queue, 1u);
    assert(mos_post(&ctx.ao, SIG_FILL, 0u, NULL));
    timer_id = mos_post_later(&ctx.ao, 0u, SIG_TIMER, 10u, NULL);
    assert(timer_id != 0u);
    mos_tick_advance(0u);
    (void)i;
    assert(mos_timer_active_count() == 0u);
    assert(!mos_time_cancel(timer_id));
#if MOS_ENABLE_STATS
    assert((mos_priv_stats.fault_flags & MOS_FAULT_TIMER_DROP) != 0u);
#endif
}

#if MOS_ENABLE_TICKLESS
static void test_idle_timeout_uses_head(void)
{
    test_ctx_t ctx = { 0 };
    mos_evt_t queue[TEST_QUEUE_SIZE];
    mos_timer_id_t first;
    mos_timer_id_t second;

    init_ao(&ctx, queue, TEST_QUEUE_SIZE);
    (void)mos_post_later(&ctx.ao, 40u, SIG_TIMER, 1u, NULL);
    first = mos_post_later(&ctx.ao, 10u, SIG_TIMER, 2u, NULL);
    second = mos_post_later(&ctx.ao, 20u, SIG_TIMER, 3u, NULL);
    assert(mos_timer_active_count() == 3u);
    assert(mos_idle_timeout(100u) == 10u);
    assert(mos_time_cancel(first));
    assert(mos_timer_active_count() == 2u);
    assert(mos_idle_timeout(100u) == 20u);
    assert(mos_time_cancel(second));
    assert(mos_idle_timeout(100u) == 40u);
}
#endif

int main(void)
{
    test_deadline_order_and_fifo();
    test_tick_wraparound();
    test_slot_reuse_and_queued_cancel();
    test_full_queue_retry_and_exhaustion();
#if MOS_ENABLE_TICKLESS
    test_idle_timeout_uses_head();
#endif
    puts("timer sorted list, retries, and cancellation ok");
    return 0;
}
