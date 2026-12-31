/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_SAMPLER_H
#define MOS_SAMPLER_H

/*
 * ============================================================
 * MOS Common — 多通道采样周期表
 * ============================================================
 *
 * 每槽独立 period_ms；poll(now) 返回到期通道位图并推进 next_due。
 * 不启动定时器、不读传感器——AO 用位图决定去采谁。
 *
 * period=0：禁用该槽。首次 enable 时 next_due = now（立即到期一次）。
 * now_ms 有符号差比较；period 须 1..INT32_MAX。最多 32 槽。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_SAMPLER_MAX_SLOTS 32u

typedef struct
{
    uint32_t period_ms; /* 0=关；否则采样周期 */
    uint32_t next_due_ms;
    uint8_t  enabled;
} mos_sampler_slot_t;

typedef struct
{
    mos_sampler_slot_t *slots;
    uint8_t             capacity;
} mos_sampler_t;

#if MOS_COMMON_ENABLE_SAMPLER

bool mos_sampler_init(mos_sampler_t *s, mos_sampler_slot_t *slots,
                      uint8_t capacity);

/* period_ms=0 关闭；>0 启用并令该槽立即到期一次。 */
bool mos_sampler_set_period(mos_sampler_t *s, uint8_t id, uint32_t period_ms,
                            uint32_t now_ms);

bool mos_sampler_enable(mos_sampler_t *s, uint8_t id, bool on, uint32_t now_ms);

/* 扫描到期槽：置位 due_mask，推进 next_due += period（按到期时刻对齐）。 */
uint8_t mos_sampler_poll(mos_sampler_t *s, uint32_t now_ms, uint32_t *due_mask);

#endif /* MOS_COMMON_ENABLE_SAMPLER */

#ifdef __cplusplus
}
#endif

#endif /* MOS_SAMPLER_H */
