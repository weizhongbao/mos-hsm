/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_CRC_H
#define MOS_CRC_H

/*
 * ============================================================
 * MOS Common — 校验和与 CRC
 * ============================================================
 *
 * 位循环实现，不查表，代码体积小、RAM 为零。适合协议帧、存储镜像
 * 和短报文；长流式数据可走 *_update() 分段累加。
 *
 * 算法约定（与常见在线计算器同名参数对齐）：
 *
 *   XOR / SUM8
 *     逐字节异或或按 8 位回绕累加；空指针返回 0。
 *
 *   CRC-16/Modbus
 *     poly=0x8005  reflected（实现里用 0xA001 右移），
 *     init=0xFFFF，refin/refout=true，xorout=0x0000。
 *     一次算完直接返回 crc 值，无需再取反。
 *
 *   CRC-16/CCITT-FALSE
 *     poly=0x1021 非反射左移，init=0xFFFF，
 *     refin/refout=false，xorout=0x0000。
 *
 *   CRC-16/XMODEM（YMODEM 数据块）
 *     poly=0x1021 非反射左移，init=0x0000，
 *     refin/refout=false，xorout=0x0000。
 *
 *   CRC-8/SMBus
 *     poly=0x07 非反射左移（MSB-first），init=0x00，xorout=0x00。
 *     ATE 等场景可用非零 seed 调用 mos_crc8_smbus_update()（如 0xFF）。
 *
 *   CRC-32/IEEE（以太网 / ZIP）
 *     poly=0x04C11DB7 reflected（实现里用 0xEDB88320 右移），
 *     init=0xFFFFFFFF，xorout=0xFFFFFFFF。
 *     分段用 mos_crc32_ieee_update()，最后必须
 *     MOS_CRC32_IEEE_FINAL(state) 才得到标准结果；
 *     mos_crc32_ieee() 已包含这次取反。
 *
 * data==NULL 时：XOR/SUM8/一次算完接口返回 0 或 init 对应结果；
 * *_update() 原样返回传入的 crc/state，便于调用方漏判指针。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if MOS_COMMON_ENABLE_CRC

#define MOS_CRC8_SMBUS_INIT        UINT8_C(0x00)     /* SMBus CRC-8 标准初值 */
#define MOS_CRC16_MODBUS_INIT      UINT16_C(0xFFFF)  /* Modbus / IBM 反射 CRC 初值 */
#define MOS_CRC16_CCITT_FALSE_INIT UINT16_C(0xFFFF)  /* CCITT-FALSE 非反射初值 */
#define MOS_CRC16_XMODEM_INIT      UINT16_C(0x0000)  /* XMODEM / YMODEM */
#define MOS_CRC32_IEEE_INIT        UINT32_C(0xFFFFFFFF)

/* 把 update() 的内部 state 变成对外 CRC-32 值（按位取反）。 */
#define MOS_CRC32_IEEE_FINAL(state_) ((uint32_t)(state_) ^ UINT32_C(0xFFFFFFFF))

/* 调用者：通信/存储校验代码；上下文：可在任务或 ISR 使用，不访问共享状态。
 * data 指向 len 字节输入；返回 XOR 或 8 位累加和，无错误码。
 */
uint8_t mos_checksum_xor(const void *data, size_t len);
/* 返回全部输入字节求和后截断为 8 位的校验值。 */
uint8_t mos_checksum_sum8(const void *data, size_t len);

/* 增量更新 CRC-8/SMBus；首段可传 INIT 或自定义 seed（如 NVS ATE 用 0xFF）。 */
uint8_t mos_crc8_smbus_update(uint8_t crc, const void *data, size_t len);
/* 一次计算完整缓冲区的 CRC-8/SMBus，内部使用 INIT。 */
uint8_t mos_crc8_smbus(const void *data, size_t len);

/* 增量更新 Modbus CRC-16；首段传入 INIT，返回新 state。 */
uint16_t mos_crc16_modbus_update(uint16_t crc, const void *data, size_t len);
/* 一次计算完整缓冲区的 Modbus CRC-16，内部使用 INIT。 */
uint16_t mos_crc16_modbus(const void *data, size_t len);

/* 增量更新 CCITT-FALSE CRC-16；首段传入 INIT，返回新 state。 */
uint16_t mos_crc16_ccitt_false_update(uint16_t crc, const void *data, size_t len);
/* 一次计算完整缓冲区的 CCITT-FALSE CRC-16，内部使用 INIT。 */
uint16_t mos_crc16_ccitt_false(const void *data, size_t len);

/* 增量更新 XMODEM CRC-16；首段传入 INIT。 */
uint16_t mos_crc16_xmodem_update(uint16_t crc, const void *data, size_t len);
/* 一次计算完整缓冲区的 XMODEM CRC-16。 */
uint16_t mos_crc16_xmodem(const void *data, size_t len);

/* 增量更新 IEEE CRC-32；首段传入 INIT，结果再经 FINAL 转成公开 CRC 值。 */
uint32_t mos_crc32_ieee_update(uint32_t state, const void *data, size_t len);
/* 一次计算完整缓冲区的 IEEE CRC-32，内部执行 INIT 和 FINAL。 */
uint32_t mos_crc32_ieee(const void *data, size_t len);

#endif /* MOS_COMMON_ENABLE_CRC */

#ifdef __cplusplus
}
#endif

#endif /* MOS_CRC_H */
