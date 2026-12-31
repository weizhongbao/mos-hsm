/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 统计计数饱和边界：所有计数先设为 UINT32_MAX，走完每条会计数的路径后必须保持不变。
 * 本文件直接包含 mos_core.c 以访问 static 状态，构建时不能再链接 mos_core.c：
 *   gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT \
 *       mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/tests/mos_stats_boundary_cov_selftest.c
 * PREEMPT 下 post 会立即运行目标 AO，所以全程持调度锁攒事件，用 step_run() 临时放行。
 */
#define _POSIX_C_SOURCE 200809L

#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include "mos_core.c"
#include "mos_test_util.h"

#define CHECK(expr_) do { if(!(expr_)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr_); \
    return 1; \
} } while(0)

#if !MOS_ENABLE_STATS || !MOS_ENABLE_DEFER || !MOS_ENABLE_PUBSUB
#error "this boundary test requires the default stats, defer, pubsub, and timer features"
#endif

enum
{
    SIG_TEST = 42u,
    TEST_TOPIC = 0u
};

static sigjmp_buf s_idle_env;
static mos_sched_status_t s_hold; /* 全程持有的调度锁（COOP 下为空操作） */
static unsigned s_handled;        /* handler 处理过的业务事件数 */

/* SIGALRM 信号处理：longjmp 跳出 mos_run 的空闲循环。 */
static void escape_idle(int signal_number)
{
    (void)signal_number;
    siglongjmp(s_idle_env, 1);
}

/* 测试状态处理：仅统计 SIG_TEST 事件被处理的次数。 */
static mos_evt_rc_t state_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    if(evt->sig == SIG_TEST)
    {
        s_handled++;
    }
    return MOS_EVT_OK;
}

static const mos_state_t s_states[] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, state_handler),
    MOS_STATE(0u, state_handler)
};

/* 受管发布 acquire 回调：恒返回 false，用于触发发布失败路径。 */
static bool acquire_false(void *payload)
{
    (void)payload;
    return false;
}

/* 受管发布 release 回调：空操作，仅用于补足回调参数。 */
static void release_noop(void *payload)
{
    (void)payload;
}

/* 处理一个排队事件；返回是否有事件被处理。
 * COOP：mos_run_once 单步；PREEMPT：临时放行调度锁让就绪 AO 运行，再重新上锁。 */
static bool step_run(void)
{
#if MOS_KERNEL == MOS_KERNEL_COOP
    unsigned before = s_handled;

    (void)mos_run_once();
    return s_handled != before;
#else
    unsigned before = s_handled;

    mos_sched_unlock(s_hold);
    s_hold = mos_sched_lock(MOS_MAX_AO);
    return s_handled != before;
#endif
}

/* 主测试：把全部统计计数预置 UINT32_MAX，走一遍 post 成功/失败、
 * ISR 溢出、publish 失败、defer/recall、定时器武装/取消/到期/重试
 * 耗尽/孤儿及 mos_run 空闲路径，验证所有计数饱和不回绕且故障标志置位。 */
