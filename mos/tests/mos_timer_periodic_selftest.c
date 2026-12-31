/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 周期定时器固定相位、漏拍、满队、取消、停止和回绕回归；COOP、PREEMPT 共用。
 *   gcc -std=c99 -Wall -Wextra -Werror -I . -DMOS_KERNEL=MOS_KERNEL_COOP \
 *       mos_core.c mos_hsm.c mos_coop.c mos_preempt.c tests/mos_timer_periodic_selftest.c -o /tmp/mos_timer_periodic_qv
 *   gcc -std=c99 -Wall -Wextra -Werror -I . -DMOS_KERNEL=MOS_KERNEL_PREEMPT \
 *       mos_core.c mos_hsm.c mos_coop.c mos_preempt.c tests/mos_timer_periodic_selftest.c -o /tmp/mos_timer_periodic_qk
 */
#include "mos.h"
#include "mos_internal.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#if !MOS_ENABLE_TIMER_PERIODIC
#error "This selftest requires MOS_ENABLE_TIMER_PERIODIC"
#endif

enum
{
    SIG_PERIODIC = 1u,
    SIG_FILL
};

typedef struct
{
    mos_ao_t ao;
    mos_timer_id_t timer_id;
    uint32_t count;
    uint32_t next_expected;
    uint32_t period;
    uint32_t last_time;
    uint8_t check_phase;
    uint8_t cancel_in_handler;
    uint8_t cancel_result;
    uint8_t phase_error;
} test_ctx_t;

static uint32_t s_overflow_count;
static uint8_t s_overflow_prio[8];
static mos_sig_t s_overflow_sig[8];

static mos_evt_rc_t test_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    test_ctx_t *ctx = (test_ctx_t *)ao->user;

    if(evt->sig == SIG_PERIODIC)
    {
        ctx->last_time = mos_now_ms();
        ctx->count++;
        if(ctx->check_phase != 0u)
        {
            if(ctx->last_time != ctx->next_expected)
            {
                ctx->phase_error = 1u;
            }
            ctx->next_expected += ctx->period;
        }
        if(ctx->cancel_in_handler != 0u)
        {
            ctx->cancel_result = mos_time_cancel(ctx->timer_id) ? 1u : 0u;
            ctx->cancel_in_handler = 0u;
        }
    }
    return MOS_EVT_OK;
}

static const mos_state_t s_states[1] =
{
    MOS_STATE(MOS_HSM_ROOT_PARENT, test_handler)
};

void mos_on_overflow(const mos_ao_t *ao, const mos_evt_t *evt)
{
    if(s_overflow_count < (uint32_t)(sizeof(s_overflow_prio) / sizeof(s_overflow_prio[0])))
    {
        s_overflow_prio[s_overflow_count] = (ao != NULL) ? ao->prio : 0u;
        s_overflow_sig[s_overflow_count] = (evt != NULL) ? evt->sig : 0u;
    }
    s_overflow_count++;
}

static void setup(test_ctx_t *ctx, mos_evt_t *queue, uint8_t qsize, bool start)
{
    mos_ao_cfg_t cfg = { 0 };

    memset(ctx, 0, sizeof(*ctx));
    s_overflow_count = 0u;
    memset(s_overflow_prio, 0, sizeof(s_overflow_prio));
    memset(s_overflow_sig, 0, sizeof(s_overflow_sig));
    assert(mos_init());
    cfg.name = "periodic-test";
    cfg.user = ctx;
    cfg.queue_buf = queue;
    cfg.states = s_states;
    cfg.queue_size = qsize;
    cfg.state_count = 1u;
    cfg.prio = 1u;
    assert(mos_ao_init(&ctx->ao, &cfg));
    mos_priv_ao_accept(&ctx->ao);
    if(start)
    {
        assert(mos_ao_start(&ctx->ao));
    }
}

static void drain(void)
{
    while(mos_run_once())
    {
    }
}

static void test_phase_for_one_thousand_periods(void)
{
    test_ctx_t ctx;
    mos_evt_t queue[4];
    uint32_t i;

    setup(&ctx, queue, 4u, true);
    ctx.check_phase = 1u;
    ctx.next_expected = 1u;
    ctx.period = 3u;
    ctx.timer_id = mos_post_every(&ctx.ao, 1u, ctx.period, SIG_PERIODIC, 0u, NULL);
    assert(ctx.timer_id != 0u);
    for(i = 0u; i < 1u + 999u * ctx.period; i++)
    {
        mos_tick_advance(1u);
        drain();
    }
    assert(ctx.count == 1000u);
    assert(ctx.phase_error == 0u);
    assert(ctx.next_expected == 1u + 1000u * ctx.period);
    assert(mos_timer_active_count() == 1u);
    assert(mos_time_cancel(ctx.timer_id));
}

