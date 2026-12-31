/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"
#include "mos_test_util.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t s_hw_abort_count;
static uint32_t s_hw_send_count;
static uint32_t s_last_tx_id;
#include "../templates/mos_can_service_template.h"
void mos_can_service_template_port_send(mos_can_service_template_t *ctx,
                                        const mos_can_tpl_frame_t *frame)
{
    (void)ctx;
    s_last_tx_id = frame->id;
    s_hw_send_count++;
}
void mos_can_service_template_port_abort(mos_can_service_template_t *ctx)
{
    (void)ctx;
    s_hw_abort_count++;
}
void mos_can_service_template_port_recover(mos_can_service_template_t *ctx)
{
    (void)ctx;
}
#include "../templates/mos_can_service_template.c"

static void setup(mos_can_service_template_t *ctx, mos_evt_t *queue,
                  uint32_t heartbeat_ms, uint32_t timeout_ms)
{
    assert(mos_init());
#ifndef MOS_TIER2_BASELINE
    assert(!mos_can_service_template_init(ctx, queue, 8u, 5u,
                                         heartbeat_ms, 5u, 0u));
    assert(mos_can_service_template_init(ctx, queue, 8u, 5u,
                                         heartbeat_ms, 5u,
                                         timeout_ms));
#else
    (void)heartbeat_ms;
    (void)timeout_ms;
    assert(mos_can_service_template_init(ctx, queue, 8u, 5u, 10u, 5u, 10u));
#endif
    s_hw_abort_count = 0u;
    s_hw_send_count = 0u;
    s_last_tx_id = 0u;
    assert(mos_start());
}

static bool post_tx_done(mos_can_service_template_t *ctx)
{
#ifdef MOS_TIER3_BASELINE
    return mos_post(&ctx->ao, CAN_TPL_EVT_TX_DONE, 0u, NULL);
#else
    mos_isr_enter();
    {
        bool ok = mos_can_service_template_tx_done_isr(ctx);
        mos_isr_exit();
        return ok;
    }
#endif
}

static void test_recovery_restarts_queue_and_heartbeat(void)
{
    mos_can_service_template_t ctx;
    mos_evt_t queue[8];
    mos_can_tpl_frame_t frame;
    mos_sched_status_t hold;

    setup(&ctx, queue, 10u, 10u);
    memset(&frame, 0, sizeof(frame));
    frame.id = 0x123u;
    frame.dlc = 1u;
    frame.data[0] = 0x5Au;

    hold = test_hold();
    mos_isr_enter();
    assert(mos_can_service_template_bus_off_isr(&ctx));
    mos_isr_exit();
    assert(mos_can_service_template_send(&ctx, &frame));
    assert(ctx.tx_count == 1u);
    assert(ctx.tx_kick_pending);
    test_flush(hold);
    assert(mos_ao_state(&ctx.ao) == CAN_TPL_S_BUS_OFF);
    assert(ctx.tx_count == 1u);

    mos_tick_advance(5u);
    test_drain();
    assert(mos_ao_state(&ctx.ao) == CAN_TPL_S_ACTIVE);
    assert(ctx.tx_busy);
    assert(!ctx.tx_kick_pending);
    assert(ctx.tx_count == 0u);

    assert(post_tx_done(&ctx));
    test_drain();
    assert(ctx.sent_count == 1u);
    assert(!ctx.tx_busy);
    assert(ctx.heartbeat_timer != 0u);

    mos_tick_advance(10u);
    test_drain();
    assert(ctx.tx_busy);
    assert(ctx.tx_count == 0u);
    assert(ctx.heartbeat_timer != 0u);
    assert(post_tx_done(&ctx));
    test_drain();
    assert(ctx.sent_count == 2u);
    assert(!ctx.tx_busy);
}

