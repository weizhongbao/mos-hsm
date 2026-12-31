/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖 TRY_SLEEP 排队后同步 hold 的竞态；COOP、PREEMPT 共用。 */
#include "mos.h"
#include "mos_test_util.h"

#include <assert.h>
#include <stdio.h>

#include "../templates/mos_power_service_template.h"
void mos_power_service_template_port_enter_sleep(mos_power_service_template_t *ctx)
{
    (void)ctx;
}
void mos_power_service_template_port_leave_sleep(mos_power_service_template_t *ctx)
{
    (void)ctx;
}
#include "../templates/mos_power_service_template.c"

static void setup(mos_power_service_template_t *ctx, mos_evt_t *queue,
                  uint8_t qsize)
{
    assert(mos_init());
    assert(mos_power_service_template_init(ctx, queue, qsize, 4u, 0u, 4u));
    assert(mos_start());
}

static bool test_queued_sleep_then_hold(void)
{
    mos_power_service_template_t ctx;
    mos_evt_t queue[8];
    mos_sched_status_t hold;

    setup(&ctx, queue, 8u);
    hold = test_hold();
    assert(mos_post(&ctx.ao, PWR_TPL_EVT_TRY_SLEEP, 0u, NULL));
    assert(mos_power_service_template_hold(&ctx, 1u));
    test_flush(hold);
    if(ctx.sleep_enter_count != 0u)
    {
        puts("FAIL PW1 queued hold entered sleep");
        return false;
    }
    assert(ctx.ao.hsm.current == PWR_TPL_S_AWAKE);

    assert(mos_power_service_template_release(&ctx, 1u));
    test_drain();
    assert(ctx.sleep_enter_count == 1u);
    assert(ctx.ao.hsm.current == PWR_TPL_S_AWAKE);
    return true;
}

static void test_release_while_sleeping(void)
{
    mos_power_service_template_t ctx;
    mos_evt_t queue[8];
    mos_sched_status_t hold;

    setup(&ctx, queue, 8u);
    hold = test_hold();
    assert(mos_post(&ctx.ao, PWR_TPL_EVT_TRY_SLEEP, 0u, NULL));
    assert(mos_power_service_template_release(&ctx, 1u));
    test_flush(hold);
    assert(ctx.sleep_enter_count == 1u);
    assert(ctx.ao.hsm.current == PWR_TPL_S_AWAKE);
}

int main(void)
{
    if(!test_queued_sleep_then_hold())
    {
        return 1;
    }
    test_release_while_sleeping();
    puts("PASS mos_power_service_template_selftest");
    return 0;
}
