/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_DEADLINE_H
#define MOS_DEADLINE_H

/*
 * ============================================================
 * MOS Common — 多槽作业软超时表
 * ============================================================
 *
 * 与 mos_supervisor（模块报活）互补：这里跟踪“某次作业是否在
 * deadline 前完成”。start → 忙；cancel/complete → 空闲；
 * check(now) 找出已到期槽。
 *
 * 不申请定时器、不 post；AO 用 check 结果自行告警/重试。
 * now_ms 有符号差比较，单次 timeout 须 <= INT32_MAX。
 * 槽数最多 32（与 uint32 位图同宽）。无内部锁。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_DEADLINE_MAX_SLOTS 32u

typedef struct
{
    uint32_t deadline_ms; /* 绝对到期时刻（与 now 同一时钟） */
    uint8_t  armed;       /* 1=等待到期 */
} mos_deadline_slot_t;

typedef struct
{
    mos_deadline_slot_t *slots;
    uint8_t              capacity; /* 1..32 */
} mos_deadline_t;

#if MOS_COMMON_ENABLE_DEADLINE

bool mos_deadline_init(mos_deadline_t *d, mos_deadline_slot_t *slots,
                       uint8_t capacity);

/* 从 now 起 timeout_ms 后到期；已 armed 则刷新。timeout=0 非法。 */
bool mos_deadline_start(mos_deadline_t *d, uint8_t id, uint32_t now_ms,
                        uint32_t timeout_ms);

bool mos_deadline_cancel(mos_deadline_t *d, uint8_t id);

/* 扫描：清除已到期槽的 armed，置位 *expired_mask（bit=id），返回到期个数。 */
uint8_t mos_deadline_check(mos_deadline_t *d, uint32_t now_ms,
                           uint32_t *expired_mask);

bool mos_deadline_is_armed(const mos_deadline_t *d, uint8_t id);

#endif /* MOS_COMMON_ENABLE_DEADLINE */

#ifdef __cplusplus
}
#endif

#endif /* MOS_DEADLINE_H */
