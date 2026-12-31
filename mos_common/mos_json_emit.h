/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_JSON_EMIT_H
#define MOS_JSON_EMIT_H

/*
 * ============================================================
 * MOS Common — 有界缓冲 JSON 生成器
 * ============================================================
 *
 * 输出写入调用方定长缓冲；溢出后 sticky，后续写失败，finish 失败。
 * 逗号/冒号由容器状态自动管理；字符串按 JSON 规范转义。
 * 无堆、无 RTOS；默认无浮点（MOS_COMMON_ENABLE_JSON_EMIT_FLOAT 才开）。
 * 裁剪：MOS_COMMON_ENABLE_JSON_EMIT。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MOS_JSON_EMIT_MAX_DEPTH
#define MOS_JSON_EMIT_MAX_DEPTH 8u /* 对象/数组最大嵌套层数 */
#endif

#define MOS_JSON_EMIT_OK            0   /* 成功 */
#define MOS_JSON_EMIT_ERR_ARG      (-1) /* 空指针等非法参数 */
#define MOS_JSON_EMIT_ERR_FULL     (-2) /* 深度已满 */
#define MOS_JSON_EMIT_ERR_OVERFLOW (-3) /* 缓冲溢出（sticky） */
#define MOS_JSON_EMIT_ERR_STATE    (-4) /* 容器状态不符（如未闭合） */

typedef struct {
    char *buffer;
    size_t capacity;
    size_t length;                  /* 已写入有效字节（不含 '\0'） */
    uint8_t depth;
    /* bit i：object_mask 置位=该层为对象；first_mask 置位=该层尚无元素 */
    uint16_t object_mask;
    uint16_t first_mask;
    bool overflowed;
    bool expect_value;              /* 刚输出 key，下一值不带逗号 */
} mos_json_emit_t;

#if MOS_COMMON_ENABLE_JSON_EMIT

/* 绑定输出缓冲；capacity 含结尾 NUL 空间。 */
void mos_json_emit_init(mos_json_emit_t *emit, char *buffer, size_t capacity);

int mos_json_emit_object_begin(mos_json_emit_t *emit); /* 输出 '{' */
int mos_json_emit_array_begin(mos_json_emit_t *emit);  /* 输出 '[' */
int mos_json_emit_object_end(mos_json_emit_t *emit);   /* 输出 '}' */
int mos_json_emit_array_end(mos_json_emit_t *emit);    /* 输出 ']' */

/* 对象内写 key（含引号与冒号）；仅在 object 层合法。 */
int mos_json_emit_key(mos_json_emit_t *emit, const char *key);

int mos_json_emit_string(mos_json_emit_t *emit, const char *value);
int mos_json_emit_int(mos_json_emit_t *emit, int32_t value);
int mos_json_emit_uint(mos_json_emit_t *emit, uint32_t value);
/* 定点：scaled / 10^decimals，如 2550 + 2 → "25.50"；无软浮点。 */
int mos_json_emit_fixed(mos_json_emit_t *emit, int32_t scaled,
                        uint8_t decimals);
#if MOS_COMMON_ENABLE_JSON_EMIT_FLOAT
int mos_json_emit_float(mos_json_emit_t *emit, float value, uint8_t decimals);
/* 去掉尾随 0 的小数输出。 */
int mos_json_emit_float_trim(mos_json_emit_t *emit, float value,
                             uint8_t max_decimals);
#endif
int mos_json_emit_bool(mos_json_emit_t *emit, bool value);
int mos_json_emit_null(mos_json_emit_t *emit);
/* 原样写入已合法的 JSON 片段（调用方保证语法）。 */
int mos_json_emit_raw(mos_json_emit_t *emit, const char *raw, size_t length);

/* 未闭合/溢出/空输出失败；成功时 buffer 已 NUL 结尾，长度见 emit->length。 */
int mos_json_emit_finish(mos_json_emit_t *emit);

#endif /* MOS_COMMON_ENABLE_JSON_EMIT */

#ifdef __cplusplus
}
#endif

#endif /* MOS_JSON_EMIT_H */
