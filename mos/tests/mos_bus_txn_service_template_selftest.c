/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"
#include "mos_test_util.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t s_start_count;
static uint32_t s_abort_count;
static uint32_t s_abort_count_at_second_start;

#include "../templates/mos_bus_txn_service_template.h"
void mos_bus_txn_service_template_port_start(mos_bus_txn_service_template_t *ctx,
                                              const mos_bus_txn_tpl_req_t *req)
{
    (void)ctx;
    (void)req;
    s_start_count++;
    if(s_start_count == 2u)
    {
        s_abort_count_at_second_start = s_abort_count;
    }
}

void mos_bus_txn_service_template_port_abort(mos_bus_txn_service_template_t *ctx)
{
    (void)ctx;
    s_abort_count++;
}

#include "../templates/mos_bus_txn_service_template.c"

static void isr_done(mos_bus_txn_service_template_t *ctx)
{
    mos_isr_enter();
    assert(mos_bus_txn_service_template_done_isr(ctx));
    mos_isr_exit();
}

static void isr_error(mos_bus_txn_service_template_t *ctx)
{
    mos_isr_enter();
    assert(mos_bus_txn_service_template_error_isr(ctx));
    mos_isr_exit();
}

static void setup(mos_bus_txn_service_template_t *ctx, mos_evt_t *queue)
{
    assert(mos_init());
    assert(mos_bus_txn_service_template_init(ctx, queue, 8u, 5u, 5u));
    assert(mos_start());
}

static void test_queued_done_cannot_complete_next_transaction(void)
{
    mos_bus_txn_service_template_t ctx;
    mos_evt_t queue[8];
    static const uint8_t tx1[] = { 1u };
    static const uint8_t tx2[] = { 2u };
    mos_sched_status_t hold;
    uint8_t status;
    uint16_t len;
    uint32_t tag;

    setup(&ctx, queue);
    assert(mos_bus_txn_service_template_submit_write(&ctx, tx1, sizeof(tx1),
                                                      0x10u, 11u));
    assert(mos_bus_txn_service_template_submit_write(&ctx, tx2, sizeof(tx2),
                                                      0x20u, 22u));
    test_drain();
    assert(mos_ao_state(&ctx.ao) == BUS_TPL_S_BUSY);
    assert(ctx.slots[ctx.active].tag == 11u);

    hold = test_hold();
    mos_tick_advance(5u);
    isr_done(&ctx);
    test_flush(hold);

    assert(ctx.timeout_count == 1u);
    assert(ctx.ok_count == 0u);
    assert(mos_ao_state(&ctx.ao) == BUS_TPL_S_BUSY);
    assert(ctx.slots[ctx.active].tag == 22u);
    assert(mos_bus_txn_service_template_take_result(&ctx, &status, &len, &tag));
    assert(status == BUS_TPL_ST_TIMEOUT && tag == 11u);

    isr_done(&ctx);
    test_drain();
    assert(ctx.ok_count == 1u);
    assert(mos_ao_state(&ctx.ao) == BUS_TPL_S_IDLE);
    assert(mos_bus_txn_service_template_take_result(&ctx, &status, &len, &tag));
    assert(status == BUS_TPL_ST_OK && tag == 22u);
}

static void test_error_aborts_before_next_start(void)
{
    mos_bus_txn_service_template_t ctx;
    mos_evt_t queue[8];
    static const uint8_t tx1[] = { 1u };
    static const uint8_t tx2[] = { 2u };
    uint8_t status;
    uint16_t len;
    uint32_t tag;

    s_start_count = 0u;
    s_abort_count = 0u;
    s_abort_count_at_second_start = 0u;
    setup(&ctx, queue);
    assert(mos_bus_txn_service_template_submit_write(&ctx, tx1, sizeof(tx1),
                                                      0x10u, 31u));
    assert(mos_bus_txn_service_template_submit_write(&ctx, tx2, sizeof(tx2),
                                                      0x20u, 32u));
    test_drain();
    isr_error(&ctx);
    test_drain();
    assert(ctx.error_count == 1u);
    assert(s_start_count == 2u);
    assert(s_abort_count_at_second_start == 1u);
    assert(mos_ao_state(&ctx.ao) == BUS_TPL_S_BUSY);
    assert(ctx.slots[ctx.active].tag == 32u);
    assert(mos_bus_txn_service_template_take_result(&ctx, &status, &len, &tag));
    assert(status == BUS_TPL_ST_ERROR && tag == 31u);
    isr_done(&ctx);
    test_drain();
    assert(mos_bus_txn_service_template_take_result(&ctx, &status, &len, &tag));
    assert(status == BUS_TPL_ST_OK && tag == 32u);
}

static void test_untaken_result_is_overwritten_and_counted(void)
{
    mos_bus_txn_service_template_t ctx;
    mos_evt_t queue[8];
    uint8_t status;
    uint16_t len;
    uint32_t tag;

    setup(&ctx, queue);
    bus_tpl_publish_result(&ctx, BUS_TPL_ST_OK);
    bus_tpl_publish_result(&ctx, BUS_TPL_ST_ERROR);
    assert(ctx.result_overwrite_count == 1u);
    assert(mos_bus_txn_service_template_take_result(&ctx, &status, &len, &tag));
    assert(status == BUS_TPL_ST_ERROR);
    assert(ctx.result_overwrite_count == 1u);
    ctx.result_overwrite_count = UINT32_MAX;
    ctx.response_ready = true;
    bus_tpl_publish_result(&ctx, BUS_TPL_ST_OK);
    assert(ctx.result_overwrite_count == UINT32_MAX);
}

int main(int argc, char **argv)
{
    if(argc == 1 || strcmp(argv[1], "BX2") == 0)
    {
        test_queued_done_cannot_complete_next_transaction();
    }
    if(argc == 1 || strcmp(argv[1], "BX3") == 0)
    {
        test_error_aborts_before_next_start();
    }
    if(argc == 1 || strcmp(argv[1], "BX1") == 0)
    {
        test_untaken_result_is_overwritten_and_counted();
    }
    assert(argc == 1 || strcmp(argv[1], "BX2") == 0 ||
           strcmp(argv[1], "BX3") == 0 || strcmp(argv[1], "BX1") == 0);
    puts("PASS mos_bus_txn_service_template_selftest");
    return 0;
}
