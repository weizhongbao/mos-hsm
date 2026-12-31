/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_CAL_SERVICE_H
#define MOS_CAL_SERVICE_H

/*
 * ============================================================
 * MOS 日历服务：规则槽 + 到期投递 + 下次唤醒（低功耗）
 * ============================================================
 *
 * 依赖 mos_common/mos_calendar 纯计算；本模块负责：
 *   - 静态槽表（规则 / 目标 AO / 投递方式 / 漏触发策略）
 *   - sync：按墙钟推进、到期 post、重算 next
 *   - 导出 earliest next_wake_utc，供板级设 RTC alarm
 *   - 可选软定时 kick（距下次 ≤ MOS_MAX_DELAY_MS 时 post_later）
 *
 * 不实现 RTC 硬件；port 钩子由板级提供。
 * 编译：MOS_ENABLE_CAL_SERVICE=1，并链接 mos_calendar.c；
 * include 路径需同时有 mos/ 与 mos_common/。
 * ============================================================
 */

#include "mos.h"
#include "mos_calendar.h"

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#if MOS_ENABLE_CAL_SERVICE

#if !MOS_COMMON_ENABLE_CALENDAR
#error "MOS_ENABLE_CAL_SERVICE requires MOS_COMMON_ENABLE_CALENDAR"
#endif

typedef enum
{
    MOS_CAL_POST_NORMAL = 0u, /* mos_post */
    MOS_CAL_POST_LATEST       /* mos_post_latest */
} mos_cal_post_mode_t;

typedef enum
{
    MOS_CAL_MISS_SKIP = 0u, /* 已过期：不补发，只算下次 */
    MOS_CAL_MISS_FIRE_ONCE  /* 已过期：补发一次再续期 */
} mos_cal_miss_policy_t;

typedef struct
{
    mos_cal_rule_t       rule;
    mos_ao_t            *ao;
    mos_sig_t            sig;
    uint32_t             arg;
    mos_cal_post_mode_t  post_mode;
    mos_cal_miss_policy_t miss_policy;
    uint8_t              enabled;     /* 0/1 */
    uint8_t              next_valid;  /* 运行态：next_utc 是否有效 */
    uint64_t             next_utc;    /* 运行态 */
} mos_cal_slot_t;

typedef struct
{
    uint64_t (*now_utc)(void);              /* 必填 */
    int32_t  (*utc_offset_sec)(void);       /* 必填 */
    bool     (*arm_rtc_alarm)(uint64_t wake_utc); /* 可选，NULL 忽略 */
    void     (*disarm_rtc_alarm)(void);     /* 可选 */
} mos_cal_port_t;

typedef struct
{
    mos_cal_slot_t      *slots;
    uint8_t              slot_count;
    const mos_cal_port_t *port;
    uint64_t             earliest_next_utc;
    uint8_t              earliest_valid;
    mos_ao_t            *kick_ao;     /* 可选软触发目标 */
    mos_sig_t            kick_sig;
    mos_timer_id_t       soft_id;     /* 0=未装载 */
    uint8_t              soft_armed;
} mos_cal_service_t;

bool mos_cal_service_init(mos_cal_service_t *svc, mos_cal_slot_t *slots,
                          uint8_t slot_count, const mos_cal_port_t *port);

/* 启用/禁用槽；启用时按当前墙钟预计算 next（不投递）。 */
bool mos_cal_service_set_enabled(mos_cal_service_t *svc, uint8_t index,
                                 bool enabled);

/*
 * 推进服务：读 port 墙钟，处理到期槽，更新 earliest，可选重装软 kick，
 * 并调用 arm_rtc_alarm(earliest)（若钩子非 NULL）。
 */
void mos_cal_service_sync(mos_cal_service_t *svc);

/* 配置软 kick：距下次 ≤ MOS_MAX_DELAY_MS 时 post_later(kick_ao, kick_sig)。
 * ao 为 NULL 表示关闭软定时。 */
bool mos_cal_service_set_soft_kick(mos_cal_service_t *svc, mos_ao_t *ao,
                                   mos_sig_t sig);

bool mos_cal_service_next_wake_utc(const mos_cal_service_t *svc,
                                   uint64_t *out_utc);

/* 距下次唤醒的整秒；无日程返回 UINT32_MAX；已到期返回 0。 */
uint32_t mos_cal_service_seconds_until(const mos_cal_service_t *svc,
                                       uint64_t now_utc);

#endif /* MOS_ENABLE_CAL_SERVICE */

#ifdef __cplusplus
}
#endif

#endif /* MOS_CAL_SERVICE_H */
