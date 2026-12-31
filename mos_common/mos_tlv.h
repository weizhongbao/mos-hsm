/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_TLV_H
#define MOS_TLV_H

/*
 * ============================================================
 * MOS Common — 简易 TLV（Tag u8 + Len u8 + Value）
 * ============================================================
 *
 * 编码：连续 [T][L][V…]，L 为 Value 字节数（0..255）。
 * 无嵌套、无扩展长度；适合短配置/命令载荷，配合 mos_framer。
 *
 * 写：mos_tlv_put_* 追加；读：mos_tlv_find / foreach 回调。
 * 无堆；失败不部分提交（put 前检查剩余空间）。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    uint8_t *buf;
    uint16_t capacity;
    uint16_t length; /* 已用字节 */
} mos_tlv_buf_t;

typedef struct
{
    const uint8_t *buf;
    uint16_t       length;
    uint16_t       offset; /* 解析游标 */
} mos_tlv_view_t;

typedef bool (*mos_tlv_walk_fn_t)(uint8_t tag, const uint8_t *val, uint8_t len,
                                  void *ctx);

#if MOS_COMMON_ENABLE_TLV

/* 绑定编码输出缓冲并置 length=0；mem 为 NULL 或 capacity 为 0 返回 false。 */
bool mos_tlv_buf_init(mos_tlv_buf_t *b, uint8_t *mem, uint16_t capacity);
/* 重置已用长度为 0 以便复用缓冲；b 为 NULL 时忽略。 */
void mos_tlv_buf_reset(mos_tlv_buf_t *b);

/* 追加一条 [tag][len][val] 记录；空间不足或参数非法时不修改缓冲并返回 false。 */
bool mos_tlv_put(mos_tlv_buf_t *b, uint8_t tag, const void *val, uint8_t len);
/* 追加 1 字节 uint8_t TLV 记录；失败返回 false。 */
bool mos_tlv_put_u8(mos_tlv_buf_t *b, uint8_t tag, uint8_t v);
/* 追加 2 字节小端序 uint16_t TLV 记录；失败返回 false。 */
bool mos_tlv_put_u16_le(mos_tlv_buf_t *b, uint8_t tag, uint16_t v);
/* 追加 4 字节小端序 uint32_t TLV 记录；失败返回 false。 */
bool mos_tlv_put_u32_le(mos_tlv_buf_t *b, uint8_t tag, uint32_t v);

/* 初始化只读解析视图并将游标 offset 归零；length > 0 且 buf 为 NULL 返回 false。 */
bool mos_tlv_view_init(mos_tlv_view_t *v, const uint8_t *buf, uint16_t length);

/* 找第一个 tag；*val_out 指向缓冲内 value；未找到 false。 */
bool mos_tlv_find(const uint8_t *buf, uint16_t length, uint8_t tag,
                  const uint8_t **val_out, uint8_t *len_out);

/* 顺序遍历；回调返回 false 则提前停止。格式错误返回 false。 */
bool mos_tlv_foreach(const uint8_t *buf, uint16_t length,
                     mos_tlv_walk_fn_t fn, void *ctx);

#endif /* MOS_COMMON_ENABLE_TLV */

#ifdef __cplusplus
}
#endif

#endif /* MOS_TLV_H */
