/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"
#include "mos_test_util.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../templates/mos_uart_service_template.h"
#include "../templates/mos_uart_service_template.c"

static void feed(mos_uart_service_template_t *ctx, const uint8_t *data,
                 uint16_t len)
{
    mos_isr_enter();
    (void)mos_uart_service_template_feed_isr(ctx, data, len);
    mos_isr_exit();
}

static void test_reject_non_power_of_two_and_wrap(void)
{
    mos_uart_service_template_t ctx;
    mos_evt_t queue[8];
    uint8_t rx[128];
    uint8_t frame[100];
    mos_uart_tpl_frame_t out;
    uint32_t i;
    uint32_t total = 0u;

    assert(mos_init());
    assert(!mos_uart_service_template_init(&ctx, queue, 8u, 5u, rx, 100u));
    assert(mos_uart_service_template_init(&ctx, queue, 8u, 5u, rx, sizeof(rx)));
    assert(mos_start());

    for(i = 0u; i < 6554u; i++)
    {
        uint8_t expected[10];
        uint32_t j;

        for(j = 0u; j < 9u; j++)
        {
            expected[j] = (uint8_t)('A' + ((total + j) % 26u));
        }
        expected[9] = '\n';
        memcpy(frame, expected, sizeof(expected));
        feed(&ctx, frame, sizeof(expected));
        test_drain();
        assert(mos_uart_service_template_take_frame(&ctx, &out));
        assert(out.len == sizeof(expected) - 1u);
        assert(memcmp(out.data, expected, sizeof(expected) - 1u) == 0);
        total += sizeof(expected);
    }
    assert(total > 65536u);
}

static void test_discard_overlong_line(void)
{
    mos_uart_service_template_t ctx;
    mos_evt_t queue[8];
    uint8_t rx[256];
    uint8_t line[201];
    static const uint8_t next[] = { 'O', 'K', '\n' };
    mos_uart_tpl_frame_t out;

    assert(mos_init());
    assert(mos_uart_service_template_init(&ctx, queue, 8u, 5u, rx, sizeof(rx)));
    assert(mos_start());
    memset(line, 'x', 200u);
    line[200] = '\n';
    feed(&ctx, line, sizeof(line));
    test_drain();
    assert(ctx.dropped_bytes == 200u);
    assert(!mos_uart_service_template_take_frame(&ctx, &out));
    feed(&ctx, next, sizeof(next));
    test_drain();
    assert(mos_uart_service_template_take_frame(&ctx, &out));
    assert(out.len == sizeof(next) - 1u);
    assert(memcmp(out.data, next, sizeof(next) - 1u) == 0);
}

static void test_overflow_discards_until_newline(void)
{
    mos_uart_service_template_t ctx;
    mos_evt_t queue[8];
    uint8_t rx[8];
    static const uint8_t first[] = { 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H' };
    static const uint8_t failed[] = { 'W', 'X', 'Y', 'Z' };
    static const uint8_t before_dispatch[] = { '!', '\n' };
    static const uint8_t tail[] = { 'j', 'u', 'n', 'k', '\n' };
    static const uint8_t next[] = { 'O', 'K', '\n' };
    mos_uart_tpl_frame_t out;
    mos_sched_status_t hold;

    assert(mos_init());
    assert(mos_uart_service_template_init(&ctx, queue, 8u, 5u, rx, sizeof(rx)));
    assert(mos_start());

    hold = test_hold();
    feed(&ctx, first, sizeof(first));
    feed(&ctx, failed, sizeof(failed));
    feed(&ctx, before_dispatch, sizeof(before_dispatch));
    test_flush(hold);
    assert(ctx.overflow_count == 1u);
    assert(!mos_uart_service_template_take_frame(&ctx, &out));

    feed(&ctx, tail, sizeof(tail));
    test_drain();
    assert(!mos_uart_service_template_take_frame(&ctx, &out));
    feed(&ctx, next, sizeof(next));
    test_drain();
    assert(mos_uart_service_template_take_frame(&ctx, &out));
    assert(out.len == sizeof(next) - 1u);
    assert(memcmp(out.data, next, sizeof(next) - 1u) == 0);
}

int main(int argc, char **argv)
{
    if(argc == 1 || strcmp(argv[1], "UR1") == 0)
    {
        test_reject_non_power_of_two_and_wrap();
    }
    if(argc == 1 || strcmp(argv[1], "UR2") == 0)
    {
        test_discard_overlong_line();
    }
    if(argc == 1 || strcmp(argv[1], "UR3") == 0)
    {
        test_overflow_discards_until_newline();
    }
    assert(argc == 1 || strcmp(argv[1], "UR1") == 0 ||
           strcmp(argv[1], "UR2") == 0 || strcmp(argv[1], "UR3") == 0);
    puts("PASS mos_uart_service_template_selftest");
    return 0;
}
