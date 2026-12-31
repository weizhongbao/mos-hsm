/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_test_util.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "../examples/mos_uart_tx_demo.c"
#include "../examples/mos_can_driver_demo.c"
#include "../examples/mos_nv_param_demo.c"
#include "../examples/mos_adc_sample_demo.c"
#include "../examples/mos_i2c_async_demo.c"
#include "../examples/mos_spi_sensor_demo.c"
#include "../examples/mos_network_node_demo.c"
#include "../examples/mos_sensor_hub_demo.c"
#include "../examples/mos_button_demo.c"
#include "../examples/mos_keypad_encoder_demo.c"
#include "../examples/mos_at_demo.c"
#include "../examples/mos_watchdog_demo.c"

static void fill_timer_pool(mos_ao_t *ao, mos_timer_id_t timers[MOS_MAX_TIMERS])
{
    uint16_t i;

    for(i = 0u; i < MOS_MAX_TIMERS; i++)
    {
        timers[i] = mos_post_later(ao, MOS_MAX_DELAY_MS, 0x70u, i, NULL);
        assert(timers[i] != 0u);
    }
}

static void clear_timer_pool(mos_timer_id_t timers[MOS_MAX_TIMERS])
{
    uint16_t i;

    for(i = 0u; i < MOS_MAX_TIMERS; i++)
    {
        (void)mos_time_cancel(timers[i]);
    }
}

static void test_uart_tx(void)
{
    mos_uart_tx_demo_t ctx;
    mos_evt_t queue[4];
    mos_evt_t full_queue[1];
    mos_sched_status_t hold;
    static const uint8_t byte = 'X';
    static char long_line[65537];
    uint32_t seq;

    assert(mos_init());
    assert(mos_uart_tx_demo_init(&ctx, queue, 4u, 10u));
    assert(mos_start());
    test_drain();
    assert(mos_uart_tx_demo_send_copy(&ctx, &byte, 1u));
    test_drain();
    assert(ctx.tx_busy && ctx.count == 1u);
    seq = ctx.tx_seq;

    hold = test_hold();
    assert(mos_post(&ctx.ao, UART_TX_EVT_DONE, seq - 1u, NULL));
    test_flush(hold);
    assert(ctx.tx_busy && ctx.sent_frames == 0u);

    hold = test_hold();
    assert(mos_post(&ctx.ao, UART_TX_EVT_TIMEOUT, ctx.tx_generation, NULL));
    assert(mos_post(&ctx.ao, UART_TX_EVT_DONE, seq, NULL));
    test_flush(hold);
    assert(!ctx.tx_busy && ctx.count == 0u && ctx.timeout_count == 1u);

    ctx.error_count = UINT32_MAX;
    assert(mos_uart_tx_demo_send_copy(&ctx, &byte, 1u));
    test_drain();
    mos_isr_enter();
    assert(mos_uart_tx_demo_error_isr(&ctx));
    mos_isr_exit();
    test_drain();
    assert(ctx.error_count == UINT32_MAX);

    memset(long_line, 'x', sizeof(long_line) - 1u);
    long_line[sizeof(long_line) - 1u] = '\0';
    assert(!mos_uart_tx_demo_send_line(&ctx, long_line));

    assert(mos_init());
    assert(mos_uart_tx_demo_init(&ctx, full_queue, 1u, 10u));
    assert(mos_start());
    test_drain();
    hold = test_hold();
    assert(mos_post(&ctx.ao, 0x70u, 0u, NULL));
    assert(!mos_uart_tx_demo_send_copy(&ctx, &byte, 1u));
    assert(ctx.count == 0u && ctx.drop_count == 1u);
    test_flush(hold);
}

