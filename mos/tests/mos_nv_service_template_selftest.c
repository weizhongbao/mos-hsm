/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* NV 模板脏标记失败原子性、latest 合并及定时器耗尽回退；COOP/PREEMPT 共用。
 *   gcc -std=c99 -Wall -Wextra -Werror -I . -DMOS_KERNEL=MOS_KERNEL_COOP \
 *       mos_core.c mos_hsm.c mos_coop.c mos_preempt.c tests/mos_nv_service_template_selftest.c \
 *       -o /tmp/mos_nv_service_template_selftest
 */
#include "mos.h"
#include "mos_internal.h"
#include "mos_test_util.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t s_hw_abort_write_count;
#include "../templates/mos_nv_service_template.h"
void mos_nv_service_template_port_begin_write(mos_nv_service_template_t *ctx,
                                              const uint8_t *data, uint16_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
}
void mos_nv_service_template_port_abort_write(mos_nv_service_template_t *ctx)
{
    (void)ctx;
    s_hw_abort_write_count++;
}
#include "../templates/mos_nv_service_template.c"

enum
{
    SIG_FILL = 0x40u
};

static void setup(mos_nv_service_template_t *ctx, mos_evt_t *queue,
                  uint8_t qsize, uint32_t flush_delay_ms,
                  uint32_t commit_timeout_ms)
{
    assert(mos_init());
#ifndef MOS_TIER2_BASELINE
    assert(!mos_nv_service_template_init(ctx, queue, qsize, 5u, 8u,
                                         flush_delay_ms, 1u, 0u));
    assert(mos_nv_service_template_init(ctx, queue, qsize, 5u, 8u,
                                        flush_delay_ms, 1u,
                                        commit_timeout_ms));
#else
    (void)commit_timeout_ms;
    assert(mos_nv_service_template_init(ctx, queue, qsize, 5u, 8u,
                                        flush_delay_ms, 1u));
#endif
    s_hw_abort_write_count = 0u;
    assert(mos_start());
}

static bool post_hw_result(mos_nv_service_template_t *ctx, bool ok)
{
#ifdef MOS_TIER3_BASELINE
    return mos_post(&ctx->ao, ok ? NV_TPL_EVT_HW_DONE : NV_TPL_EVT_HW_FAIL,
                    0u, NULL);
#else
    bool posted;
    mos_isr_enter();
    posted = ok ? mos_nv_service_template_hw_done_isr(ctx) :
                  mos_nv_service_template_hw_fail_isr(ctx);
    mos_isr_exit();
    return posted;
#endif
}

#if MOS_KERNEL == MOS_KERNEL_COOP
static void test_full_queue_keeps_shadow(void)
{
    mos_nv_service_template_t ctx;
    mos_evt_t queue[1];
    uint8_t before[NV_TPL_IMAGE_MAX];
    uint8_t next[3] = { 0x31u, 0x32u, 0x33u };

    setup(&ctx, queue, 1u, 10u, 100u);
    ctx.shadow[0] = 0xA5u;
    ctx.shadow[1] = 0x5Au;
    memcpy(before, ctx.shadow, sizeof(before));
    assert(mos_post(&ctx.ao, SIG_FILL, 0u, NULL));
    assert(!mos_nv_service_template_set(&ctx, 1u, next, sizeof(next)));
    assert(memcmp(ctx.shadow, before, sizeof(before)) == 0);
    assert(ctx.ao.queue.count == 1u);
}
#endif

static void test_dirty_posts_coalesce(void)
{
    mos_nv_service_template_t ctx;
    mos_evt_t queue[4];
    uint8_t first = 1u;
    uint8_t second = 2u;
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    mos_sched_status_t hold;
#endif

    setup(&ctx, queue, 4u, 100u, 100u);
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    /* PREEMPT 解开调度锁后会立即分发，因此外层锁保留两次更新的合并窗口。 */
    hold = mos_sched_lock(MOS_MAX_AO);
    assert(hold != 0xFFu);
#endif
    assert(mos_nv_service_template_set(&ctx, 0u, &first, sizeof(first)));
    assert(mos_nv_service_template_set(&ctx, 0u, &second, sizeof(second)));
    assert(ctx.shadow[0] == second);
    assert(ctx.ao.queue.count == 1u);
    assert(ctx.ao.queue.buf[ctx.ao.queue.head].sig == NV_TPL_EVT_SET_DIRTY);
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    mos_sched_unlock(hold);
#else
    assert(mos_run_once());
#endif
    assert(ctx.ao.queue.count == 0u);
    assert(ctx.ao.hsm.current == NV_TPL_S_DIRTY_WAIT);
    assert(ctx.dirty);
    assert(ctx.shadow[0] == second);
}

static void test_timer_exhaustion_fails_closed(void)
{
    mos_nv_service_template_t ctx;
    mos_evt_t queue[8];
    mos_timer_id_t timers[MOS_MAX_TIMERS];
    uint8_t value = 0x7Bu;
    uint16_t i;

    setup(&ctx, queue, 8u, 100u, 100u);
    for(i = 0u; i < MOS_MAX_TIMERS; i++)
    {
        timers[i] = mos_post_later(&ctx.ao, MOS_MAX_DELAY_MS,
                                   SIG_FILL, i, NULL);
        assert(timers[i] != 0u);
    }
    assert(mos_timer_active_count() == MOS_MAX_TIMERS);
    assert(mos_nv_service_template_set(&ctx, 2u, &value, sizeof(value)));
    while(mos_run_once())
    {
    }
    assert(ctx.timer_fail_count == 2u);
    assert(ctx.dirty);
    assert(ctx.fail_count == 1u);
    assert(ctx.ao.hsm.current == NV_TPL_S_FAILED);
}

