/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_COBS_H
#define MOS_COBS_H

/*
 * ============================================================
 * MOS Common — COBS（Consistent Overhead Byte Stuffing）
 * ============================================================
 *
 * 编码结果不含 0x00 帧分隔符，由调用方追加；无 RTOS 依赖。
 * 流式解码器假定单喂入者。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_COBS_ENCODED_MAX(length) ((length) + (length) / 254u + 1u)

typedef enum
{
    MOS_COBS_NEED_MORE = 0,
    MOS_COBS_FRAME_READY,
    MOS_COBS_ERROR,
    MOS_COBS_BUSY
} mos_cobs_status_t;

typedef struct
{
    uint8_t *buffer;
    size_t   buffer_size;
    size_t   length;
    size_t   ready_length;
    size_t   block_remaining;
    uint32_t frames;
    uint32_t errors;
    uint8_t  pending_zero;
    uint8_t  frame_active;
    uint8_t  discarding;
    uint8_t  frame_ready;
    uint8_t  valid;
} mos_cobs_decoder_t;

#if MOS_COMMON_ENABLE_COBS

size_t mos_cobs_encode(const uint8_t *input, size_t length, uint8_t *output,
                       size_t output_size);
size_t mos_cobs_decode(const uint8_t *input, size_t length, uint8_t *output,
                       size_t output_size);

void mos_cobs_decoder_init(mos_cobs_decoder_t *d, uint8_t *buffer,
                           size_t buffer_size);
mos_cobs_status_t mos_cobs_decoder_feed(mos_cobs_decoder_t *d, uint8_t byte);
const uint8_t *mos_cobs_decoder_frame(const mos_cobs_decoder_t *d,
                                      size_t *length);
/* BUSY 表示帧缓冲区仍由调用方持有，输入字节未消费；取帧处理并 release
 * 后需重喂该字节。顺序：FRAME_READY → frame() → 处理 → release()。 */
void mos_cobs_decoder_release(mos_cobs_decoder_t *d);

#endif /* MOS_COMMON_ENABLE_COBS */

#ifdef __cplusplus
}
#endif

#endif /* MOS_COBS_H */
