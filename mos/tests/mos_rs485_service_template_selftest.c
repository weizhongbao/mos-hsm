/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖 RS-485 请求占用、发送超时与正常发送完成路径；COOP、PREEMPT 共用。 */
#include "mos.h"
#include "mos_test_util.h"

#include <stdio.h>
#include <string.h>

static uint32_t s_stop_tx_count;
static bool s_fill_queue_on_stop;
#include "../templates/mos_rs485_service_template.h"
void mos_rs485_service_template_port_dir_tx(mos_rs485_service_template_t *ctx)
{
    (void)ctx;
}
void mos_rs485_service_template_port_dir_rx(mos_rs485_service_template_t *ctx)
{
    (void)ctx;
}
void mos_rs485_service_template_port_send(mos_rs485_service_template_t *ctx,
                                          const uint8_t *data, uint16_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
}
void mos_rs485_service_template_port_stop_tx(mos_rs485_service_template_t *ctx)
{
    s_stop_tx_count++;
    if(s_fill_queue_on_stop)
    {
        s_fill_queue_on_stop = false;
        (void)mos_post(&ctx->ao, 0x70u, 0u, NULL);
    }
}
#include "../templates/mos_rs485_service_template.c"

#define CHECK(label_, condition_) \
    do \
    { \
        if(!(condition_)) \
        { \
            printf("FAIL %s\n", label_); \
            return false; \
        } \
    } while(0)

static bool init_service(mos_rs485_service_template_t *ctx, mos_evt_t *queue,
                         uint8_t qsize, uint32_t tx_timeout_ms)
{
#if defined(MOS_RS485_TEMPLATE_HAS_TX_TIMEOUT)
    return mos_rs485_service_template_init(ctx, queue, qsize, 5u, 1u,
                                           50u, tx_timeout_ms);
#else
    (void)tx_timeout_ms;
    return mos_rs485_service_template_init(ctx, queue, qsize, 5u, 1u, 50u, 10u);
#endif
}

static bool setup_service(mos_rs485_service_template_t *ctx, mos_evt_t *queue,
                          uint8_t qsize, uint32_t tx_timeout_ms)
{
    return mos_init() && init_service(ctx, queue, qsize, tx_timeout_ms) &&
           mos_start();
}

static bool test_request_pending_until_idle(void)
{
    mos_rs485_service_template_t ctx;
    mos_evt_t queue[8];
    uint8_t response = 3u;
    bool posted;
    static const uint8_t first[] = { 1u, 2u };
    static const uint8_t second[] = { 4u, 5u };

    CHECK("T1 setup", setup_service(&ctx, queue, 8u, 20u));
    CHECK("T1 first request", mos_rs485_service_template_request(
              &ctx, first, sizeof(first)));
    test_drain();
    CHECK("T1 busy request accepted",
          !mos_rs485_service_template_request(&ctx, second, sizeof(second)));
    CHECK("T1 tx buffer changed",
          ctx.tx_len == sizeof(first) &&
          memcmp(ctx.tx_buf, first, sizeof(first)) == 0);

    mos_isr_enter();
    posted = mos_rs485_service_template_tx_done_isr(&ctx);
    mos_isr_exit();
    CHECK("T1 tx done post", posted);
    test_drain();
    mos_isr_enter();
    posted = mos_rs485_service_template_rx_frame_isr(&ctx, &response,
                                                      sizeof(response));
    mos_isr_exit();
    CHECK("T1 response post", posted);
    test_drain();
    CHECK("T1 returned idle", ctx.ao.hsm.current == RS485_TPL_S_IDLE);
    CHECK("T1 request after idle",
          mos_rs485_service_template_request(&ctx, second, sizeof(second)));
    return true;
}

#if defined(MOS_RS485_TEMPLATE_HAS_TX_TIMEOUT)
static bool test_zero_timeout_rejected(void)
{
    mos_rs485_service_template_t ctx;
    mos_evt_t queue[2];

    CHECK("T2 zero timeout setup", mos_init());
    CHECK("T2 zero timeout accepted",
          !mos_rs485_service_template_init(&ctx, queue, 2u, 5u, 1u, 0u, 10u));
    CHECK("T2 zero TX timeout accepted",
          !mos_rs485_service_template_init(&ctx, queue, 2u, 5u, 1u, 50u, 0u));
    return true;
}

