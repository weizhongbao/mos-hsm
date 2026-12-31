/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_FRAME_PARSER_H
#define MOS_FRAME_PARSER_H

/*
 * ============================================================
 * MOS Common — 带头+长度字段+校验的流式组帧
 * ============================================================
 *
 * 比 mos_framer 更强：可配多字节头、1/2 字节长度场、多种校验。
 * 无 RTOS 依赖，单喂入者调用；支持自定义帧头/长度场/多种校验。
 * 校验依赖 mos_crc（SUM8/XOR 自实现）。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    MOS_FRAME_CSUM_NONE = 0,
    MOS_FRAME_CSUM_SUM8,
    MOS_FRAME_CSUM_XOR8,
    MOS_FRAME_CSUM_CRC16_MODBUS,
    MOS_FRAME_CSUM_CRC16_CCITT,
    MOS_FRAME_CSUM_CRC32
} mos_frame_csum_t;

typedef enum
{
    MOS_FRAME_MORE = 0,
    MOS_FRAME_READY,
    MOS_FRAME_BAD,
    MOS_FRAME_OVERFLOW
} mos_frame_status_t;

typedef struct
{
    uint8_t        header[4];
    uint8_t        header_len; /* 1..4 */
    uint8_t        length_off; /* >= header_len */
    uint8_t        length_size; /* 1 or 2 */
    uint8_t        length_be;   /* 1=大端 */
    uint16_t       max_payload;
    mos_frame_csum_t csum;
    uint8_t        csum_be;
    uint8_t        csum_incl_header; /* 1=校验含头 */
} mos_frame_cfg_t;

typedef struct
{
    mos_frame_cfg_t cfg;
    uint8_t        *buf;
    uint16_t        capacity;
    uint16_t        length;
    uint16_t        expect; /* 完整帧期望长度，0=未知 */
    uint16_t        payload_len;
    uint8_t         synced;
    uint8_t         ready;
} mos_frame_parser_t;

#if MOS_COMMON_ENABLE_FRAME_PARSER

bool mos_frame_parser_init(mos_frame_parser_t *p, const mos_frame_cfg_t *cfg,
                           uint8_t *buf, uint16_t capacity);
void mos_frame_parser_reset(mos_frame_parser_t *p);

mos_frame_status_t mos_frame_parser_feed(mos_frame_parser_t *p, uint8_t byte);

bool mos_frame_parser_take(mos_frame_parser_t *p, const uint8_t **frame,
                           uint16_t *frame_len, const uint8_t **payload,
                           uint16_t *payload_len);

/* 组一帧：fields 为头后、长度场前的可选字段。返回帧长，失败 0。 */
uint16_t mos_frame_build(const mos_frame_cfg_t *cfg,
                         const uint8_t *fields, uint16_t fields_len,
                         const uint8_t *payload, uint16_t payload_len,
                         uint8_t *out, uint16_t out_cap);

#endif /* MOS_COMMON_ENABLE_FRAME_PARSER */

#ifdef __cplusplus
}
#endif

#endif /* MOS_FRAME_PARSER_H */
