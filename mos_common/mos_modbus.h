/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_MODBUS_H
#define MOS_MODBUS_H

/*
 * ============================================================
 * MOS Common — Modbus RTU PDU/ADU 纯编解码（无 UART）
 * ============================================================
 *
 * 主站组请求/拆响应 + 从站 handle_request + CRC-16/Modbus。
 * 收发、t3.5、重试由 AO/模板负责。依赖 MOS_COMMON_ENABLE_CRC。
 *
 * 功能码：01/02/03/04/05/06/0F/10（无 FC08/FC23）。
 * 位数据：Modbus LSB-first 打包；寄存器：主机序 uint16_t。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_MODBUS_ADU_MAX 256u /* RTU ADU 上界（含 CRC） */

#define MOS_MODBUS_FC_READ_COILS     0x01u /* 读线圈 */
#define MOS_MODBUS_FC_READ_DISCRETE  0x02u /* 读离散输入 */
#define MOS_MODBUS_FC_READ_HOLDING   0x03u /* 读保持寄存器 */
#define MOS_MODBUS_FC_READ_INPUT     0x04u /* 读输入寄存器 */
#define MOS_MODBUS_FC_WRITE_COIL     0x05u /* 写单线圈 */
#define MOS_MODBUS_FC_WRITE_REG      0x06u /* 写单寄存器 */
#define MOS_MODBUS_FC_WRITE_COILS    0x0Fu /* 写多线圈 */
#define MOS_MODBUS_FC_WRITE_REGS     0x10u /* 写多寄存器 */

enum
{
    MOS_MODBUS_OK = 0,
    MOS_MODBUS_ERR_ARG = -1,       /* 空指针等 */
    MOS_MODBUS_ERR_SPACE = -2,     /* 输出缓冲不够 */
    MOS_MODBUS_ERR_CRC = -3,       /* CRC 失败 */
    MOS_MODBUS_ERR_FORMAT = -4,    /* 帧长/FC/字段非法 */
    MOS_MODBUS_ERR_EXCEPTION = -5  /* 合法从站异常（码≠0） */
};

#if MOS_COMMON_ENABLE_MODBUS

/* 对 adu[0..len) 追加 CRC，返回新长度；len 为 unit+PDU。 */
uint16_t mos_modbus_adu_append_crc(uint8_t *adu, uint16_t len, uint16_t cap);

/* 校验整帧 ADU（含 CRC）；成功返回 true。 */
bool mos_modbus_adu_check_crc(const uint8_t *adu, uint16_t len);

/* ---- 主站：组请求 ---- */

/* 组读线圈/离散请求；fc=01/02，qty=1..2000。 */
uint16_t mos_modbus_build_read_bits(uint8_t *adu, uint16_t cap, uint8_t unit,
                                    uint8_t fc, uint16_t addr, uint16_t qty);

/* 组读保持/输入寄存器请求；fc=03/04，qty=1..125。 */
uint16_t mos_modbus_build_read_regs(uint8_t *adu, uint16_t cap, uint8_t unit,
                                    uint8_t fc, uint16_t addr, uint16_t qty);

/* 组写单线圈；on!=0 → 0xFF00，否则 0x0000。 */
uint16_t mos_modbus_build_write_coil(uint8_t *adu, uint16_t cap, uint8_t unit,
                                     uint16_t addr, bool on);

/* 组写单寄存器。 */
uint16_t mos_modbus_build_write_reg(uint8_t *adu, uint16_t cap, uint8_t unit,
                                    uint16_t addr, uint16_t value);

/* 组写多线圈；bits 为 LSB-first 打包，qty=1..1968。 */
uint16_t mos_modbus_build_write_coils(uint8_t *adu, uint16_t cap, uint8_t unit,
                                      uint16_t addr, const uint8_t *bits,
                                      uint16_t qty);

/* 组写多寄存器；values 主机序，qty=1..123。 */
uint16_t mos_modbus_build_write_regs(uint8_t *adu, uint16_t cap, uint8_t unit,
                                     uint16_t addr, const uint16_t *values,
                                     uint16_t qty);

/* ---- 主站：拆响应 ---- */

/*
 * 合法异常：恰 5 字节、FC=请求|0x80、异常码非 0 → ERR_EXCEPTION。
 * 超长/FC 不匹配/异常码 0 → ERR_FORMAT。
 */