static void test_can_tx(void)
{
    mos_can_driver_demo_t ctx;
    mos_evt_t queue[8];
    mos_evt_t full_queue[1];
    mos_sched_status_t hold;
    mos_can_frame_t a = { 0x123u, 1u, { 0x11u } };
    mos_can_frame_t b = { 0x124u, 1u, { 0x22u } };
    uint32_t first_seq;

    assert(mos_init());
    assert(mos_can_driver_demo_init(&ctx, queue, 8u, 1u, 0u, 0u, 10u));
    assert(mos_start());
    test_drain();
    assert(mos_can_driver_demo_send(&ctx, &a));
    test_drain();
    assert(ctx.tx_busy && ctx.tx_count == 1u);
    first_seq = ctx.tx_seq;
    assert(mos_can_driver_demo_send(&ctx, &b));
    test_drain();

    hold = test_hold();
    assert(mos_post(&ctx.ao, CAN_EVT_TX_ERROR, first_seq, NULL));
    assert(mos_post(&ctx.ao, CAN_EVT_TX_DONE, first_seq, NULL));
    test_flush(hold);
    assert(ctx.tx_busy && ctx.tx_count == 1u && ctx.sent_count == 0u);
    assert(ctx.tx_seq != first_seq);

    hold = test_hold();
    assert(mos_post(&ctx.ao, CAN_EVT_TX_DONE, ctx.tx_seq, NULL));
    test_flush(hold);
    assert(!ctx.tx_busy && ctx.tx_count == 0u && ctx.sent_count == 1u);

    assert(mos_can_driver_demo_send(&ctx, &a));
    test_drain();
    assert(ctx.tx_busy);
    assert(mos_post(&ctx.ao, CAN_EVT_TX_TIMEOUT, ctx.tx_generation, NULL));
    test_drain();
    assert(!ctx.tx_busy && ctx.tx_count == 0u && ctx.tx_timeout_count == 1u);

    assert(mos_init());
    assert(mos_can_driver_demo_init(&ctx, full_queue, 1u, 1u, 0u, 0u, 10u));
    assert(mos_start());
    test_drain();
    hold = test_hold();
    assert(mos_post(&ctx.ao, 0x70u, 0u, NULL));
    assert(!mos_can_driver_demo_send(&ctx, &a));
    assert(ctx.tx_count == 0u && ctx.drop_count == 1u);
    test_flush(hold);
}

static void test_nv_rollback_and_sequence(void)
{
    mos_nv_param_demo_t ctx;
    mos_evt_t queue[8];
    mos_evt_t full_queue[1];
    mos_sched_status_t hold;
    uint8_t value = 0x5Au;

    assert(mos_init());
    assert(mos_nv_param_demo_init(&ctx, full_queue, 1u, 4u, 10u, 1u));
    assert(mos_start());
    test_drain();
    hold = test_hold();
    assert(mos_post(&ctx.ao, 0x70u, 0u, NULL));
    assert(!mos_nv_param_demo_update(&ctx, 0u, &value, 1u));
    assert(ctx.shadow[0] == 0u && !ctx.dirty_valid);
    test_flush(hold);

    assert(mos_init());
    assert(mos_nv_param_demo_init(&ctx, queue, 8u, 4u, 1u, 1u));
    assert(mos_start());
    assert(mos_nv_param_demo_update(&ctx, 0u, &value, 1u));
    test_drain();
    mos_tick_advance(1u);
    test_drain();
    assert(ctx.ao.hsm.current == NV_S_COMMIT);
    mos_isr_enter();
    assert(mos_nv_param_demo_complete_isr(&ctx, false));
    mos_isr_exit();
    test_drain();
    assert(ctx.ao.hsm.current == NV_S_COMMIT && ctx.write_seq == 2u);
    assert(mos_post(&ctx.ao, NV_EVT_HW_DONE, 0u, NULL));
    test_drain();
    assert(ctx.commit_count == 0u && ctx.ao.hsm.current == NV_S_COMMIT);
    mos_isr_enter();
    assert(mos_nv_param_demo_complete_isr(&ctx, true));
    mos_isr_exit();
    test_drain();
    assert(ctx.commit_count == 1u && ctx.ao.hsm.current == NV_S_CLEAN);
}

