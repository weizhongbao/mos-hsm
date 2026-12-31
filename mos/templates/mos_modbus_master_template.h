/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_MODBUS_MASTER_TEMPLATE_H
#define MOS_MODBUS_MASTER_TEMPLATE_H

#include "mos.h"
#include "../../mos_common/mos_modbus.h"
#if !MOS_COMMON_ENABLE_MODBUS
#error "mos_modbus_master_template requires MOS_COMMON_ENABLE_MODBUS"
#endif

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MBM_REG_MAX
#define MBM_REG_MAX 64u
#endif
#ifndef MBM_BIT_MAX
#define MBM_BIT_MAX 64u
#endif
#ifndef MBM_BIT_BYTES
#define MBM_BIT_BYTES ((MBM_BIT_MAX + 7u) / 8u)
#endif
#if MBM_BIT_BYTES < ((MBM_BIT_MAX + 7u) / 8u)
#error "MBM_BIT_BYTES is too small for MBM_BIT_MAX"
#endif

enum {
    MBM_ERR_NONE = 0u,
    MBM_ERR_TIMEOUT,
    MBM_ERR_CRC,
    MBM_ERR_FORMAT,
    MBM_ERR_EXCEPTION,
    MBM_ERR_OVERFLOW,
    MBM_ERR_BUSY
};

typedef struct
{
    mos_ao_t       ao;
    mos_timer_id_t rsp_timer;
    uint32_t       rsp_generation;
    volatile uint32_t tx_seq;        /* 区分当前发送与已入队的旧完成事件 */
    volatile uint32_t rx_generation; /* 区分切回接收前已入队的迟到帧事件 */
    uint32_t       rsp_timeout_ms;
    uint32_t       tx_timeout_ms; /* 独立限制发送阶段，避免长响应期限延长 TX_BUSY */
    uint8_t        slave_addr;
    uint8_t        max_retry;
    uint8_t        retry_left;
    uint8_t        last_error;
    uint8_t        last_exception;
    uint8_t        op;
    uint16_t       req_addr;
    uint16_t       req_qty; /* 读数量；写单寄存器=值；写单线圈=0/1；写多=数量 */
    bool           req_coil_on;
    uint8_t        tx_buf[MOS_MODBUS_ADU_MAX];
    uint16_t       tx_len;
    uint8_t        rx_buf[MOS_MODBUS_ADU_MAX];
    volatile uint16_t rx_len;
    uint16_t       values[MBM_REG_MAX]; /* 读寄存器 / 写多寄存器源 */
    uint8_t        bits[MBM_BIT_BYTES]; /* 读线圈 / 写多线圈源（LSB-first） */
    uint16_t       value_count;         /* 寄存器个数或线圈个数 */
    volatile bool  dir_tx;
    volatile bool  req_busy; /* 已接受请求、尚未回到 IDLE（含队列中未分发） */
    bool           timer_handoff; /* 内部标记：状态切换前已为目标态装载新超时 */
    volatile bool  rx_frame_pending;
    volatile bool  response_ready;
    volatile bool  rx_overflow_latched; /* 本轮接收已报过溢出，抑制重复投递 */
    uint32_t       ok_count;
    uint32_t       timeout_count;
    uint32_t       crc_error_count;
    uint32_t       format_error_count;
    uint32_t       exception_count;
    uint32_t       overflow_count;
    uint32_t       timer_fail_count;
} mos_modbus_master_template_t;

/* 在 AO 任务中切到发送方向且不阻塞状态机调度。 */
void mos_modbus_master_template_port_dir_tx(mos_modbus_master_template_t *ctx);
/* 在 AO 任务中切到接收方向；必须先完成 port_stop_tx，避免 TX/RX 外设状态交叠。 */
void mos_modbus_master_template_port_dir_rx(mos_modbus_master_template_t *ctx);
/* 在 AO 任务中启动非阻塞发送，避免 ISR 执行驱动工作。 */
void mos_modbus_master_template_port_send(mos_modbus_master_template_t *ctx,
                                          const uint8_t *data, uint16_t len);
/* TX_DONE 正常路径也会调用；硬件空闲时须幂等返回。返回后不得再报告该 TX DONE，因为序号只过滤已入队事件。 */
void mos_modbus_master_template_port_stop_tx(mos_modbus_master_template_t *ctx);

bool mos_modbus_master_template_init(mos_modbus_master_template_t *ctx,
                                     mos_evt_t *queue, uint8_t qsize, uint8_t prio,
                                     uint8_t slave_addr, uint8_t max_retry,
                                     uint32_t rsp_timeout_ms, uint32_t tx_timeout_ms);
bool mos_modbus_master_template_read_coils(mos_modbus_master_template_t *ctx,
                                           uint16_t addr, uint16_t qty);
bool mos_modbus_master_template_read_discrete(mos_modbus_master_template_t *ctx,
                                              uint16_t addr, uint16_t qty);
bool mos_modbus_master_template_read_holding(mos_modbus_master_template_t *ctx,
                                             uint16_t addr, uint16_t qty);
bool mos_modbus_master_template_read_input(mos_modbus_master_template_t *ctx,
                                           uint16_t addr, uint16_t qty);
bool mos_modbus_master_template_write_coil(mos_modbus_master_template_t *ctx,
                                           uint16_t addr, bool on);
bool mos_modbus_master_template_write_reg(mos_modbus_master_template_t *ctx,
                                          uint16_t addr, uint16_t value);
bool mos_modbus_master_template_write_coils(mos_modbus_master_template_t *ctx,
                                            uint16_t addr, const uint8_t *bits,
                                            uint16_t qty);
bool mos_modbus_master_template_write_regs(mos_modbus_master_template_t *ctx,
                                           uint16_t addr, const uint16_t *values,
                                           uint16_t qty);
bool mos_modbus_master_template_tx_done_isr(mos_modbus_master_template_t *ctx);
bool mos_modbus_master_template_rx_byte_isr(mos_modbus_master_template_t *ctx,
                                            uint8_t ch);
bool mos_modbus_master_template_gap_timeout_isr(mos_modbus_master_template_t *ctx);
bool mos_modbus_master_template_take_regs(mos_modbus_master_template_t *ctx,
                                          uint16_t *out, uint16_t max_qty,
                                          uint16_t *out_qty);
bool mos_modbus_master_template_take_bits(mos_modbus_master_template_t *ctx,
                                          uint8_t *out, uint16_t max_bytes,
                                          uint16_t *out_qty);
bool mos_modbus_master_template_take_adu(mos_modbus_master_template_t *ctx,
                                         uint8_t *buf, uint16_t buf_size,
                                         uint16_t *out_len);
uint8_t mos_modbus_master_template_last_error(
    const mos_modbus_master_template_t *ctx);
uint8_t mos_modbus_master_template_last_exception(
    const mos_modbus_master_template_t *ctx);

#ifdef __cplusplus
}
#endif

#endif
