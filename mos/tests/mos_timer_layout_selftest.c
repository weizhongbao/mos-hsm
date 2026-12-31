/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 白盒回归：句柄代际、回绕空闲时间、PM 锁和满队不重试路径；COOP、PREEMPT 共用。
 * 本文件直接包含 mos_core.c，构建时不能再链接 mos_core.c：
 *   gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT \
 *       mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/tests/mos_timer_layout_selftest.c
 */
#include "mos_core.c"

#include <assert.h>
#include <stdio.h>

#if MOS_ENABLE_TICKLESS
void mos_tickless_idle_hook(void)
{
}
#endif

static mos_evt_rc_t noop_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_OK;
}

static const mos_state_t noop_states[1] =
{
    MOS_STATE(MOS_HSM_ROOT_PARENT, noop_handler)
};

int main(void)
{
    mos_ao_t ao;
    mos_ao_cfg_t cfg = { 0 };
    mos_evt_t queue[1];
    mos_evt_t evt;
    mos_timer_id_t first;
    mos_timer_id_t second;
    mos_timer_id_t stale;
    unsigned i = 0u;

    (void)i;
    assert(mos_init());
    assert(sizeof(mos_hsm_t) == ((sizeof(void *) == 4u) ? 12u : 16u));
#if MOS_ENABLE_PM_LOCK
    assert(!mos_pm_is_locked());
    assert(!mos_pm_unlock());
    assert(mos_pm_lock());
    assert(mos_pm_lock());
    assert(mos_pm_is_locked());
#if MOS_ENABLE_TICKLESS
    assert(mos_idle_timeout(100u) == 0u);
#endif
    assert(mos_pm_unlock());
    assert(mos_pm_is_locked());
    assert(mos_pm_unlock());
    assert(!mos_pm_is_locked());
    for(i = 0u; i < UINT8_MAX; i++) { assert(mos_pm_lock()); }
    for(i = 0u; i < UINT8_MAX; i++) { assert(mos_pm_unlock()); }
    assert(!mos_pm_is_locked());
    for(i = 0u; i < UINT8_MAX; i++) { assert(mos_pm_lock()); }
    assert(!mos_pm_lock());
    for(i = 0u; i < 256u; i++) { assert(!mos_pm_unlock()); }
    assert(mos_pm_is_locked());
    assert(mos_init());
    assert(!mos_pm_is_locked());
#endif

    cfg.name = "timer-layout";
    cfg.queue_buf = queue;
    cfg.queue_size = 1u;
    cfg.states = noop_states;
    cfg.state_count = 1u;
    cfg.prio = 1u;
    assert(mos_ao_init(&ao, &cfg));
    mos_priv_ao_accept(&ao);
    first = mos_post_later(&ao, 1000u, 1u, 0u, NULL);
    assert(first != 0u && (first & 0xFFu) != 0u);
    second = mos_post_later(&ao, 50u, 2u, 0u, NULL);
    assert(second != 0u && second != first);
    assert((second & 0xFFu) != (first & 0xFFu));
    stale = second;
    assert(mos_time_cancel(second));
    second = mos_post_later(&ao, 60u, 2u, 0u, NULL);
    assert(second != 0u && (second & 0xFFu) == (stale & 0xFFu));
    assert(second != stale);
    assert(!mos_time_cancel(stale));
    assert(!mos_time_cancel((mos_timer_id_t)(second ^ (1u << 8))));
    assert(mos_time_cancel(second));
    assert(mos_time_cancel(first));
    assert(mos_timer_active_count() == 0u);

#if MOS_ENABLE_TICKLESS
    assert(mos_idle_timeout(100u) == 100u);
    s_now_ms = UINT32_MAX - 4u;
    first = mos_post_later(&ao, 10u, 1u, 0u, NULL);
    assert(mos_idle_timeout(100u) == 10u);
    mos_tick_advance(3u);
    assert(mos_idle_timeout(100u) == 7u);
    mos_tick_advance(7u);
    assert(mos_idle_timeout(100u) == 100u);
    assert(mos_priv_get(&ao, &evt));
    assert(mos_idle_timeout(100u) == 100u);
    assert(!mos_time_cancel(first));
#endif

    assert(mos_post(&ao, 3u, 0u, NULL));
    first = mos_post_later(&ao, 0u, 4u, 0u, NULL);
    mos_tick_advance(0u);
    assert(mos_priv_get(&ao, &evt));
    mos_tick_advance(1u);
    assert(!mos_priv_get(&ao, &evt));
    assert(!mos_time_cancel(first));

    assert(mos_post(&ao, 3u, 0u, NULL));
    first = mos_post_later(&ao, 0u, 4u, 0u, NULL);
    mos_tick_advance(1u);
    assert(!mos_time_cancel(first));
    assert(mos_timer_active_count() == 0u);
    printf("timer layout=%u hsm=%u id=%u tickless=%u ok\n",
           (unsigned)sizeof(mos_timer_t), (unsigned)sizeof(mos_hsm_t),
           (unsigned)sizeof(mos_timer_id_t),
           (unsigned)MOS_ENABLE_TICKLESS);
    return 0;
}
