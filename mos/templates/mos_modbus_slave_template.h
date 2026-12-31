/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_MODBUS_SLAVE_TEMPLATE_H
#define MOS_MODBUS_SLAVE_TEMPLATE_H

#include "mos.h"
#include "../../mos_common/mos_modbus.h"
#if !MOS_COMMON_ENABLE_MODBUS
#error "mos_modbus_slave_template requires MOS_COMMON_ENABLE_MODBUS"
#endif

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    mos_ao_t              ao;
    mos_modbus_slave_t    slave;
    mos_timer_id_t        tx_timer;
    uint32_t              tx_generation;
    volatile uint32_t     tx_seq;        /* 区分当前发送与已入队的旧完成事件 */
    uint32_t              tx_timeout_ms; /* 避免发送完成通知丢失后 TX_BUSY 永久占用总线 */
    uint8_t               rx_buf[MOS_MODBUS_ADU_MAX];
    volatile uint16_t     rx_len;
    uint8_t               tx_buf[MOS_MODBUS_ADU_MAX];
    uint16_t              tx_len;
    volatile bool         dir_tx;
    volatile bool         rx_frame_pending;
    volatile bool         rx_overflow_latched;
    uint32_t              ok_count;
    uint32_t              tx_timeout_count;
    uint32_t              overflow_count;
    uint32_t              timer_fail_count;
    uint32_t              handle_error_count;
} mos_modbus_slave_template_t;

/* 在 AO 任务中切到发送方向且不阻塞状态机调度。 */
void mos_modbus_slave_template_port_dir_tx(mos_modbus_slave_template_t *ctx);
/* 在 AO 任务中切到接收方向；必须先完成 port_stop_tx，避免 TX/RX 外设状态交叠。 */
void mos_modbus_slave_template_port_dir_rx(mos_modbus_slave_template_t *ctx);
/* 在 AO 任务中启动非阻塞发送，避免 ISR 执行驱动工作。 */
void mos_modbus_slave_template_port_send(mos_modbus_slave_template_t *ctx,
                                         const uint8_t *data, uint16_t len);
/* TX_DONE 正常路径也会调用；硬件空闲时须幂等返回。返回后不得再报告该 TX DONE，因为序号只过滤已入队事件。 */
void mos_modbus_slave_template_port_stop_tx(mos_modbus_slave_template_t *ctx);

bool mos_modbus_slave_template_init(mos_modbus_slave_template_t *ctx,
                                    mos_evt_t *queue, uint8_t qsize, uint8_t prio,
                                    uint8_t unit,
                                    const mos_modbus_slave_handlers_t *handlers,
                                    void *handler_ctx, uint32_t tx_timeout_ms);
bool mos_modbus_slave_template_rx_byte_isr(mos_modbus_slave_template_t *ctx,
                                           uint8_t ch);
bool mos_modbus_slave_template_gap_timeout_isr(mos_modbus_slave_template_t *ctx);
bool mos_modbus_slave_template_tx_done_isr(mos_modbus_slave_template_t *ctx);
const mos_modbus_slave_stats_t *
mos_modbus_slave_template_stats(const mos_modbus_slave_template_t *ctx);

#ifdef __cplusplus
}
#endif

#endif