static void test_zero_delay_post_failure_is_counted(void)
{
    mos_nv_service_template_t ctx;
    mos_evt_t queue[1];
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    mos_sched_status_t hold;
#endif

    setup(&ctx, queue, 1u, 0u, 100u);
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    /* PREEMPT 入队后会立即分发；锁住调度才能覆盖满队列失败分支。 */
    hold = mos_sched_lock(MOS_MAX_AO);
    assert(hold != 0xFFu);
#endif
    assert(mos_post(&ctx.ao, SIG_FILL, 0u, NULL));
    nv_tpl_arm_flush(&ctx.ao, &ctx);
    assert(ctx.timer_fail_count == 1u);
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    mos_sched_unlock(hold);
#else
    assert(mos_run_once());
#endif
}

static void test_failed_state_force_flush(void)
{
    mos_nv_service_template_t ctx;
    mos_evt_t queue[8];
    uint8_t value = 0xA6u;

    setup(&ctx, queue, 8u, 0u, 100u);
    assert(mos_nv_service_template_set(&ctx, 0u, &value, sizeof(value)));
    test_drain();
    assert(ctx.ao.hsm.current == NV_TPL_S_COMMIT);

    assert(post_hw_result(&ctx, false));
    test_drain();
    assert(ctx.ao.hsm.current == NV_TPL_S_COMMIT);
    assert(post_hw_result(&ctx, false));
    test_drain();
    assert(ctx.fail_count == 2u);
    assert(ctx.dirty);
    assert(ctx.ao.hsm.current != NV_TPL_S_COMMIT);
    assert(ctx.flush_timer == 0u);

    assert(mos_nv_service_template_force_flush(&ctx));
    test_drain();
    assert(ctx.ao.hsm.current == NV_TPL_S_COMMIT);
    assert(ctx.retry_left == ctx.max_retry);
    assert(post_hw_result(&ctx, true));
    test_drain();
    assert(ctx.commit_count == 1u);
    assert(!ctx.dirty);
    assert(ctx.ao.hsm.current == NV_TPL_S_CLEAN);
}

static void test_commit_timeout_retries_then_force_flushes(void)
{
    mos_nv_service_template_t ctx;
    mos_evt_t queue[8];
    uint8_t value = 0x39u;

    setup(&ctx, queue, 8u, 0u, 5u);
    assert(mos_nv_service_template_set(&ctx, 0u, &value, sizeof(value)));
    test_drain();
    assert(ctx.ao.hsm.current == NV_TPL_S_COMMIT);
    mos_tick_advance(5u);
    test_drain();
#ifdef MOS_TIER2_BASELINE
    assert(ctx.ao.hsm.current == NV_TPL_S_FAILED);
#else
    assert(ctx.fail_count == 1u);
    assert(ctx.ao.hsm.current == NV_TPL_S_COMMIT);
    assert(s_hw_abort_write_count == 1u);
    assert(ctx.commit_timer != 0u);
    mos_tick_advance(5u);
    test_drain();
    assert(ctx.fail_count == 2u && ctx.dirty);
    assert(ctx.ao.hsm.current == NV_TPL_S_FAILED);
    assert(ctx.commit_timer == 0u);
    assert(s_hw_abort_write_count == 2u);
    assert(mos_nv_service_template_force_flush(&ctx));
    test_drain();
    assert(ctx.ao.hsm.current == NV_TPL_S_COMMIT);
    assert(ctx.commit_timer != 0u);
    assert(post_hw_result(&ctx, true));
    test_drain();
    assert(ctx.commit_count == 1u && !ctx.dirty);
    assert(ctx.ao.hsm.current == NV_TPL_S_CLEAN);
#endif
}

static void test_stale_hw_done_is_ignored_after_timeout(void)
{
    mos_nv_service_template_t ctx;
    mos_evt_t queue[8];
    mos_sched_status_t hold;
    uint8_t value = 0x58u;

    setup(&ctx, queue, 8u, 0u, 5u);
    assert(mos_nv_service_template_set(&ctx, 0u, &value, sizeof(value)));
    test_drain();
    assert(ctx.ao.hsm.current == NV_TPL_S_COMMIT);
    hold = test_hold();
    mos_tick_advance(5u);
    assert(post_hw_result(&ctx, true));
    test_flush(hold);
    assert(ctx.ao.hsm.current == NV_TPL_S_COMMIT);
    assert(ctx.commit_count == 0u && ctx.fail_count == 1u);
    assert(post_hw_result(&ctx, true));
    test_drain();
    assert(ctx.commit_count == 1u);
    assert(ctx.ao.hsm.current == NV_TPL_S_CLEAN);
}

int main(int argc, char **argv)
{
    if(argc == 2 && strcmp(argv[1], "NV1") == 0)
    {
        test_commit_timeout_retries_then_force_flushes();
        puts("mos NV service template selftest ok");
        return 0;
    }
    if(argc == 2 && strcmp(argv[1], "NV3") == 0)
    {
        test_stale_hw_done_is_ignored_after_timeout();
        puts("mos NV service template selftest ok");
        return 0;
    }
    assert(argc == 1);
#if MOS_KERNEL == MOS_KERNEL_COOP
    test_full_queue_keeps_shadow();
#endif
    test_dirty_posts_coalesce();
    test_timer_exhaustion_fails_closed();
    test_zero_delay_post_failure_is_counted();
    test_failed_state_force_flush();
    test_commit_timeout_retries_then_force_flushes();
    test_stale_hw_done_is_ignored_after_timeout();
    puts("mos NV service template selftest ok");
    return 0;
}
