/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_UART_TX_SERVICE_TEMPLATE_H
#define MOS_UART_TX_SERVICE_TEMPLATE_H

#include "mos.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef UART_TX_TPL_DEPTH
#define UART_TX_TPL_DEPTH 4u
#endif
#ifndef UART_TX_TPL_COPY_MAX
#define UART_TX_TPL_COPY_MAX 64u
#endif

typedef struct {
    uint8_t        used;     /* 非零表示槽已排队 */
    uint16_t       len;      /* 待发送字节数 */
    const uint8_t *ptr;      /* 借用源；释放槽前调用方必须保持有效 */
    uint8_t        copy_buf[UART_TX_TPL_COPY_MAX]; /* owned-copy 模式的数据 */
} mos_uart_tx_tpl_slot_t;

typedef struct {
    mos_ao_t                ao;          /* 内核 AO 控制块 */
    mos_timer_id_t          tx_timer;    /* 当前发送超时句柄 */
    uint32_t                tx_generation; /* 区分取消前已入队的发送超时事件 */
    uint32_t                tx_timeout_ms; /* 避免发送完成中断丢失后 BUSY 永久占用 UART */
    mos_uart_tx_tpl_slot_t  slots[UART_TX_TPL_DEPTH]; /* AO 管理的待发槽 */
    uint8_t                 head;        /* 下一个消费槽；AO 写入 */
    uint8_t                 tail;        /* 下一个生产槽；任务写入 */
    uint8_t                 count;       /* 当前排队槽数；AO 写入 */
    bool                    kick_pending;/* 已请求发送 kick，尚未入队 */
    bool                    tx_busy;     /* UART DMA/发送硬件忙标记 */
    const uint8_t          *active_ptr;  /* 当前 DMA 源，直到完成回调有效 */
    uint16_t                active_len;  /* 当前发送长度，单位字节 */
    volatile uint32_t       tx_seq;      /* 区分当前发送与已入队的旧完成事件 */
    uint32_t                sent_frames; /* 成功发送帧数；AO 累计 */
    uint32_t                sent_bytes;  /* 成功发送字节数；AO 累计 */
    uint32_t                error_count; /* 发送错误数；AO 累计 */
    uint32_t                tx_timeout_count; /* 发送超时数；AO 累计 */
    uint32_t                drop_count;  /* 队列满或 kick 失败丢弃数；AO 饱和累计 */
} mos_uart_tx_service_template_t;

/* 在 AO 任务中启动非阻塞发送，避免 ISR 执行驱动工作。 */
void mos_uart_tx_service_template_port_start(mos_uart_tx_service_template_t *ctx,
                                             const uint8_t *data, uint16_t len);
/* 在 AO 任务中非阻塞停止发送；返回后不得再报告该 TX DONE/ERROR，因为序号只过滤已入队事件。 */
void mos_uart_tx_service_template_port_stop(mos_uart_tx_service_template_t *ctx);

bool mos_uart_tx_service_template_init(mos_uart_tx_service_template_t *ctx,
                                       mos_evt_t *queue_storage, uint8_t qsize,
                                       uint8_t prio, uint32_t tx_timeout_ms);
bool mos_uart_tx_service_template_send_copy(mos_uart_tx_service_template_t *ctx,
                                            const void *data, uint16_t len);
bool mos_uart_tx_service_template_tx_done_isr(mos_uart_tx_service_template_t *ctx);
bool mos_uart_tx_service_template_tx_error_isr(mos_uart_tx_service_template_t *ctx);

#ifdef __cplusplus
}
#endif

#endif