static void test_adc_sequence_and_timer_failure(void)
{
    mos_adc_sample_demo_t ctx;
    mos_evt_t queue[8];
    mos_timer_id_t timers[MOS_MAX_TIMERS];
    uint32_t old_seq;

    assert(mos_init());
    assert(mos_adc_sample_demo_init(&ctx, queue, 8u, 100u, 10u));
    assert(mos_start());
    test_drain();
    adc_cancel_poll(&ctx);
    assert(mos_post(&ctx.ao, ADC_EVT_SAMPLE, ctx.poll_generation, NULL));
    test_drain();
    assert(ctx.ao.hsm.current == ADC_S_BUSY);
    old_seq = ctx.conv_seq;
    assert(mos_post(&ctx.ao, ADC_EVT_TIMEOUT, ctx.timeout_generation, NULL));
    test_drain();
    assert(ctx.ao.hsm.current == ADC_S_IDLE);
    adc_cancel_poll(&ctx);
    assert(mos_post(&ctx.ao, ADC_EVT_SAMPLE, ctx.poll_generation, NULL));
    test_drain();
    assert(ctx.conv_seq != old_seq && ctx.ao.hsm.current == ADC_S_BUSY);
    assert(mos_post(&ctx.ao, ADC_EVT_DONE, old_seq, NULL));
    test_drain();
    assert(ctx.ao.hsm.current == ADC_S_BUSY && ctx.sample_count == 0u);
    mos_isr_enter();
    assert(mos_adc_sample_demo_complete_isr(&ctx, 0x1234u));
    mos_isr_exit();
    test_drain();
    assert(ctx.sample_count == 1u && ctx.last_value == 0x1234u);

    assert(mos_init());
    assert(mos_adc_sample_demo_init(&ctx, queue, 8u, 100u, 10u));
    assert(mos_start());
    test_drain();
    adc_cancel_poll(&ctx);
    fill_timer_pool(&ctx.ao, timers);
    assert(mos_post(&ctx.ao, ADC_EVT_SAMPLE, ctx.poll_generation, NULL));
    test_drain();
    assert(ctx.ao.hsm.current == ADC_S_IDLE && !ctx.bus_busy &&
           ctx.error_count == 1u && ctx.timeout_timer == 0u);
    clear_timer_pool(timers);
}

static void test_bus_sequences(void)
{
    mos_i2c_async_demo_t i2c;
    mos_spi_sensor_demo_t spi;
    mos_evt_t queue[8];

    assert(mos_init());
    assert(mos_i2c_async_demo_init(&i2c, queue, 8u, 100u, 10u));
    assert(mos_start());
    test_drain();
    i2c_cancel_poll(&i2c);
    assert(mos_post(&i2c.ao, I2C_EVT_POLL, i2c.poll_generation, NULL));
    test_drain();
    assert(i2c.ao.hsm.current == I2C_S_BUSY);
    assert(mos_post(&i2c.ao, I2C_EVT_DONE, 0u, NULL));
    test_drain();
    assert(i2c.ao.hsm.current == I2C_S_BUSY && i2c.sample_count == 0u);
    mos_isr_enter();
    assert(mos_i2c_async_demo_complete_isr(&i2c, true, 0xBEEFu));
    mos_isr_exit();
    test_drain();
    assert(i2c.sample_count == 1u && i2c.last_value == 0xBEEFu);

    assert(mos_init());
    assert(mos_spi_sensor_demo_init(&spi, queue, 8u, 100u, 10u));
    assert(mos_start());
    test_drain();
    spi_cancel_poll(&spi);
    assert(mos_post(&spi.ao, SPI_EVT_POLL, spi.poll_generation, NULL));
    test_drain();
    assert(spi.ao.hsm.current == SPI_S_BUSY);
    assert(mos_post(&spi.ao, SPI_EVT_DONE, 0u, NULL));
    test_drain();
    assert(spi.ao.hsm.current == SPI_S_BUSY && spi.sample_count == 0u);
    mos_isr_enter();
    assert(mos_spi_sensor_demo_complete_isr(&spi, 0x12u, 0xBEEFu));
    mos_isr_exit();
    test_drain();
    assert(spi.sample_count == 1u && spi.last_value == 0xBEEFu);
}