int main(void)
{
    mos_ao_t ao;
    mos_ao_cfg_t cfg = { 0 };
    mos_evt_t queue[1];
    mos_evt_t defer_storage[1];
    mos_evt_t evt;
    mos_defer_t defer;
    mos_timer_id_t timer_ids[MOS_MAX_TIMERS];
    mos_timer_id_t timer_id;
    uint8_t i;

    CHECK(mos_init());
    mos_priv_stats.post_ok_count = UINT32_MAX;
    mos_priv_stats.post_fail_count = UINT32_MAX;
    mos_priv_stats.dispatch_count = UINT32_MAX;
    mos_priv_stats.timer_arm_count = UINT32_MAX;
    mos_priv_stats.timer_cancel_count = UINT32_MAX;
    mos_priv_stats.timer_fire_count = UINT32_MAX;
    mos_priv_stats.hsm_transition_count = UINT32_MAX;
    mos_priv_stats.idle_count = UINT32_MAX;
    mos_priv_stats.isr_overflow_count = UINT32_MAX;
    mos_priv_stats.timer_drop_count = UINT32_MAX;
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    mos_priv_stats.activate_count = UINT32_MAX;
    mos_priv_stats.sched_lock_count = UINT32_MAX;
#endif

    cfg.name = "stats";
    cfg.queue_buf = queue;
    cfg.queue_size = 1u;
    cfg.states = s_states;
    cfg.state_count = 2u;
    cfg.prio = 1u;
    CHECK(mos_ao_init(&ao, &cfg));
    mos_priv_ao_accept(&ao);
    CHECK(mos_start());
    CHECK(mos_subscribe(&ao, TEST_TOPIC));
    CHECK(mos_hsm_transition(&ao, 1u));
    s_hold = test_hold();

    CHECK(mos_post(&ao, SIG_TEST, 0u, NULL));
    CHECK(!mos_post(&ao, SIG_TEST, 0u, NULL));
    mos_isr_enter();
    CHECK(!mos_post_isr(&ao, SIG_TEST, 0u, NULL));
    mos_isr_exit();
    CHECK(!mos_publish(TEST_TOPIC, SIG_TEST, 0u, NULL));
    CHECK(step_run());
    CHECK(!mos_priv_publish_managed(TEST_TOPIC, SIG_TEST, 0u, NULL,
                                    acquire_false, release_noop));

    CHECK(mos_defer_init(&defer, defer_storage, 1u));
    evt.sig = SIG_TEST;
    evt.src = MOS_AO_INVALID;
    evt.dst = ao.prio;
    evt.arg = 0u;
    evt.ptr = NULL;
    CHECK(mos_defer(&ao, &defer, &evt));
    CHECK(!mos_defer(&ao, &defer, &evt));
    CHECK(mos_post(&ao, SIG_TEST, 0u, NULL));
    CHECK(!mos_recall(&ao, &defer));
    CHECK(step_run());
    CHECK(mos_recall(&ao, &defer));
    CHECK(step_run());

    for(i = 0u; i < MOS_MAX_TIMERS; i++)
    {
        timer_ids[i] = mos_post_later(&ao, MOS_MAX_DELAY_MS, SIG_TEST, 0u, NULL);
        CHECK(timer_ids[i] != 0u);
    }
    CHECK(mos_post_later(&ao, 1u, SIG_TEST, 0u, NULL) == 0u);
    for(i = 0u; i < MOS_MAX_TIMERS; i++)
    {
        CHECK(mos_time_cancel(timer_ids[i]));
    }

    timer_id = mos_post_later(&ao, 1u, SIG_TEST, 0u, NULL);
    CHECK(timer_id != 0u);
    mos_tick_advance(1u);
    CHECK(ao.queue.count == 1u);
    CHECK(!mos_time_cancel(timer_id));
    CHECK(step_run());

    CHECK(mos_post(&ao, SIG_TEST, 0u, NULL));
    timer_id = mos_post_later(&ao, 0u, SIG_TEST, 0u, NULL);
    CHECK(timer_id != 0u);
    mos_tick_advance(0u);
    CHECK((mos_priv_stats.fault_flags & MOS_FAULT_TIMER_DROP) != 0u);
    CHECK(step_run());

    /* 孤儿定时器属于“不可能状态”，内核会 MOS_ASSERT；本文件与 mos_core.c 同一编译单元，
     * 无法覆盖弱断言钩子（默认停机），因此不在这里构造。 */

    CHECK(signal(SIGALRM, escape_idle) != SIG_ERR);
    if(sigsetjmp(s_idle_env, 1) == 0)
    {
        alarm(1u);
        mos_run();
        alarm(0u);
        CHECK(false);
    }
    alarm(0u);

    CHECK(mos_priv_stats.post_ok_count == UINT32_MAX);
    CHECK(mos_priv_stats.post_fail_count == UINT32_MAX);
    CHECK(mos_priv_stats.dispatch_count == UINT32_MAX);
    CHECK(mos_priv_stats.timer_arm_count == UINT32_MAX);
    CHECK(mos_priv_stats.timer_cancel_count == UINT32_MAX);
    CHECK(mos_priv_stats.timer_fire_count == UINT32_MAX);
    CHECK(mos_priv_stats.hsm_transition_count == UINT32_MAX);
    CHECK(mos_priv_stats.idle_count == UINT32_MAX);
    CHECK(mos_priv_stats.isr_overflow_count == UINT32_MAX);
    CHECK(mos_priv_stats.timer_drop_count == UINT32_MAX);
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    CHECK(mos_priv_stats.activate_count == UINT32_MAX);
    CHECK(mos_priv_stats.sched_lock_count == UINT32_MAX);
#endif
    CHECK((mos_priv_stats.fault_flags & (MOS_FAULT_QUEUE_OVERFLOW |
                                         MOS_FAULT_ISR_OVERFLOW |
                                         MOS_FAULT_TIMER_DROP)) ==
          (MOS_FAULT_QUEUE_OVERFLOW | MOS_FAULT_ISR_OVERFLOW |
           MOS_FAULT_TIMER_DROP));

    puts("mos stats boundary coverage selftest ok");
    return 0;
}
