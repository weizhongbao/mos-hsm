/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_RS485_SERVICE_TEMPLATE_H
#define MOS_RS485_SERVICE_TEMPLATE_H

#include "mos.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef RS485_TPL_FRAME_MAX
#define RS485_TPL_FRAME_MAX 128u
#endif

typedef struct {
    mos_ao_t       ao;                   /* 内核 AO 控制块 */
    mos_timer_id_t rsp_timer;            /* 响应超时句柄 */
    uint32_t       rsp_generation;        /* 区分重试前已入队的响应超时 */
    uint32_t       tx_timeout_ms;         /* 避免发送完成中断丢失后 TX_BUSY 永久占用总线 */
    uint32_t       rsp_timeout_ms;        /* 响应等待期限，单位毫秒 */
    volatile uint32_t tx_seq;             /* 区分当前发送与已入队的旧完成事件 */
    volatile uint32_t rx_generation;      /* 区分切回接收前已入队的迟到帧事件 */
    uint8_t        tx_buf[RS485_TPL_FRAME_MAX]; /* 正在发送的帧；AO 写入 */
    uint16_t       tx_len;                /* 发送帧长度，单位字节 */
    uint8_t        rx_buf[RS485_TPL_FRAME_MAX]; /* 当前接收响应缓冲 */
    volatile uint16_t rx_len;             /* 已接收长度，单位字节 */
    uint8_t        max_retry;             /* 每个请求的最大重试次数 */
    uint8_t        retry_left;            /* 当前请求剩余次数；AO 写入 */
    uint32_t       ok_count;              /* 成功响应数；AO 累计 */
    uint32_t       timeout_count;         /* 响应超时数；AO 累计 */
    uint32_t       tx_timeout_count;      /* 区分发送阶段与响应阶段的超时 */
    uint32_t       overflow_count;        /* 接收溢出数；AO 累计 */
    uint32_t       timer_fail_count;      /* 定时器装载数；AO 饱和累计 */
    volatile bool  dir_tx;                /* true=发送驱动使能，false=接收 */
    volatile bool  req_pending;           /* 事务未回到 IDLE 时保护 tx_buf */
    bool           timer_handoff;         /* 内部标记：状态切换前已为目标态装载新超时 */
    volatile bool  rx_frame_pending; /* ISR 已发布完整帧，状态机尚未消费。 */
    volatile bool  rsp_ready;        /* rx_buf 由调用方持有，直到 take_response。 */
} mos_rs485_service_template_t;

/* 在 AO 任务中切到发送方向且不阻塞状态机调度。 */
void mos_rs485_service_template_port_dir_tx(mos_rs485_service_template_t *ctx);
/* 在 AO 任务中切到接收方向；必须先完成 port_stop_tx，避免 TX/RX 外设状态交叠。 */
void mos_rs485_service_template_port_dir_rx(mos_rs485_service_template_t *ctx);
/* 在 AO 任务中启动非阻塞发送，避免 ISR 执行驱动工作。 */
void mos_rs485_service_template_port_send(mos_rs485_service_template_t *ctx,
                                          const uint8_t *data, uint16_t len);
/* TX_BUSY 退出时即使已正常发送完成也会调用；硬件空闲时须幂等返回。返回后不得再报告该 TX_DONE，因为序号只过滤已入队事件。 */
void mos_rs485_service_template_port_stop_tx(mos_rs485_service_template_t *ctx);

bool mos_rs485_service_template_init(mos_rs485_service_template_t *ctx,
                                     mos_evt_t *queue_storage, uint8_t qsize,
                                     uint8_t prio, uint8_t max_retry,
                                     uint32_t rsp_timeout_ms,
                                     uint32_t tx_timeout_ms);
bool mos_rs485_service_template_request(mos_rs485_service_template_t *ctx,
                                        const uint8_t *frame, uint16_t len);
bool mos_rs485_service_template_tx_done_isr(mos_rs485_service_template_t *ctx);
bool mos_rs485_service_template_rx_frame_isr(mos_rs485_service_template_t *ctx,
                                             const uint8_t *data, uint16_t len);
bool mos_rs485_service_template_take_response(mos_rs485_service_template_t *ctx,
                                              uint8_t *data, uint16_t data_size,
                                              uint16_t *out_len);

#ifdef __cplusplus
}
#endif

#endif
