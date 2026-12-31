/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"
#include "mos_test_util.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t s_start_count;
static uint32_t s_abort_count;

#include "../templates/mos_adc_service_template.h"
void mos_adc_service_template_port_start(mos_adc_service_template_t *ctx)
{
    (void)ctx;
    s_start_count++;
}

void mos_adc_service_template_port_abort(mos_adc_service_template_t *ctx)
{
    (void)ctx;
    s_abort_count++;
}

#include "../templates/mos_adc_service_template.c"

static void setup(mos_adc_service_template_t *ctx, mos_evt_t *queue)
{
    assert(mos_init());
    memset(ctx, 0, sizeof(*ctx));
    s_abort_count = 0u;
    s_start_count = 0u;
    assert(mos_adc_service_template_init(ctx, queue, 8u, 5u, 5u, 10u));
    assert(mos_start());
    mos_tick_advance(5u);
    test_drain();
    assert(mos_ao_state(&ctx->ao) == ADC_TPL_S_BUSY);
}

static void test_error_aborts(void)
{
    mos_adc_service_template_t ctx;
    mos_evt_t queue[8];

    setup(&ctx, queue);
    mos_isr_enter();
    assert(mos_adc_service_template_complete_isr(&ctx, false, 0u));
    mos_isr_exit();
    test_drain();
    assert(mos_ao_state(&ctx.ao) == ADC_TPL_S_IDLE);
    assert(s_abort_count == 1u);
}

static void test_timeout_aborts(void)
{
    mos_adc_service_template_t ctx;
    mos_evt_t queue[8];

    setup(&ctx, queue);
    mos_tick_advance(10u);
    test_drain();
    assert(mos_ao_state(&ctx.ao) == ADC_TPL_S_IDLE);
    assert(ctx.err_count == 1u);
    assert(s_abort_count == 1u);
}

static void test_done_does_not_abort(void)
{
    mos_adc_service_template_t ctx;
    mos_evt_t queue[8];

    setup(&ctx, queue);
    mos_isr_enter();
    assert(mos_adc_service_template_complete_isr(&ctx, true, 0x1234u));
    mos_isr_exit();
    test_drain();
    assert(mos_ao_state(&ctx.ao) == ADC_TPL_S_IDLE);
    assert(mos_adc_service_template_last_sample(&ctx) == 0x1234u);
    assert(s_abort_count == 0u);
}

static void test_stale_done_after_timeout_is_ignored(void)
{
    mos_adc_service_template_t ctx;
    mos_evt_t queue[8];
    mos_sched_status_t hold;

    setup(&ctx, queue);
    hold = test_hold();
    mos_tick_advance(ctx.timeout_ms);
    assert(mos_post(&ctx.ao, ADC_TPL_EVT_SAMPLE,
                    ctx.poll_generation + 1u, NULL));
    mos_isr_enter();
    assert(mos_adc_service_template_complete_isr(&ctx, true, 0x111u));
    mos_isr_exit();
    test_flush(hold);
    assert(mos_ao_state(&ctx.ao) == ADC_TPL_S_BUSY);
    assert(ctx.conv_seq == 2u);
    mos_isr_enter();
    assert(mos_adc_service_template_complete_isr(&ctx, true, 0x222u));
    mos_isr_exit();
    test_drain();
    assert(mos_adc_service_template_last_sample(&ctx) == 0x222u);
}

static void test_sample_timer_pool_exhaustion_does_not_start(void)
{
    mos_adc_service_template_t ctx;
    mos_evt_t queue[8];
    uint16_t i;

    assert(mos_init());
    assert(mos_adc_service_template_init(&ctx, queue, 8u, 5u, 5u, 10u));
    assert(mos_start());
    s_start_count = 0u;
    if(ctx.poll_timer != 0u)
    {
        (void)mos_time_cancel(ctx.poll_timer);
        ctx.poll_timer = 0u;
    }
    for(i = 0u; i < MOS_MAX_TIMERS; i++)
    {
        assert(mos_post_later(&ctx.ao, MOS_MAX_DELAY_MS, 0x70u, i, NULL) != 0u);
    }
    assert(mos_post(&ctx.ao, ADC_TPL_EVT_SAMPLE, ctx.poll_generation, NULL));
    test_drain();
    assert(mos_ao_state(&ctx.ao) == ADC_TPL_S_IDLE);
    assert(s_start_count == 0u);
    assert(ctx.err_count == 1u);
}

int main(int argc, char **argv)
{
    if(argc == 1 || strcmp(argv[1], "AD1_ERROR") == 0)
    {
        test_error_aborts();
    }
    if(argc == 1 || strcmp(argv[1], "AD1_TIMEOUT") == 0)
    {
        test_timeout_aborts();
    }
    if(argc == 1 || strcmp(argv[1], "AD1_DONE") == 0)
    {
        test_done_does_not_abort();
    }
    if(argc == 1 || strcmp(argv[1], "AD2_STALE") == 0)
    {
        test_stale_done_after_timeout_is_ignored();
    }
    if(argc == 1 || strcmp(argv[1], "AD2_TIMER") == 0)
    {
        test_sample_timer_pool_exhaustion_does_not_start();
    }
    assert(argc == 1 || strcmp(argv[1], "AD1_ERROR") == 0 ||
           strcmp(argv[1], "AD1_TIMEOUT") == 0 ||
           strcmp(argv[1], "AD1_DONE") == 0 ||
           strcmp(argv[1], "AD2_STALE") == 0 ||
           strcmp(argv[1], "AD2_TIMER") == 0);
    puts("PASS mos_adc_service_template_selftest");
    return 0;
}
