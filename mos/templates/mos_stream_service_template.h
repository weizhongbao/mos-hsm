/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_STREAM_SERVICE_TEMPLATE_H
#define MOS_STREAM_SERVICE_TEMPLATE_H

#include "mos.h"
#include "../../mos_common/mos_framer.h"
#include "../../mos_common/mos_ring.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef STREAM_TPL_RX_CAPACITY
#define STREAM_TPL_RX_CAPACITY 128u
#endif
#ifndef STREAM_TPL_FRAME_MAX
#define STREAM_TPL_FRAME_MAX 128u
#endif

typedef void (*mos_stream_tpl_frame_fn)(void *user, const uint8_t *data,
                                        uint16_t len);

typedef struct {
    mos_ao_t               ao;                      /* 内核 AO 控制块 */
    mos_ring_t             rx_ring;                 /* ISR 写入、AO 读取的字节环 */
    mos_framer_t           framer;                  /* AO 上下文中的帧边界解析器 */
    uint8_t                rx_storage[STREAM_TPL_RX_CAPACITY]; /* 环形缓冲底层存储 */
    uint8_t                frame_storage[STREAM_TPL_FRAME_MAX]; /* 当前保持帧存储 */
    uint32_t               handled_frame_count;     /* 已处理帧数；AO 饱和累计 */
    volatile uint32_t      rx_drop_count;           /* 溢出及残行丢弃字节数；饱和累计 */
    volatile bool          rx_overflow;             /* ISR 写满锁存标记；AO 消费并复位 */
    volatile bool          started;                 /* RUN 态运行标记，阻止启动前/停止后误投递 */
    bool                   discard_line;            /* 溢出后丢弃至下一个换行，防止拼帧 */
    mos_stream_tpl_frame_fn on_frame;                /* 应用帧回调；AO 调用 */
    void                  *user;                    /* 原样传给应用帧回调 */
} mos_stream_service_template_t;

bool mos_stream_service_template_init(mos_stream_service_template_t *ctx,
                                      mos_evt_t *queue_storage, uint8_t qsize,
                                      uint8_t prio,
                                      mos_stream_tpl_frame_fn on_frame,
                                      void *user);
bool mos_stream_service_template_rx_isr(mos_stream_service_template_t *ctx,
                                        uint8_t byte);

#ifdef __cplusplus
}
#endif

#endif
