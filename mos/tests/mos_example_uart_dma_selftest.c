/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"
#include "mos_test_util.h"

#include <stdio.h>
#include <string.h>

#include "examples/mos_uart_dma_demo.c"

static bool feed(mos_uart_dma_demo_t *ctx, const uint8_t *data, uint16_t len)
{
    bool ok;

    mos_isr_enter();
    ok = mos_uart_dma_demo_feed_isr(ctx, data, len);
    mos_isr_exit();
    return ok;
}

int main(void)
{
    mos_uart_dma_demo_t dma;
    mos_uart_dma_demo_t small;
    mos_uart_dma_demo_t invalid;
    mos_uart_frame_t frame;
    mos_evt_t dma_queue[4];
    mos_evt_t small_queue[4];
    mos_evt_t invalid_queue[4];
    uint8_t dma_storage[128];
    uint8_t small_storage[4];
    uint8_t invalid_storage[6];
    uint8_t long_frame[72];
    static const uint8_t wrapped[] = { 'W', '\n' };
    static const uint8_t too_large[] = { 'A', 'B', 'C', 'D', 'E' };
    static const uint8_t discarded[] = { 'B', 'A', 'D', '\n' };
    static const uint8_t valid[] = { 'O', 'K', '\n' };
    uint16_t i;

    if(!mos_init() ||
       mos_uart_dma_demo_init(&invalid, invalid_queue, 4u, invalid_storage, 6u) ||
       !mos_uart_dma_demo_init(&dma, dma_queue, 4u, dma_storage, sizeof(dma_storage)) ||
       !mos_start())
    {
        return 1;
    }

    dma.rx_head = UINT16_MAX - 1u;
    dma.rx_tail = UINT16_MAX - 1u;
    if(!feed(&dma, wrapped, sizeof(wrapped)))
    {
        return 1;
    }
    test_drain();
    if(!mos_uart_dma_demo_take_frame(&dma, &frame) ||
       frame.len != 1u || frame.data[0] != 'W')
    {
        return 1;
    }

    for(i = 0u; i < 65u; i++)
    {
        long_frame[i] = 'A';
    }
    memcpy(&long_frame[65], "BAD\nOK\n", 7u);
    if(!feed(&dma, long_frame, sizeof(long_frame)))
    {
        return 1;
    }
    test_drain();
    if(dma.overflow_count != 1u ||
       !mos_uart_dma_demo_take_frame(&dma, &frame) ||
       frame.len != 2u || memcmp(frame.data, "OK", 2u) != 0)
    {
        return 1;
    }

    if(!mos_init() ||
       !mos_uart_dma_demo_init(&small, small_queue, 4u, small_storage, sizeof(small_storage)) ||
       !mos_start())
    {
        return 1;
    }

    if(!feed(&small, too_large, sizeof(too_large)) ||
       small.rx_head != 0u || small.isr_dropped_bytes != sizeof(too_large))
    {
        return 1;
    }
    test_drain();
    if(small.overflow_count != 1u ||
       !feed(&small, discarded, sizeof(discarded)))
    {
        return 1;
    }
    test_drain();
    if(!feed(&small, valid, sizeof(valid)))
    {
        return 1;
    }
    test_drain();
    if(!mos_uart_dma_demo_take_frame(&small, &frame) ||
       frame.len != 2u || memcmp(frame.data, "OK", 2u) != 0)
    {
        return 1;
    }

    puts("mos example uart dma selftest ok");
    return 0;
}
