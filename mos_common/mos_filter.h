/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_FILTER_H
#define MOS_FILTER_H

/*
 * ============================================================
 * MOS Common — 轻量采样滤波（无浮点）
 * ============================================================
 *
 * - avg：滑动窗口算术平均（调用方提供 int32 环形缓冲）
 * - median3：三点中值
 * - slew：相邻样本最大变化量限幅
 *
 * 全部纯函数/对象状态，无堆、无阻塞。裁剪：MOS_COMMON_ENABLE_FILTER。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    int32_t *buf;     /* 调用方提供，长度 = capacity */
    uint16_t capacity; /* >= 1 */
    uint16_t count;    /* 已填样本数 */
    uint16_t head;     /* 下一写入下标 */
    int64_t  sum;      /* 窗口和，避免反复累加 */
} mos_filter_avg_t;

typedef struct
{
    int32_t a;
    int32_t b;
    int32_t c;
    uint8_t n; /* 已收到 0..3 */
} mos_filter_median3_t;

typedef struct
{
    int32_t last;
    int32_t max_delta; /* >= 0；每步 |Δ| 上限 */
    uint8_t has_last;
} mos_filter_slew_t;

#if MOS_COMMON_ENABLE_FILTER

/* 绑定长度等于 capacity（>= 1）的 int32 环形缓冲并清空状态；参数非法返回 false。 */
bool mos_filter_avg_init(mos_filter_avg_t *f, int32_t *buf, uint16_t capacity);
/* 清空滑动平均窗口计数、写指针与累加和；f 为 NULL 时忽略。 */
void mos_filter_avg_reset(mos_filter_avg_t *f);
/* 推入样本，写出当前窗口平均到 *out；未满窗也按已有样本平均。 */
bool mos_filter_avg_push(mos_filter_avg_t *f, int32_t sample, int32_t *out);

/* 清空三点中值滤波的历史样本计数与缓存；f 为 NULL 时忽略。 */
void mos_filter_median3_reset(mos_filter_median3_t *f);
/* 样本不足 3 个时原样输出最新值；满 3 后输出中值。 */
bool mos_filter_median3_push(mos_filter_median3_t *f, int32_t sample, int32_t *out);

/* 初始化限斜率滤波器并设置单步最大变化量 max_delta（>= 0）；参数非法返回 false。 */
bool mos_filter_slew_init(mos_filter_slew_t *f, int32_t max_delta);
/* 清除上一输出记录，下次推入将直接作为初值；f 为 NULL 时忽略。 */
void mos_filter_slew_reset(mos_filter_slew_t *f);
/* 推入样本并将相对上一输出的步进限幅在 [-max_delta, +max_delta] 内写出到 *out；首样本原样输出。 */
bool mos_filter_slew_push(mos_filter_slew_t *f, int32_t sample, int32_t *out);

#endif /* MOS_COMMON_ENABLE_FILTER */

#ifdef __cplusplus
}
#endif

#endif /* MOS_FILTER_H */