static bool test_tx_timeout_returns_idle(void)
{
    mos_rs485_service_template_t ctx;
    mos_evt_t queue[8];
    static const uint8_t frame[] = { 1u, 2u, 3u };
    uint32_t stale_generation;

    CHECK("T2 timeout setup", setup_service(&ctx, queue, 8u, 10u));
    CHECK("T2 timeout request",
          mos_rs485_service_template_request(&ctx, frame, sizeof(frame)));
    test_drain();
    CHECK("T2 timeout armed", ctx.rsp_timer != 0u);
    stale_generation = ctx.rsp_generation - 1u;
    CHECK("T2 stale timeout post",
          mos_post(&ctx.ao, RS485_TPL_EVT_TX_TIMEOUT, stale_generation, NULL));
    test_drain();
    CHECK("T2 stale timeout ignored",
          ctx.ao.hsm.current == RS485_TPL_S_TX_BUSY &&
          ctx.tx_timeout_count == 0u);
    mos_tick_advance(ctx.tx_timeout_ms + 1u);
    test_drain();
    CHECK("T2 timeout count", ctx.tx_timeout_count == 1u);
    CHECK("T2 timeout idle", ctx.ao.hsm.current == RS485_TPL_S_IDLE);
    CHECK("T2 timeout direction", !ctx.dir_tx);
    return true;
}

static bool test_request_post_failure_releases_pending(void)
{
    mos_rs485_service_template_t ctx;
    mos_evt_t queue[1];
    mos_sched_status_t hold;
    static const uint8_t frame[] = { 1u };

    CHECK("T1 post-failure setup", setup_service(&ctx, queue, 1u, 10u));
    hold = test_hold();
    CHECK("T1 post-failure fill", mos_post(&ctx.ao, 0x70u, 0u, NULL));
    CHECK("T1 full queue accepted request",
          !mos_rs485_service_template_request(&ctx, frame, sizeof(frame)));
    CHECK("T1 failed post kept pending", !ctx.req_pending);
    test_flush(hold);
    CHECK("T1 request after failed post",
          mos_rs485_service_template_request(&ctx, frame, sizeof(frame)));
    return true;
}

static bool test_stale_tx_done_does_not_complete_next_send(void)
{
    mos_rs485_service_template_t ctx;
    mos_evt_t queue[8];
    mos_sched_status_t hold;
    static const uint8_t first[] = { 1u };
    static const uint8_t second[] = { 2u };

    CHECK("T3 setup", setup_service(&ctx, queue, 8u, 10u));
    CHECK("T3 request 1",
          mos_rs485_service_template_request(&ctx, first, sizeof(first)));
    test_drain();
    hold = test_hold();
    mos_tick_advance(ctx.tx_timeout_ms);
    memcpy(ctx.tx_buf, second, sizeof(second));
    ctx.tx_len = sizeof(second);
    ctx.req_pending = true;
    CHECK("T3 queue next request",
          mos_post(&ctx.ao, RS485_TPL_EVT_REQ, 0u, NULL));
    mos_isr_enter();
    CHECK("T3 stale completion post",
          mos_rs485_service_template_tx_done_isr(&ctx));
    mos_isr_exit();
    test_flush(hold);
    CHECK("T3 stale completion changed state",
          ctx.ao.hsm.current == RS485_TPL_S_TX_BUSY && ctx.tx_seq == 2u);
    mos_isr_enter();
    CHECK("T3 current completion post",
          mos_rs485_service_template_tx_done_isr(&ctx));
    mos_isr_exit();
    test_drain();
    CHECK("T3 current completion not accepted",
          ctx.ao.hsm.current == RS485_TPL_S_WAIT_RSP);
    return true;
}

