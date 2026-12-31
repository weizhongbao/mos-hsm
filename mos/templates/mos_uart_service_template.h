/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_UART_SERVICE_TEMPLATE_H
#define MOS_UART_SERVICE_TEMPLATE_H

#include "mos.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef UART_TPL_FRAME_MAX
#define UART_TPL_FRAME_MAX 128u
#endif

typedef struct {
    uint8_t  data[UART_TPL_FRAME_MAX]; /* 完整帧字节 */
    uint16_t len;                      /* 帧长度，单位字节 */
    uint32_t seq;                      /* 接收序号，回绕计数 */
} mos_uart_tpl_frame_t;

typedef struct {
    mos_ao_t  ao;                      /* 内核 AO 控制块 */
    uint8_t  *rx_buf;                  /* 外设/调用方提供的 RX 环存储 */
    uint16_t  rx_size;                 /* 环容量，单位字节 */
    volatile uint16_t rx_head; /* ISR 独占写入的单调生产序号。 */
    volatile uint16_t rx_tail; /* AO 独占写入的单调消费序号。 */
    volatile bool rx_overflow_latched; /* 溢出时阻止 ISR 继续发布不完整数据 */
    uint8_t   frame_buf[UART_TPL_FRAME_MAX]; /* AO 组帧暂存区 */
    uint16_t  frame_len;                /* 当前暂存长度，单位字节 */
    bool      discard_line;             /* 溢出后丢弃到换行，避免交付残缺帧 */
    mos_uart_tpl_frame_t last_frame;    /* 最近完成帧副本 */
    bool      frame_ready;              /* 最近帧待应用层消费；AO 写入 */
    uint32_t  dropped_bytes;            /* AO 解析丢弃字节数 */
    uint32_t  overflow_count;           /* 接收环溢出次数 */
} mos_uart_service_template_t;

bool mos_uart_service_template_init(mos_uart_service_template_t *ctx,
                                    mos_evt_t *queue_storage, uint8_t qsize,
                                    uint8_t prio, uint8_t *rx_storage,
                                    uint16_t rx_size);
bool mos_uart_service_template_feed_isr(mos_uart_service_template_t *ctx,
                                        const uint8_t *data, uint16_t len);
bool mos_uart_service_template_timeout_isr(mos_uart_service_template_t *ctx);
bool mos_uart_service_template_take_frame(mos_uart_service_template_t *ctx,
                                          mos_uart_tpl_frame_t *out);

#ifdef __cplusplus
}
#endif

#endif
