/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_SHA256_H
#define MOS_SHA256_H

/*
 * ============================================================
 * MOS Common — SHA-256 摘要（FIPS 180-4）
 * ============================================================
 *
 * 流式 init/update/final + oneshot。无堆、无 RTOS、无浮点。
 * 大端 load/store 手工移位，与主机字节序无关。
 * 裁剪：MOS_COMMON_ENABLE_SHA256。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_SHA256_DIGEST_SIZE 32u /* 摘要字节数 */
#define MOS_SHA256_BLOCK_SIZE  64u /* 压缩块字节数 */

typedef struct
{
    uint32_t state[8];                      /* 中间哈希 H0..H7 */
    uint8_t  block[MOS_SHA256_BLOCK_SIZE];  /* 未满一块的暂存 */
    uint64_t total_bytes;                   /* 已喂入总字节（含暂存前） */
    size_t   block_len;                     /* block[] 已用长度 0..63 */
} mos_sha256_ctx_t;

#if MOS_COMMON_ENABLE_SHA256

/* 初始化上下文为标准 IV；ctx 不可为 NULL。 */
void mos_sha256_init(mos_sha256_ctx_t *ctx);

/* 追加数据；可多次调用。data==NULL 且 length>0 时忽略本段。 */
void mos_sha256_update(mos_sha256_ctx_t *ctx, const void *data, size_t length);

/* 收尾填充并写出 32 字节摘要；之后须重新 init 才能再用同一 ctx。 */
void mos_sha256_final(mos_sha256_ctx_t *ctx,
                      uint8_t digest[MOS_SHA256_DIGEST_SIZE]);

/* 一次性摘要：等价 init+update+final。 */
void mos_sha256_oneshot(const void *data, size_t length,
                        uint8_t digest[MOS_SHA256_DIGEST_SIZE]);

#endif /* MOS_COMMON_ENABLE_SHA256 */

#ifdef __cplusplus
}
#endif

#endif /* MOS_SHA256_H */
