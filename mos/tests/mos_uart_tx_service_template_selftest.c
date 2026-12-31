/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"
#include "mos_test_util.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t s_hw_stop_count;
static bool s_fill_next_post;
static mos_ao_t *s_fill_ao;
static bool test_mos_post(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr);
#include "../templates/mos_uart_tx_service_template.h"
void mos_uart_tx_service_template_port_start(mos_uart_tx_service_template_t *ctx,
                                             const uint8_t *data, uint16_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
}
void mos_uart_tx_service_template_port_stop(mos_uart_tx_service_template_t *ctx)
{
    (void)ctx;
    s_hw_stop_count++;
}
#define mos_post test_mos_post
#include "../templates/mos_uart_tx_service_template.c"
#undef mos_post

static bool post_tx_event(mos_uart_tx_service_template_t *ctx, mos_sig_t sig)
{
#ifdef MOS_TIER3_BASELINE
    mos_isr_enter();
    {
        bool ok = mos_post_isr(&ctx->ao, sig, 0u, NULL);
        mos_isr_exit();
        return ok;
    }
#else
    bool ok;
    mos_isr_enter();
    if(sig == UART_TX_TPL_EVT_DONE)
    {
        ok = mos_uart_tx_service_template_tx_done_isr(ctx);
    }
    else
    {
        ok = mos_uart_tx_service_template_tx_error_isr(ctx);
    }
    mos_isr_exit();
    return ok;
#endif
}

static void tx_event(mos_uart_tx_service_template_t *ctx, mos_sig_t sig)
{
    assert(post_tx_event(ctx, sig));
    test_drain();
}

static void setup(mos_uart_tx_service_template_t *ctx, mos_evt_t *queue,
                  uint8_t qsize, uint32_t timeout_ms)
{
    assert(mos_init());
#ifndef MOS_TIER2_BASELINE
    assert(!mos_uart_tx_service_template_init(ctx, queue, qsize, 5u, 0u));
    assert(mos_uart_tx_service_template_init(ctx, queue, qsize, 5u, timeout_ms));
#else
    (void)timeout_ms;
    assert(mos_uart_tx_service_template_init(ctx, queue, qsize, 5u, 10u));
#endif
    s_hw_stop_count = 0u;
    s_fill_next_post = false;
    s_fill_ao = NULL;
    assert(mos_start());
}

static bool test_mos_post(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr)
{
    if(s_fill_next_post && ao == s_fill_ao)
    {
        s_fill_next_post = false;
        if(!mos_post(ao, 0x40u, 0u, NULL))
        {
            return false;
        }
    }
    return mos_post(ao, sig, arg, ptr);
}

static void fill_timers(mos_ao_t *ao)
{
    uint16_t i;

    for(i = 0u; i < MOS_MAX_TIMERS; i++)
    {
        assert(mos_post_later(ao, MOS_MAX_DELAY_MS, 0x40u, i, NULL) != 0u);
    }
}

static void test_active_slot_ownership_and_fifo(void)
{
    mos_uart_tx_service_template_t ctx;
    mos_evt_t queue[8];
    static const uint8_t a[] = { 'A' };
    static const uint8_t b[] = { 'B' };
    static const uint8_t c[] = { 'C' };
    static const uint8_t d[] = { 'D' };
    static const uint8_t e[] = { 'E' };
    static const uint8_t x[] = { 'X' };
    static const uint8_t y[] = { 'Y' };

    setup(&ctx, queue, 8u, 10u);
    assert(mos_uart_tx_service_template_send_copy(&ctx, a, sizeof(a)));
    test_drain();
    assert(ctx.tx_busy);
    assert(ctx.active_len == sizeof(a));
    assert(memcmp(ctx.active_ptr, a, sizeof(a)) == 0);

    assert(mos_uart_tx_service_template_send_copy(&ctx, b, sizeof(b)));
    assert(mos_uart_tx_service_template_send_copy(&ctx, c, sizeof(c)));
    assert(mos_uart_tx_service_template_send_copy(&ctx, d, sizeof(d)));
    assert(!mos_uart_tx_service_template_send_copy(&ctx, e, sizeof(e)));
    assert(ctx.count == UART_TX_TPL_DEPTH);
    assert(memcmp(ctx.active_ptr, a, sizeof(a)) == 0);

    tx_event(&ctx, UART_TX_TPL_EVT_DONE);
    assert(ctx.tx_busy && ctx.active_ptr != NULL);
    assert(memcmp(ctx.active_ptr, b, sizeof(b)) == 0);
    tx_event(&ctx, UART_TX_TPL_EVT_DONE);
    assert(ctx.tx_busy && memcmp(ctx.active_ptr, c, sizeof(c)) == 0);
    tx_event(&ctx, UART_TX_TPL_EVT_DONE);
    assert(ctx.tx_busy && memcmp(ctx.active_ptr, d, sizeof(d)) == 0);
    tx_event(&ctx, UART_TX_TPL_EVT_DONE);
    assert(!ctx.tx_busy && ctx.count == 0u);

    assert(mos_uart_tx_service_template_send_copy(&ctx, x, sizeof(x)));
    test_drain();
    assert(mos_uart_tx_service_template_send_copy(&ctx, y, sizeof(y)));
    tx_event(&ctx, UART_TX_TPL_EVT_ERROR);
    assert(ctx.error_count == 1u);
    assert(s_hw_stop_count == 1u);
    assert(ctx.tx_busy && memcmp(ctx.active_ptr, y, sizeof(y)) == 0);
    tx_event(&ctx, UART_TX_TPL_EVT_DONE);
    assert(!ctx.tx_busy && ctx.count == 0u);
}

