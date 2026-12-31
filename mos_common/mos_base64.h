/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_BASE64_H
#define MOS_BASE64_H

/*
 * ============================================================
 * MOS Common — RFC 4648 Base64 编解码
 * ============================================================
 *
 * 标准字母表 + '=' 填充。编码输出以 NUL 结尾。无堆、无 RTOS、无浮点。
 * 裁剪：MOS_COMMON_ENABLE_BASE64。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 编码所需输出字节数（不含结尾 NUL）。 */
#define MOS_BASE64_ENCODE_LEN(in_len) ((((in_len) + 2u) / 3u) * 4u)
/* 解码输出上界（实际可能因填充少 1～2 字节）。 */
#define MOS_BASE64_DECODE_MAX(in_len) (((in_len) / 4u) * 3u)

#if MOS_COMMON_ENABLE_BASE64

/*
 * 编码：成功返回写入字符数（不含 NUL）；
 * output_length 须 >= ENCODE_LEN+1；缓冲不足或参数非法返回 -1。
 */
int32_t mos_base64_encode(const void *input, size_t input_length,
                          char *output, size_t output_length);

/*
 * 解码：成功返回解码字节数；
 * 非法字符、错误填充、长度非 4 对齐或输出越界返回 -1。
 */
int32_t mos_base64_decode(const char *input, size_t input_length,
                          void *output, size_t output_length);

#endif /* MOS_COMMON_ENABLE_BASE64 */

#ifdef __cplusplus
}
#endif

#endif /* MOS_BASE64_H */