static void test_skip_missed_periods_without_drift(void)
{
    test_ctx_t ctx;
    mos_evt_t queue[4];

    setup(&ctx, queue, 4u, true);
    ctx.timer_id = mos_post_every(&ctx.ao, 2u, 5u, SIG_PERIODIC, 0u, NULL);
    assert(ctx.timer_id != 0u);
    mos_tick_advance(22u);
    drain();
    assert(ctx.count == 1u && ctx.last_time == 22u);
    mos_tick_advance(4u);
    drain();
    assert(ctx.count == 1u);
    mos_tick_advance(1u);
    drain();
    assert(ctx.count == 2u && ctx.last_time == 27u);
    assert(mos_time_cancel(ctx.timer_id));
}

static void test_full_queue_drops_one_beat(void)
{
    test_ctx_t ctx;
    mos_evt_t queue[1];
    mos_evt_t evt;

    setup(&ctx, queue, 1u, false);
    assert(mos_post(&ctx.ao, SIG_FILL, 0u, NULL));
    ctx.timer_id = mos_post_every(&ctx.ao, 1u, 2u, SIG_PERIODIC, 0u, NULL);
    assert(ctx.timer_id != 0u);
    mos_tick_advance(1u);
    assert(s_overflow_count == 1u);
    assert(s_overflow_prio[0] == ctx.ao.prio);
    assert(s_overflow_sig[0] == SIG_PERIODIC);
    assert(mos_timer_active_count() == 1u);
    assert(mos_priv_get(&ctx.ao, &evt) && evt.sig == SIG_FILL);
    mos_tick_advance(1u);
    assert(ctx.count == 0u);
    mos_tick_advance(1u);
    assert(mos_priv_get(&ctx.ao, &evt) && evt.sig == SIG_PERIODIC);
    assert(mos_timer_active_count() == 1u);
    assert(mos_time_cancel(ctx.timer_id));
}

static void test_cancel_in_handler_and_stop(void)
{
    test_ctx_t ctx;
    mos_evt_t queue[4];

    setup(&ctx, queue, 4u, true);
    ctx.timer_id = mos_post_every(&ctx.ao, 0u, 10u, SIG_PERIODIC, 0u, NULL);
    assert(ctx.timer_id != 0u);
    ctx.cancel_in_handler = 1u;
    mos_tick_advance(0u);
    drain();
    assert(ctx.count == 1u && ctx.cancel_result == 1u);
    assert(mos_timer_active_count() == 0u);

    ctx.timer_id = mos_post_every(&ctx.ao, 100u, 10u, SIG_PERIODIC, 0u, NULL);
    assert(ctx.timer_id != 0u);
    assert(mos_ao_stop(&ctx.ao));
    assert(mos_timer_active_count() == 0u);
    assert(!mos_time_cancel(ctx.timer_id));
}

static void test_wraparound_and_validation(void)
{
    test_ctx_t ctx;
    mos_evt_t queue[4];

    setup(&ctx, queue, 4u, true);
    mos_tick_advance(UINT32_MAX - 2u);
    assert(mos_now_ms() == UINT32_MAX - 2u);
    ctx.timer_id = mos_post_every(&ctx.ao, 2u, 3u, SIG_PERIODIC, 0u, NULL);
    assert(ctx.timer_id != 0u);
    mos_tick_advance(2u);
    drain();
    assert(ctx.count == 1u && ctx.last_time == UINT32_MAX);
    mos_tick_advance(3u);
    drain();
    assert(ctx.count == 2u && ctx.last_time == 2u);
    assert(mos_time_cancel(ctx.timer_id));

    assert(mos_post_every(&ctx.ao, 0u, 0u, SIG_PERIODIC, 0u, NULL) == 0u);
    assert(mos_post_every(&ctx.ao, 0u, MOS_MAX_DELAY_MS + 1u,
                          SIG_PERIODIC, 0u, NULL) == 0u);
    assert(mos_post_every(NULL, 1u, 1u, SIG_PERIODIC, 0u, NULL) == 0u);
    assert(mos_post_every(&ctx.ao, 1u, 1u, MOS_SIG_INIT, 0u, NULL) == 0u);
}

int main(void)
{
    test_phase_for_one_thousand_periods();
    test_skip_missed_periods_without_drift();
    test_full_queue_drops_one_beat();
    test_cancel_in_handler_and_stop();
    test_wraparound_and_validation();
    puts("mos periodic timer selftest ok");
    return 0;
}
