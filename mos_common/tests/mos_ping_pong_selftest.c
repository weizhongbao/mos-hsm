/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_ping_pong.h"

#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do                                                                         \
    {                                                                          \
        if(!(cond))                                                            \
        {                                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            return 1;                                                          \
        }                                                                      \
    } while(0)

int main(void)
{
    uint8_t mem[64];
    mos_ping_pong_t pp;
    void *data = NULL;
    void *next = NULL;

    memset(mem, 0, sizeof(mem));
    CHECK(mos_ping_pong_init(&pp, mem, 32u));
    CHECK(mos_ping_pong_half_size_bytes(&pp) == 32u);
    CHECK(mos_ping_pong_dma_area(&pp) == mem);
    CHECK(mos_ping_pong_current_dma_target(&pp) == mem);
    CHECK(mos_ping_pong_overrun_count(&pp) == 0u);

    /* 标记两半区就绪，按发布顺序 acquire。 */
    mem[0] = 0xA1u;
    mem[32] = 0xB2u;
    mos_ping_pong_mark_ready(&pp, 0u);
    mos_ping_pong_mark_ready(&pp, 1u);

    CHECK(mos_ping_pong_acquire_ready(&pp, &data));
    CHECK(data == mem);
    CHECK(((uint8_t *)data)[0] == 0xA1u);
    mos_ping_pong_release(&pp);

    CHECK(mos_ping_pong_acquire_ready(&pp, &data));
    CHECK(data == (mem + 32));
    CHECK(((uint8_t *)data)[0] == 0xB2u);
    mos_ping_pong_release(&pp);

    CHECK(!mos_ping_pong_acquire_ready(&pp, &data));
    CHECK(mos_ping_pong_overrun_count(&pp) == 0u);

    /* overrun：对 HELD 半区再次 mark_ready。 */
    mos_ping_pong_mark_ready(&pp, 0u);
    CHECK(mos_ping_pong_acquire_ready(&pp, &data));
    CHECK(data == mem);
    mos_ping_pong_mark_ready(&pp, 0u);
    CHECK(mos_ping_pong_overrun_count(&pp) == 1u);
    /* ISR 已重发 READY：release 的 HELD→FREE CAS 失败，半区保持 READY。 */
    mos_ping_pong_release(&pp);
    CHECK(mos_ping_pong_acquire_ready(&pp, &data));
    CHECK(data == mem);
    mos_ping_pong_release(&pp);

    /* swap_from_isr：完成当前半区并返回下一 DMA 目标。 */
    mos_ping_pong_reset(&pp);
    next = mos_ping_pong_swap_from_isr(&pp);
    CHECK(next == (mem + 32));
    CHECK(mos_ping_pong_acquire_ready(&pp, &data));
    CHECK(data == mem);
    mos_ping_pong_release(&pp);

    printf("PASS mos_ping_pong_selftest\n");
    return 0;
}