static bool test_tx_done_keeps_response_path(void)
{
    mos_rs485_service_template_t ctx;
    mos_evt_t queue[8];
    uint8_t response = 9u;
    bool posted;
    static const uint8_t frame[] = { 7u, 8u };

    CHECK("T2 tx-done setup", setup_service(&ctx, queue, 8u, 20u));
    CHECK("T2 tx-done request",
          mos_rs485_service_template_request(&ctx, frame, sizeof(frame)));
    test_drain();
    mos_isr_enter();
    posted = mos_rs485_service_template_tx_done_isr(&ctx);
    mos_isr_exit();
    CHECK("T2 tx-done post", posted);
    test_drain();
    CHECK("T2 tx-done wait response",
          ctx.ao.hsm.current == RS485_TPL_S_WAIT_RSP &&
          ctx.tx_timeout_count == 0u && !ctx.dir_tx);
    mos_isr_enter();
    posted = mos_rs485_service_template_rx_frame_isr(&ctx, &response,
                                                      sizeof(response));
    mos_isr_exit();
    CHECK("T2 tx-done response", posted);
    test_drain();
    CHECK("T2 tx-done returns idle",
          ctx.ao.hsm.current == RS485_TPL_S_IDLE);
    return true;
}

static bool test_tx_timeout_timer_exhaustion(void)
{
    mos_rs485_service_template_t ctx;
    mos_evt_t queue[1];
    mos_timer_id_t timers[MOS_MAX_TIMERS];
    static const uint8_t frame[] = { 1u };
    static const uint8_t next[] = { 2u };
    mos_sched_status_t hold;
    mos_timer_id_t tx_timer;
    uint16_t i;

    CHECK("T2 timer-fail setup", setup_service(&ctx, queue, 1u, 10u));
    s_stop_tx_count = 0u;
    s_fill_queue_on_stop = false;
    CHECK("T2 timer-fail request",
          mos_rs485_service_template_request(&ctx, frame, sizeof(frame)));
    test_drain();
    CHECK("T2 TX timer armed", ctx.rsp_timer != 0u);
    tx_timer = ctx.rsp_timer;
    CHECK("T2 release TX timer", mos_time_cancel(tx_timer));
    for(i = 0u; i < MOS_MAX_TIMERS; ++i)
    {
        timers[i] = mos_post_later(&ctx.ao, MOS_MAX_DELAY_MS,
                                   0x70u, i, NULL);
        CHECK("T2 timer-fail fill", timers[i] != 0u);
    }
    s_fill_queue_on_stop = true;
    hold = test_hold();
    mos_isr_enter();
    CHECK("T2 timer-fail TX_DONE",
          mos_rs485_service_template_tx_done_isr(&ctx));
    mos_isr_exit();
    test_flush(hold);
    CHECK("T2 timer-fail count", ctx.timer_fail_count == 1u);
    CHECK("T2 timer-fail idle",
          ctx.ao.hsm.current == RS485_TPL_S_IDLE && !ctx.dir_tx);
    CHECK("T2 timer-fail stopped", s_stop_tx_count == 1u);
    CHECK("T2 timer-fail released request", !ctx.req_pending);
    for(i = 0u; i < MOS_MAX_TIMERS; ++i)
    {
        (void)mos_time_cancel(timers[i]);
    }
    CHECK("T2 timer-fail accepts next request",
          mos_rs485_service_template_request(&ctx, next, sizeof(next)));
    return true;
}
#endif

int main(void)
{
    if(!test_request_pending_until_idle())
    {
        return 1;
    }
#if defined(MOS_RS485_TEMPLATE_HAS_TX_TIMEOUT)
    if(!test_zero_timeout_rejected() ||
       !test_tx_timeout_returns_idle() ||
       !test_stale_tx_done_does_not_complete_next_send() ||
       !test_request_post_failure_releases_pending() ||
       !test_tx_done_keeps_response_path() ||
       !test_tx_timeout_timer_exhaustion())
    {
        return 1;
    }
#endif
    puts("PASS mos_rs485_service_template_selftest");
    return 0;
}