static void test_network_sensor_and_input(void)
{
    mos_network_node_t net;
    mos_sensor_hub_t hub;
    mos_button_service_t button;
    mos_keypad_encoder_demo_t panel;
    mos_evt_t queue[8];
    mos_evt_t deferred[1];
    mos_timer_id_t timers[MOS_MAX_TIMERS];
    static const uint8_t first[] = { 1u };
    static const uint8_t second[] = { 2u };

    assert(mos_init());
    assert(mos_network_node_init(&net, queue, 8u, deferred, 1u));
    assert(mos_start());
    test_drain();
    assert(mos_network_send(&net, (void *)first, sizeof(first)));
    assert(mos_network_send(&net, (void *)second, sizeof(second)));
    test_drain();
    assert(net.backlog_drop_count == 1u &&
           mos_network_backlog_count(&net) == 1u);

    assert(mos_init());
    assert(mos_network_node_init(&net, queue, 8u, deferred, 1u));
    assert(mos_start());
    test_drain();
    fill_timer_pool(&net.ao, timers);
    assert(mos_network_post_link(&net, true));
    test_drain();
    assert(net.ao.hsm.current == NET_S_OFFLINE && net.join_timer == 0u &&
           net.timer_fail_count == 1u);
    clear_timer_pool(timers);

    assert(mos_init());
    memset(&hub, 0xA5, sizeof(hub));
    assert(mos_sensor_hub_init(&hub, queue, 8u, 100u, 200u));
    assert(hub.sample_generation == 0u && hub.timer_fail_count == 0u);
    assert(mos_start());
    test_drain();
    hub_cancel_sample(&hub);
    fill_timer_pool(&hub.ao, timers);
    assert(mos_sensor_hub_post_power(&hub, true));
    test_drain();
    assert(hub.ao.hsm.current == HUB_S_SLEEP && hub.sample_timer == 0u &&
           hub.timer_fail_count == 1u);
    clear_timer_pool(timers);

    assert(mos_init());
    assert(mos_button_service_init(&button, queue, 8u, 10u, 20u, 10u));
    assert(mos_start());
    test_drain();
    fill_timer_pool(&button.ao, timers);
    assert(mos_post(&button.ao, BTN_EVT_RAW_DOWN, 0u, NULL));
    test_drain();
    assert(button.ao.hsm.current == BTN_S_IDLE && !button.raw_down &&
           button.timer_fail_count == 1u);
    clear_timer_pool(timers);

    assert(mos_init());
    assert(mos_keypad_encoder_demo_init(&panel, queue, 8u, 10u));
    assert(mos_start());
    test_drain();
    assert(mos_keypad_encoder_demo_suspend(&panel));
    test_drain();
    assert(panel.ao.hsm.current == PANEL_S_SUSPENDED);
    fill_timer_pool(&panel.ao, timers);
    assert(mos_keypad_encoder_demo_resume(&panel));
    test_drain();
    assert(panel.ao.hsm.current == PANEL_S_SUSPENDED &&
           panel.scan_timer == 0u && panel.timer_fail_count == 1u);
    clear_timer_pool(timers);

    memset(&panel, 0, sizeof(panel));
    panel.enc_position = INT32_MAX;
    panel.enc_accum = 3;
    panel.prev_enc_ab = 0u;
    panel_process_encoder(&panel, 2u);
    assert(panel.enc_position == INT32_MAX && panel.enc_saturate_count == 1u);
}

static void test_at_and_watchdog(void)
{
    at_ctx_t at;
    mos_watchdog_demo_t wdt;
    mos_evt_t queue[8];

    assert(mos_init());
    assert(at_demo_init(&at, queue, 8u, 10u));
    assert(mos_start());
    test_drain();
    assert(at.ao.hsm.current == AT_S_WAIT_SIM && at.step_timer != 0u);
    mos_tick_advance(10u);
    test_drain();
    assert(at.ao.hsm.current == AT_S_ERROR && at.step_timer == 0u);

    assert(mos_init());
    assert(mos_watchdog_demo_init(&wdt, queue, 8u, 1u, 10u, 2u));
    assert(mos_start());
    test_drain();
    wdt.feed_count = UINT32_MAX;
    assert(mos_watchdog_demo_mark_alive(&wdt, 1u));
    test_drain();
    mos_tick_advance(10u);
    test_drain();
    assert(wdt.feed_count == UINT32_MAX && wdt.ao.hsm.current == WDT_S_ACTIVE);
}

int main(void)
{
    test_uart_tx();
    test_can_tx();
    test_nv_rollback_and_sequence();
    test_adc_sequence_and_timer_failure();
    test_bus_sequences();
    test_network_sensor_and_input();
    test_at_and_watchdog();
    return 0;
}