int mos_modbus_parse_read_bits(const uint8_t *adu, uint16_t len, uint8_t unit,
                               uint8_t fc, uint8_t *bits, uint16_t max_bytes,
                               uint16_t expect_qty, uint8_t *exc_out);

/* expect_qty 是本次请求的寄存器数（1..125），max_qty 是输出容量。 */
int mos_modbus_parse_read_regs(const uint8_t *adu, uint16_t len, uint8_t unit,
                               uint8_t fc, uint16_t *values, uint16_t max_qty,
                               uint16_t expect_qty, uint8_t *exc_out);

/* 写单线圈响应：回显 addr + 0xFF00/0x0000。 */
int mos_modbus_parse_write_coil(const uint8_t *adu, uint16_t len, uint8_t unit,
                                uint16_t expect_addr, bool expect_on,
                                uint8_t *exc_out);

int mos_modbus_parse_write_reg(const uint8_t *adu, uint16_t len, uint8_t unit,
                               uint16_t expect_addr, uint16_t expect_value,
                               uint8_t *exc_out);

/* 写多线圈/寄存器响应：回显 addr/qty。 */
int mos_modbus_parse_write_coils(const uint8_t *adu, uint16_t len, uint8_t unit,
                                uint16_t expect_addr, uint16_t expect_qty,
                                uint8_t *exc_out);

int mos_modbus_parse_write_regs(const uint8_t *adu, uint16_t len, uint8_t unit,
                                uint16_t expect_addr, uint16_t expect_qty,
                                uint8_t *exc_out);

/* ---- 从站：纯 handle（无 I/O） ---- */

/* 回调返回 0 成功；非零为异常码，仅 02/03/04 透传，其余归一 04。 */
typedef uint8_t (*mos_modbus_slave_read_bits_fn)(uint16_t start, uint16_t count,
                                                 uint8_t *bits, void *ctx);
typedef uint8_t (*mos_modbus_slave_write_bits_fn)(uint16_t start, uint16_t count,
                                                  const uint8_t *bits,
                                                  void *ctx);
typedef uint8_t (*mos_modbus_slave_read_regs_fn)(uint16_t start, uint16_t count,
                                                 uint16_t *values, void *ctx);
typedef uint8_t (*mos_modbus_slave_write_regs_fn)(uint16_t start, uint16_t count,
                                                  const uint16_t *values,
                                                  void *ctx);

typedef struct
{
    mos_modbus_slave_read_bits_fn  read_coils;      /* FC01；NULL→01 */
    mos_modbus_slave_read_bits_fn  read_discrete;   /* FC02 */
    mos_modbus_slave_write_bits_fn write_coils;     /* FC05/0F */
    mos_modbus_slave_read_regs_fn  read_holding;    /* FC03 */
    mos_modbus_slave_read_regs_fn  read_input;      /* FC04 */
    mos_modbus_slave_write_regs_fn write_holding;   /* FC06/10 */
} mos_modbus_slave_handlers_t;

typedef struct
{
    uint32_t rx_frames;
    uint32_t crc_errors;
    uint32_t address_mismatch;
    uint32_t exceptions_sent;
    uint32_t broadcasts;
} mos_modbus_slave_stats_t;

typedef struct
{
    mos_modbus_slave_handlers_t handlers;
    void                      *context;
    uint8_t                    unit; /* 1..247 */
    union
    {
        uint8_t  bits[250];
        uint16_t regs[125];
    } workspace;
    mos_modbus_slave_stats_t   stats;
} mos_modbus_slave_t;

/* unit 须 1..247；handlers 可为全 NULL（全回 01）。 */
bool mos_modbus_slave_init(mos_modbus_slave_t *slave, uint8_t unit,
                           const mos_modbus_slave_handlers_t *handlers,
                           void *context);

/*
 * 处理一帧含 CRC 的请求 ADU，写出响应（含 CRC）。
 * 坏 CRC / 站号不符 / 广播写后：返回 OK 且 *rsp_len=0（不应答）。
 * 非法参数：ERR_ARG。rsp_cap 须 >= MOS_MODBUS_ADU_MAX 或足够本帧。
 */
int mos_modbus_slave_handle(mos_modbus_slave_t *slave, const uint8_t *req,
                            uint16_t req_len, uint8_t *rsp, uint16_t rsp_cap,
                            uint16_t *rsp_len);

#endif /* MOS_COMMON_ENABLE_MODBUS */

#ifdef __cplusplus
}
#endif

#endif /* MOS_MODBUS_H */
