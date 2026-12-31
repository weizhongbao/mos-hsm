/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_SUPERVISOR_H
#define MOS_SUPERVISOR_H

/*
 * ============================================================
 * MOS Common — 模块报活与硬件喂狗许可
 * ============================================================
 *
 * 监督一组模块是否在 timeout_ms 内调用过 alive。check() 返回 true
 * 时，所有 required 且未暂停的模块都健康，才允许喂硬件看门狗。
 *
 * 建议由一个 supervisor AO 独占本对象；其他模块只 post 事件，
 * 由该 AO 调 alive/suspend/resume。模块本身不加锁。
 *
 * 槽语义：
 *   required=true   失联则 check() 为 false，禁止喂狗
 *   required=false  仍统计失联和粘滞位，但不阻止喂狗
 *   suspended       暂停期间不参与判定，missing 清掉
 *   miss_count      每次“进入失联”加一（不是每个 tick 加一）
 *   sticky_missing  曾经失联过的槽位图，需显式 clear
 *
 * 时间：now_ms 用无符号减法，允许 tick 回绕。timeout_ms 上限
 * INT32_MAX，保证 (now - last) > timeout 在回绕后仍表示“过了
 * 超时”而不是“刚报活”。
 *
 * 不要在多个抢占上下文直接改同一 supervisor。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_SUPERVISOR_MAX_SLOTS 32u  /* 与 uint32 失联位图同宽 */

typedef struct {
    uint32_t timeout_ms;     /* 两次 alive 之间允许的最大间隔，1..INT32_MAX */
    uint32_t last_alive_ms;  /* 最近一次 alive / register / resume 的时间 */
    uint32_t miss_count;     /* 进入失联状态的次数，饱和 */
    bool     registered;   /* 槽已由 register 启用；未注册槽不参与扫描 */
    bool     required;       /* true：失联会禁止喂狗 */
    bool     suspended;      /* true：本槽不参与健康判定 */
    bool     missing;        /* true：当前已超时，尚未再次 alive */
} mos_supervisor_slot_t;

typedef struct {
    mos_supervisor_slot_t *slots;               /* 调用方提供的槽数组 */
    uint8_t                capacity;            /* 1..32，id 即数组下标 */
    uint32_t               sticky_missing_mask; /* 曾经失联的槽，bit=id */
} mos_supervisor_t;

#if MOS_COMMON_ENABLE_SUPERVISOR

/* 绑定并清零 slots。capacity 必须在 1..MOS_SUPERVISOR_MAX_SLOTS。 */
bool mos_supervisor_init(mos_supervisor_t *supervisor,
                         mos_supervisor_slot_t *slots, uint8_t capacity);

/* 注册或重配一个槽。timeout_ms==0 或过大则失败。now_ms 作为首次报活点。 */
bool mos_supervisor_register(mos_supervisor_t *supervisor, uint8_t id,
                             uint32_t timeout_ms, bool required,
                             uint32_t now_ms);

/* 报活：刷新 last_alive_ms，清除当前 missing。未注册返回 false。 */
bool mos_supervisor_alive(mos_supervisor_t *supervisor,
                          uint8_t id, uint32_t now_ms);

/* 暂停：立即视为健康，直到 resume。用于预期的长时间阻塞（升级、校准）。 */
bool mos_supervisor_suspend(mos_supervisor_t *supervisor, uint8_t id);

/* 恢复：以 now_ms 重新起算超时。 */
bool mos_supervisor_resume(mos_supervisor_t *supervisor,
                           uint8_t id, uint32_t now_ms);

/*
 * 扫描全部已注册且未暂停的槽。
 * 返回 true：所有 required 槽健康，可以喂硬件狗。
 * required_missing_mask 输出当前失联的 required 位图；可为 NULL。
 * supervisor 无效时返回 false，并把 mask 写成 UINT32_MAX。
 */
bool mos_supervisor_check(mos_supervisor_t *supervisor, uint32_t now_ms,
                          uint32_t *required_missing_mask);

/* 返回自 init/clear 后曾失联槽的粘滞位图；无效对象返回 0。 */
uint32_t mos_supervisor_sticky_missing(const mos_supervisor_t *supervisor);

/* 按位清除粘滞失联记录；未置位的 bit 保持不变。 */
void mos_supervisor_clear_sticky(mos_supervisor_t *supervisor, uint32_t mask);

#endif /* MOS_COMMON_ENABLE_SUPERVISOR */

#ifdef __cplusplus
}
#endif

#endif /* MOS_SUPERVISOR_H */
