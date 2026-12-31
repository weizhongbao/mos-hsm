/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_CAN_SERVICE_TEMPLATE_H
#define MOS_CAN_SERVICE_TEMPLATE_H

#include "mos.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef CAN_TPL_TX_DEPTH
#define CAN_TPL_TX_DEPTH 8u
#endif
#ifndef CAN_TPL_RX_DEPTH
#define CAN_TPL_RX_DEPTH 8u
#endif
#if (CAN_TPL_RX_DEPTH == 0u) || ((CAN_TPL_RX_DEPTH & (CAN_TPL_RX_DEPTH - 1u)) != 0u)
#error "CAN_TPL_RX_DEPTH must be a non-zero power of two"
#endif

typedef struct {
    uint32_t id;      /* CAN 标识符 */
    uint8_t  dlc;     /* 有效载荷长度，单位字节，范围 0..8 */
    uint8_t  data[8]; /* 帧载荷；dlc 个有效字节 */
} mos_can_tpl_frame_t;

typedef struct {
    mos_ao_t            ao;              /* 内核 AO 控制块 */
    mos_timer_id_t      heartbeat_timer; /* 心跳定时器句柄 */
    mos_timer_id_t      recover_timer;   /* bus-off 恢复定时器句柄 */
    mos_timer_id_t      tx_timer;        /* 当前发送超时句柄 */
    uint32_t            heartbeat_generation; /* 区分重启前已入队的心跳事件 */
    uint32_t            recover_generation;   /* 区分重启前已入队的恢复事件 */
    uint32_t            tx_generation;   /* 区分取消前已入队的发送超时事件 */
    volatile uint32_t   tx_seq;          /* 区分当前发送与已入队的旧完成事件 */
    uint32_t            heartbeat_ms;    /* 心跳周期，单位毫秒 */
    uint32_t            recover_ms;      /* 恢复等待时间，单位毫秒 */
    uint32_t            tx_timeout_ms;   /* 发送超时时限，单位毫秒 */
    mos_can_tpl_frame_t tx_fifo[CAN_TPL_TX_DEPTH]; /* AO 写入的发送队列 */
    uint8_t             tx_head;         /* 发送队列消费槽位；AO 写入 */
    uint8_t             tx_tail;         /* 发送队列生产槽位；AO 写入 */
    uint8_t             tx_count;        /* 发送队列元素数；AO 写入 */
    mos_can_tpl_frame_t rx_fifo[CAN_TPL_RX_DEPTH]; /* ISR 生产、AO 消费的接收队列 */
    volatile uint16_t   rx_head; /* AO 独占写入的消费序号。 */
    volatile uint16_t   rx_tail; /* ISR 独占写入的生产序号。 */
    bool                tx_busy;         /* 硬件发送进行中；AO 写入 */
    bool                tx_kick_pending; /* 已请求发送但尚未排入事件；AO 写入 */
    mos_can_tpl_frame_t last_rx;         /* 最近接收帧副本；AO 写入 */
    uint32_t            sent_count;      /* 成功发送帧数；AO 累计 */
    uint32_t            recv_count;      /* 接收帧数；AO 累计 */
    uint32_t            tx_error_count;  /* 发送失败数；AO 累计 */
    uint32_t            tx_timeout_count;/* 发送超时数；AO 累计 */
    uint32_t            rx_drop_count;   /* 接收队列满丢帧数；ISR 累计 */
    uint32_t            bus_off_count;   /* bus-off 次数；AO 累计 */
    uint32_t            timer_fail_count;/* 定时器装载失败数；AO 饱和累计 */
    uint32_t            drop_count;      /* kick 投递失败撤回的发送帧数；AO 饱和累计 */
} mos_can_service_template_t;

/* 在 AO 任务中非阻塞发送一帧，避免在 ISR 路径执行驱动工作。 */
void mos_can_service_template_port_send(mos_can_service_template_t *ctx,
                                        const mos_can_tpl_frame_t *frame);
/* 在 AO 任务中非阻塞中止发送；返回后不得再报告该发送完成/错误，因为序号只过滤已入队事件。 */
void mos_can_service_template_port_abort(mos_can_service_template_t *ctx);
/* 在 AO 任务中非阻塞恢复 CAN 控制器，避免阻塞状态机调度。 */
void mos_can_service_template_port_recover(mos_can_service_template_t *ctx);

bool mos_can_service_template_init(mos_can_service_template_t *ctx,
                                   mos_evt_t *queue_storage, uint8_t qsize,
                                   uint8_t prio, uint32_t heartbeat_ms,
                                   uint32_t recover_ms, uint32_t tx_timeout_ms);
bool mos_can_service_template_send(mos_can_service_template_t *ctx,
                                   const mos_can_tpl_frame_t *frame);
bool mos_can_service_template_rx_isr(mos_can_service_template_t *ctx,
                                     const mos_can_tpl_frame_t *frame);
bool mos_can_service_template_tx_done_isr(mos_can_service_template_t *ctx);
bool mos_can_service_template_tx_error_isr(mos_can_service_template_t *ctx);
/* ISR 外层须使用 mos_isr_enter/exit，bus-off 状态才能安全进入 AO 队列。 */
bool mos_can_service_template_bus_off_isr(mos_can_service_template_t *ctx);

#ifdef __cplusplus
}
#endif

#endif
