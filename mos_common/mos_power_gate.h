/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_POWER_GATE_H
#define MOS_POWER_GATE_H

/*
 * ============================================================
 * MOS Common — 休眠否决 / 电源就绪位图
 * ============================================================
 *
 * 各模块用 hold(id) 声明“不可睡”，release(id) 放开。
 * can_sleep() 当无任何 hold 时为 true。
 *
 * 可选 sticky_held：曾经 hold 过的槽，诊断用，需 clear。
 * 不碰时钟/PMU；电源 AO 据此决定是否进 STOP。最多 32 槽。
 * hold/release 是非原子读-改-写；多上下文（ISR+任务）调用时须由调用方串行化。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_POWER_GATE_MAX_SLOTS 32u

typedef struct
{
    uint32_t hold_mask;   /* bit=id，1=否决休眠 */
    uint32_t sticky_mask; /* 曾经 hold 过 */
    uint8_t  capacity;    /* 1..32，合法 id 范围 */
} mos_power_gate_t;

#if MOS_COMMON_ENABLE_POWER_GATE

/* 初始化电源门控位图并清零 hold/sticky 掩码；capacity 须为 1..32。 */
bool mos_power_gate_init(mos_power_gate_t *g, uint8_t capacity);

/* 置位槽 id（否决休眠）并同步记录到 sticky_mask；越界或 g 为 NULL 返回 false。 */
bool mos_power_gate_hold(mos_power_gate_t *g, uint8_t id);
/* 清除槽 id 的休眠否决位（保留 sticky_mask）；越界或 g 为 NULL 返回 false。 */
bool mos_power_gate_release(mos_power_gate_t *g, uint8_t id);

/* 无任何槽位持锁时返回 true；g 为 NULL 时返回 false。 */
bool mos_power_gate_can_sleep(const mos_power_gate_t *g);
/* 返回当前持锁位图（bit i 对应槽 i）；g 为 NULL 时返回 0。 */
uint32_t mos_power_gate_hold_mask(const mos_power_gate_t *g);
/* 返回自上次清零以来曾持锁过的累计位图；g 为 NULL 时返回 0。 */
uint32_t mos_power_gate_sticky_mask(const mos_power_gate_t *g);
/* 清零历史持锁诊断位图 sticky_mask（不影响当前 hold_mask）。 */
void mos_power_gate_clear_sticky(mos_power_gate_t *g);

#endif /* MOS_COMMON_ENABLE_POWER_GATE */

#ifdef __cplusplus
}
#endif

#endif /* MOS_POWER_GATE_H */
