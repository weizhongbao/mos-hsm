/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"
#include "mos_test_util.h"

#include <stdio.h>
#include <string.h>

#include "examples/mos_uart_fifo_demo.c"

static bool feed_block(mos_uart_fifo_demo_t *ctx, const uint8_t *data, uint16_t len)
{
    bool ok;

    mos_isr_enter();
    ok = mos_uart_fifo_demo_feed_block_isr(ctx, data, len);
    mos_isr_exit();
    return ok;
}

int main(void)
{
    mos_uart_fifo_demo_t fifo;
    mos_uart_fifo_demo_t small;
    mos_uart_fifo_demo_t invalid;
    mos_uart_fifo_line_t line;
    mos_evt_t fifo_queue[4];
    mos_evt_t small_queue[4];
    mos_evt_t invalid_queue[4];
    uint8_t fifo_storage[128];
    uint8_t small_storage[4];
    uint8_t invalid_storage[6];
    uint8_t long_line[72];
    static const uint8_t wrapped[] = { 'W', '\n' };
    static const uint8_t too_large[] = { 'A', 'B', 'C', 'D', 'E' };
    static const uint8_t discarded[] = { 'B', 'A', 'D', '\n' };
    static const uint8_t valid[] = { 'O', 'K', '\n' };
    uint16_t i;

    if(!mos_init() ||
       mos_uart_fifo_demo_init(&invalid, invalid_queue, 4u, invalid_storage, 6u) ||
       !mos_uart_fifo_demo_init(&fifo, fifo_queue, 4u, fifo_storage, sizeof(fifo_storage)) ||
       !mos_start())
    {
        return 1;
    }

    fifo.fifo_head = UINT16_MAX - 1u;
    fifo.fifo_tail = UINT16_MAX - 1u;
    if(!feed_block(&fifo, wrapped, sizeof(wrapped)))
    {
        return 1;
    }
    test_drain();
    if(!mos_uart_fifo_demo_take_line(&fifo, &line) ||
       line.len != 1u || line.data[0] != 'W')
    {
        return 1;
    }

    for(i = 0u; i < 65u; i++)
    {
        long_line[i] = 'A';
    }
    memcpy(&long_line[65], "BAD\nOK\n", 7u);
    if(!feed_block(&fifo, long_line, sizeof(long_line)))
    {
        return 1;
    }
    test_drain();
    if(fifo.overflow_count != 1u ||
       !mos_uart_fifo_demo_take_line(&fifo, &line) ||
       line.len != 2u || memcmp(line.data, "OK", 2u) != 0)
    {
        return 1;
    }

    if(!mos_init() ||
       !mos_uart_fifo_demo_init(&small, small_queue, 4u, small_storage, sizeof(small_storage)) ||
       !mos_start())
    {
        return 1;
    }

    if(!feed_block(&small, too_large, sizeof(too_large)) ||
       small.fifo_head != 0u || small.isr_dropped_bytes != sizeof(too_large))
    {
        return 1;
    }
    test_drain();
    if(small.overflow_count != 1u ||
       !feed_block(&small, discarded, sizeof(discarded)))
    {
        return 1;
    }
    test_drain();
    if(!feed_block(&small, valid, sizeof(valid)))
    {
        return 1;
    }
    test_drain();
    if(!mos_uart_fifo_demo_take_line(&small, &line) ||
       line.len != 2u || memcmp(line.data, "OK", 2u) != 0)
    {
        return 1;
    }

    puts("mos example uart fifo selftest ok");
    return 0;
}