static void test_kick_failure_rolls_back_enqueue(void)
{
    mos_uart_tx_service_template_t ctx;
    mos_evt_t queue[1];
    mos_sched_status_t hold;
    static const uint8_t fill[] = { 'F' };
    static const uint8_t ok[] = { 'O' };

    setup(&ctx, queue, 1u, 10u);
    hold = test_hold();
    assert(mos_post(&ctx.ao, 0x40u, 0u, NULL));
    assert(!mos_uart_tx_service_template_send_copy(&ctx, fill, sizeof(fill)));
    assert(ctx.count == 0u);
    assert(ctx.drop_count == 1u);
    assert(!ctx.kick_pending);
    assert(ctx.tail == ctx.head);
    test_flush(hold);

    assert(mos_uart_tx_service_template_send_copy(&ctx, ok, sizeof(ok)));
    test_drain();
    assert(ctx.tx_busy && memcmp(ctx.active_ptr, ok, sizeof(ok)) == 0);
    tx_event(&ctx, UART_TX_TPL_EVT_DONE);
    assert(!ctx.tx_busy && ctx.count == 0u);
}

static void test_lost_done_times_out_and_starts_next(void)
{
    mos_uart_tx_service_template_t ctx;
    mos_evt_t queue[8];
    static const uint8_t a[] = { 'A' };
    static const uint8_t b[] = { 'B' };

    setup(&ctx, queue, 8u, 10u);
    assert(mos_uart_tx_service_template_send_copy(&ctx, a, sizeof(a)));
    assert(mos_uart_tx_service_template_send_copy(&ctx, b, sizeof(b)));
    test_drain();
    assert(ctx.tx_busy && memcmp(ctx.active_ptr, a, sizeof(a)) == 0);
    mos_tick_advance(10u);
    test_drain();
#ifdef MOS_TIER2_BASELINE
    assert(!ctx.tx_busy);
#else
    assert(ctx.tx_timeout_count == 1u);
    assert(ctx.error_count == 1u);
    assert(s_hw_stop_count == 1u);
    assert(ctx.tx_busy && memcmp(ctx.active_ptr, b, sizeof(b)) == 0);
    assert(ctx.count == 1u);
    tx_event(&ctx, UART_TX_TPL_EVT_DONE);
    assert(!ctx.tx_busy && ctx.count == 0u);
#endif
}

static void test_stale_done_does_not_complete_next_tx(void)
{
    mos_uart_tx_service_template_t ctx;
    mos_evt_t queue[8];
    mos_sched_status_t hold;
    static const uint8_t a[] = { 'A' };
    static const uint8_t b[] = { 'B' };

    setup(&ctx, queue, 8u, 10u);
    assert(mos_uart_tx_service_template_send_copy(&ctx, a, sizeof(a)));
    assert(mos_uart_tx_service_template_send_copy(&ctx, b, sizeof(b)));
    test_drain();
    hold = test_hold();
    mos_tick_advance(10u);
    assert(post_tx_event(&ctx, UART_TX_TPL_EVT_DONE));
    test_flush(hold);
    assert(ctx.tx_busy && ctx.count == 1u);
    assert(ctx.sent_frames == 0u);
    assert(memcmp(ctx.active_ptr, b, sizeof(b)) == 0);
    tx_event(&ctx, UART_TX_TPL_EVT_DONE);
    assert(!ctx.tx_busy && ctx.count == 0u);
}

static void test_timeout_arm_failure_drops_once(void)
{
    mos_uart_tx_service_template_t ctx;
    mos_evt_t queue[1];
    mos_sched_status_t hold;
    static const uint8_t a[] = { 'A' };

    setup(&ctx, queue, 1u, 10u);
    fill_timers(&ctx.ao);
    hold = test_hold();
    assert(mos_uart_tx_service_template_send_copy(&ctx, a, sizeof(a)));
    s_fill_ao = &ctx.ao;
    s_fill_next_post = true;
    test_flush(hold);
    s_fill_next_post = false;
#ifdef MOS_TIER2_BASELINE
    assert(!ctx.tx_busy);
#else
    assert(!ctx.tx_busy);
    assert(ctx.count == 0u);
    assert(ctx.error_count == 1u);
    assert(ctx.tx_timeout_count == 0u);
    assert(s_hw_stop_count == 0u);
#endif
}

int main(int argc, char **argv)
{
    if(argc == 1 || strcmp(argv[1], "UT1") == 0)
    {
        test_active_slot_ownership_and_fifo();
    }
    if(argc == 1 || strcmp(argv[1], "UT3") == 0)
    {
        test_kick_failure_rolls_back_enqueue();
    }
    if(argc == 1 || strcmp(argv[1], "UT2") == 0)
    {
        test_lost_done_times_out_and_starts_next();
        test_timeout_arm_failure_drops_once();
    }
    if(argc == 1 || strcmp(argv[1], "UT2_LOST") == 0)
    {
        test_lost_done_times_out_and_starts_next();
    }
    if(argc == 1 || strcmp(argv[1], "UT2_ARM") == 0)
    {
        test_timeout_arm_failure_drops_once();
    }
    if(argc == 1 || strcmp(argv[1], "UT3_SEQ") == 0)
    {
        test_stale_done_does_not_complete_next_tx();
    }
    assert(argc == 1 || strcmp(argv[1], "UT1") == 0 ||
           strcmp(argv[1], "UT3") == 0 || strcmp(argv[1], "UT2") == 0 ||
           strcmp(argv[1], "UT2_LOST") == 0 ||
           strcmp(argv[1], "UT2_ARM") == 0 ||
           strcmp(argv[1], "UT3_SEQ") == 0);
    puts("PASS mos_uart_tx_service_template_selftest");
    return 0;
}
