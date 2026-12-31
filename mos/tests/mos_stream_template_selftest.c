/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖流模板的环形接收、分帧及 AO 事件处理；COOP、PREEMPT 共用。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests -I mos_common -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT  *       内核四个 .c mos_common/mos_framer.c mos_common/mos_ring.c mos/tests/mos_stream_template_selftest.c
 */
#include "mos.h"
#include "mos_test_util.h"

#include <stdio.h>

#include "templates/mos_stream_service_template.h"
#include "templates/mos_stream_service_template.c"

static uint32_t s_frame_callback_count;
static void frame_callback(void *user, const uint8_t *data, uint16_t len)
{
    (void)user;
    (void)data;
    (void)len;
    s_frame_callback_count++;
}

/* 主测试：验证流服务模板按行分帧——逐字节 ISR 接收后环形缓冲被
 * 排空、两行各产生一次帧处理事件。 */
int main(void)
{
    mos_stream_service_template_t service;
    mos_evt_t queue[4];
    static const uint8_t input[] = { 'a', '\n', 'b', '\n' };
    uint16_t i;
    bool ok = true;

    if(!mos_init() || !mos_stream_service_template_init(&service, queue, 4u,
                                                         5u, frame_callback,
                                                         NULL) || !mos_start())
    {
        return 1;
    }
    for(i = 0u; i < sizeof(input); i++)
    {
        mos_isr_enter();
        ok = mos_stream_service_template_rx_isr(&service, input[i]) && ok;
        mos_isr_exit();
    }
    test_drain();
    if(!ok || service.handled_frame_count != 2u ||
       s_frame_callback_count != 2u ||
       mos_ring_count(&service.rx_ring) != 0u)
    {
        return 1;
    }
    puts("mos stream template selftest ok");
    return 0;
}
