/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖 UART DMA 示例的 ISR 单生产者环、行切分与取帧所有权；COOP、PREEMPT 共用。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT 内核四个 .c  *       mos/tests/mos_uart_spsc_selftest.c
 */
#include "mos.h"
#include "mos_test_util.h"

#include <stdio.h>
#include <string.h>

/* 示例类型刻意留在 .c 中；在同一翻译单元包含它以回归其 SPSC 行为。 */
#include "examples/mos_uart_dma_demo.c"

/* 在 ISR 外层包装里喂数据。 */
static bool feed(mos_uart_dma_demo_t *demo, const uint8_t *data, uint16_t len)
{
    bool ok;

    mos_isr_enter();
    ok = mos_uart_dma_demo_feed_isr(demo, data, len);
    mos_isr_exit();
    return ok;
}

/* 主测试：验证 UART DMA 示例的 SPSC 接收环——ISR 喂入的数据按换行
 * 切分成帧、取帧内容正确，以及索引接近 UINT16_MAX 回绕时仍正常分帧。 */
int main(void)
{
    mos_uart_dma_demo_t demo;
    mos_uart_frame_t frame;
    mos_evt_t queue[4];
    uint8_t rx[4];
    static const uint8_t first[] = { 'a', 'b' };
    static const uint8_t second[] = { 'c', '\n' };
    static const uint8_t wrapped[] = { 'd', '\n' };

    if(!mos_init() ||
       !mos_uart_dma_demo_init(&demo, queue, 4u, rx, 4u) ||
       !mos_start() ||
       !feed(&demo, first, sizeof(first)) ||
       !feed(&demo, second, sizeof(second)))
    {
        return 1;
    }
    test_drain();
    if(!mos_uart_dma_demo_take_frame(&demo, &frame) ||
       frame.len != 3u || memcmp(frame.data, "abc", 3u) != 0)
    {
        return 1;
    }

    demo.rx_head = UINT16_MAX - 1u;
    demo.rx_tail = UINT16_MAX - 1u;
    if(!feed(&demo, wrapped, sizeof(wrapped)))
    {
        return 1;
    }
    test_drain();
    if(!mos_uart_dma_demo_take_frame(&demo, &frame) ||
       frame.len != 1u || frame.data[0] != 'd')
    {
        return 1;
    }

    puts("mos uart spsc selftest ok");
    return 0;
}
