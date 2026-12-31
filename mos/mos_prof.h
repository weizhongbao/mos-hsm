/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_PROF_H
#define MOS_PROF_H

/*
 * 事件 Run-To-Completion 耗时剖析（研发观测，产品 MOS_ENABLE_PROF=0 整段剥离）。
 *
 * - 内核在 AO 主 HSM（hsm == &ao->hsm）的 mos_hsm_dispatch 两端自动采样
 *   32-bit cycle 并换算为 µs（正交子组件不重复记账；PREEMPT 下为含抢占挂钟耗时）
 * - per-AO 聚合：count / sum_us(饱和) / max_us / max_sig
 * - 超过阈值写入环形缓冲（从旧到新可读），并调用弱钩子 mos_prof_on_overrun
 * - 板级提供 mos_port_prof_now / mos_port_prof_cycles_per_us
 *
 * 用法：先 #include "mos.h"（或经由 mos.h 末尾包含），再调用本 API。
 */

#include "mos_conf.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if MOS_ENABLE_PROF

#ifndef MOS_H
#error "Include mos.h before mos_prof.h when MOS_ENABLE_PROF=1"
#endif

typedef struct mos_prof_sample_s {
    mos_ao_id_t ao;   /* 被测 AO 的 prio */
    mos_sig_t   sig;  /* 本次事件信号 */
    uint32_t    us;   /* 本次 RTC 耗时（µs） */
} mos_prof_sample_t;

typedef struct mos_prof_ao_stats_s {
    uint32_t  count;   /* 派发次数；饱和 */
    uint32_t  sum_us;  /* 累计 µs；饱和 */
    uint32_t  max_us;  /* 历史最大 µs */
    mos_sig_t max_sig; /* 产生 max_us 的信号 */
} mos_prof_ao_stats_t;

void mos_prof_set_threshold_us(uint32_t threshold_us);
uint32_t mos_prof_get_threshold_us(void);
/* 清空 per-AO 聚合与 overrun 环形缓冲（保留当前 threshold_us），并推进 epoch 丢弃在途采样。 */
void mos_prof_reset(void);

/* 复制整表 [0..MOS_MAX_AO]；下标 0 不用，与 AO prio 对齐。out 为 NULL 则忽略。 */
void mos_prof_ao_snapshot(mos_prof_ao_stats_t *out);

/* 按从旧到新复制 overrun 样本，返回实际条数（≤ cap / DEPTH）。 */
uint8_t mos_prof_overrun_copy(mos_prof_sample_t *out, uint8_t cap);

/* 超阈值时在临界区外调用；默认 weak 空实现，可覆盖打日志。 */
void mos_prof_on_overrun(const mos_prof_sample_t *sample);

/* 内核用：读取当前统计代际（每次 mos_prof_reset 递增）。 */
uint32_t mos_prof_epoch(void);
/* 内核用：带 epoch 校验记录 dispatch 耗时；若期间发生 reset 则静默丢弃。 */
void mos_prof_record_epoch(const mos_ao_t *ao, const mos_evt_t *evt,
                           uint32_t t0, uint32_t epoch);
/* 兼容入口：按当前 epoch 记录一次 dispatch 耗时（t0 为 mos_port_prof_now() 起点）。 */
void mos_prof_record(const mos_ao_t *ao, const mos_evt_t *evt, uint32_t t0);

#else /* !MOS_ENABLE_PROF */

typedef struct mos_prof_sample_s {
    uint8_t  ao;
    uint16_t sig;
    uint32_t us;
} mos_prof_sample_t;

typedef struct mos_prof_ao_stats_s {
    uint32_t count;
    uint32_t sum_us;
    uint32_t max_us;
    uint16_t max_sig;
} mos_prof_ao_stats_t;

static inline void mos_prof_set_threshold_us(uint32_t threshold_us)
{
    (void)threshold_us;
}

static inline uint32_t mos_prof_get_threshold_us(void)
{
    return 0u;
}

static inline void mos_prof_reset(void)
{
}

static inline void mos_prof_ao_snapshot(mos_prof_ao_stats_t *out)
{
    (void)out;
}

static inline uint8_t mos_prof_overrun_copy(mos_prof_sample_t *out, uint8_t cap)
{
    (void)out;
    (void)cap;
    return 0u;
}

#endif /* MOS_ENABLE_PROF */

#ifdef __cplusplus
}
#endif

#endif /* MOS_PROF_H */