static void test_lost_tx_done_times_out_and_starts_next(void)
{
    mos_can_service_template_t ctx;
    mos_evt_t queue[8];
    mos_can_tpl_frame_t a;
    mos_can_tpl_frame_t b;
    mos_sched_status_t hold;

    setup(&ctx, queue, 0u, 10u);
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    a.id = 0x101u;
    b.id = 0x102u;
    hold = test_hold();
    assert(mos_can_service_template_send(&ctx, &a));
    assert(mos_can_service_template_send(&ctx, &b));
    test_flush(hold);
    assert(ctx.tx_busy && ctx.tx_count == 1u);
    mos_tick_advance(10u);
    test_drain();
#ifdef MOS_TIER2_BASELINE
    assert(!ctx.tx_busy);
#else
    assert(ctx.tx_timeout_count == 1u);
    assert(ctx.tx_error_count == 1u);
    assert(s_hw_abort_count == 1u);
    assert(s_hw_send_count == 2u);
    assert(ctx.sent_count == 0u);
    assert(ctx.tx_busy && ctx.tx_count == 0u);
    assert(post_tx_done(&ctx));
    test_drain();
    assert(ctx.sent_count == 1u && !ctx.tx_busy);
#endif
}

static void test_stale_done_does_not_complete_next_tx(void)
{
    mos_can_service_template_t ctx;
    mos_evt_t queue[8];
    mos_can_tpl_frame_t a;
    mos_can_tpl_frame_t b;
    mos_sched_status_t hold;

    setup(&ctx, queue, 0u, 10u);
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    a.id = 0x201u;
    b.id = 0x202u;
    assert(mos_can_service_template_send(&ctx, &a));
    assert(mos_can_service_template_send(&ctx, &b));
    test_drain();
    hold = test_hold();
    mos_tick_advance(10u);
    assert(post_tx_done(&ctx));
    test_flush(hold);
    assert(ctx.tx_busy && ctx.tx_count == 0u);
    assert(ctx.sent_count == 0u && s_hw_send_count == 2u);
    assert(post_tx_done(&ctx));
    test_drain();
    assert(!ctx.tx_busy && ctx.sent_count == 1u);
}

static void test_kick_failure_rolls_back_frame(void)
{
    mos_can_service_template_t ctx;
    mos_evt_t queue[8];
    mos_can_tpl_frame_t rejected;
    mos_can_tpl_frame_t accepted;
    mos_sched_status_t hold;
    uint8_t i;

    setup(&ctx, queue, 0u, 10u);
    memset(&rejected, 0, sizeof(rejected));
    memset(&accepted, 0, sizeof(accepted));
    rejected.id = 0x301u;
    accepted.id = 0x302u;

    hold = test_hold();
    for(i = 0u; i < 8u; ++i)
    {
        assert(mos_post(&ctx.ao, 0x70u, i, NULL));
    }
    assert(!mos_can_service_template_send(&ctx, &rejected));
    assert(ctx.tx_count == 0u && ctx.drop_count == 1u);
    test_flush(hold);

    assert(mos_can_service_template_send(&ctx, &accepted));
    test_drain();
    assert(s_hw_send_count == 1u && s_last_tx_id == accepted.id);
}

int main(int argc, char **argv)
{
    if(argc == 1 || strcmp(argv[1], "CN1") == 0)
    {
        test_recovery_restarts_queue_and_heartbeat();
    }
    if(argc == 1 || strcmp(argv[1], "CN2") == 0)
    {
        test_lost_tx_done_times_out_and_starts_next();
    }
    if(argc == 1 || strcmp(argv[1], "CN3") == 0)
    {
        test_stale_done_does_not_complete_next_tx();
    }
    if(argc == 1 || strcmp(argv[1], "CN4") == 0)
    {
        test_kick_failure_rolls_back_frame();
    }
    assert(argc == 1 || strcmp(argv[1], "CN1") == 0 ||
           strcmp(argv[1], "CN2") == 0 || strcmp(argv[1], "CN3") == 0 ||
           strcmp(argv[1], "CN4") == 0);
    puts("PASS mos_can_service_template_selftest");
    return 0;
}
