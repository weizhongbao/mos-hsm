/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖 RS-485 模板的单槽邮箱、借用缓冲和收发完成路径；COOP、PREEMPT 共用。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT 内核四个 .c  *       mos/tests/mos_rs485_mailbox_selftest.c
 * ISR 接口按真实用法包在 mos_isr_enter/exit 里；排空用 test_drain()（PREEMPT 下 post 已同步运行）。
 */
#include "mos.h"
#include "mos_test_util.h"

#include <stdio.h>
#include <string.h>

#include "templates/mos_rs485_service_template.h"
void mos_rs485_service_template_port_dir_tx(mos_rs485_service_template_t *ctx)
{
    (void)ctx;
}
void mos_rs485_service_template_port_dir_rx(mos_rs485_service_template_t *ctx)
{
    (void)ctx;
}
void mos_rs485_service_template_port_send(mos_rs485_service_template_t *ctx,
                                          const uint8_t *data, uint16_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
}
void mos_rs485_service_template_port_stop_tx(mos_rs485_service_template_t *ctx)
{
    (void)ctx;
}
#include "templates/mos_rs485_service_template.c"

/* 主测试：验证 RS-485 服务模板的请求/响应流程——发送完成与接收帧
 * 经 ISR 上报、单槽邮箱只保留一帧（第二帧被拒）、响应可取回且内容一致。 */
int main(void)
{
    mos_rs485_service_template_t service;
    mos_evt_t queue[8];
    uint8_t out[4];
    uint16_t out_len;
    bool first_rx;
    bool second_rx;
    bool tx_done;
    static const uint8_t request[] = { 1u, 2u };
    static const uint8_t response[] = { 3u, 4u, 5u };

    if(!mos_init() ||
       !mos_rs485_service_template_init(&service, queue, 8u, 5u, 1u, 50u, 20u) ||
       !mos_start() ||
       !mos_rs485_service_template_request(&service, request, sizeof(request)))
    {
        return 1;
    }
    test_drain();
    mos_isr_enter();
    tx_done = mos_rs485_service_template_tx_done_isr(&service);
    mos_isr_exit();
    test_drain();
    mos_isr_enter();
    first_rx = mos_rs485_service_template_rx_frame_isr(&service, response, sizeof(response));
    second_rx = mos_rs485_service_template_rx_frame_isr(&service, request, sizeof(request));
    mos_isr_exit();
    test_drain();
    if(!tx_done || !first_rx || second_rx ||
       !mos_rs485_service_template_take_response(&service, out, sizeof(out), &out_len) ||
       out_len != sizeof(response) || memcmp(out, response, sizeof(response)) != 0)
    {
        return 1;
    }

    puts("mos rs485 mailbox selftest ok");
    return 0;
}
