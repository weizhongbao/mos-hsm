/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_CALENDAR_H
#define MOS_CALENDAR_H

/*
 * ============================================================
 * MOS Common — 日历 / 墙钟规则纯计算
 * ============================================================
 *
 * 只做公历换算与“下一次触发 UTC 秒”，不申请定时器、不 post、不碰 RTC。
 * 投递与深睡闹钟见 mos/mos_cal_service.h。
 *
 * 时间基：uint64_t UTC Unix 秒（1970-01-01T00:00:00Z 起，忽略闰秒）。
 * 本地墙钟：utc + offset_sec（DST 由板级改 offset，本模块无时区库）。
 *
 * next 语义：严格晚于 now_utc（>）；ONCE 已过期返回 false。
 * 星期位图：bit0=周一 … bit6=周日（ISO）。
 * 月末钳位：day=31 在短月落到该月最后一天。
 *
 * 无内部锁；纯函数可重入。裁剪：MOS_COMMON_ENABLE_CALENDAR。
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
    uint16_t year;  /* 公历年，建议 >= 1970 */
    uint8_t  month; /* 1..12 */
    uint8_t  day;   /* 1..31 */
    uint8_t  hour;  /* 0..23 */
    uint8_t  min;   /* 0..59 */
    uint8_t  sec;   /* 0..59 */
} mos_cal_civil_t;

typedef enum
{
    MOS_CAL_ONCE = 1u, /* once_utc 绝对时刻一次 */
    MOS_CAL_DAILY,     /* 每天 local hour:min:sec */
    MOS_CAL_WEEKLY,    /* wday_mask + local 时刻 */
    MOS_CAL_MONTHLY,   /* day(1..31 钳月末) + 时刻 */
    MOS_CAL_YEARLY,    /* month+day + 时刻 */
    MOS_CAL_EVERY      /* anchor_utc 起每 interval_sec 秒 */
} mos_cal_kind_t;

typedef struct
{
    mos_cal_kind_t kind;
    uint64_t       once_utc;     /* ONCE */
    uint64_t       anchor_utc;   /* EVERY */
    uint32_t       interval_sec; /* EVERY，须 >= 1 */
    uint8_t        hour;         /* DAILY/WEEKLY/MONTHLY/YEARLY */
    uint8_t        min;
    uint8_t        sec;
    uint8_t        month;        /* YEARLY 1..12 */
    uint8_t        day;          /* MONTHLY/YEARLY 1..31 */
    uint8_t        wday_mask;    /* WEEKLY：bit0=周一..bit6=周日，至少 1 位 */
} mos_cal_rule_t;

#if MOS_COMMON_ENABLE_CALENDAR

/* local 墙上时间 + offset → UTC 秒；非法日期/指针返回 false。 */
bool mos_cal_civil_to_utc(const mos_cal_civil_t *local, int32_t offset_sec,
                          uint64_t *out_utc);

/* UTC 秒 → local 墙上时间；非法指针返回 false。 */
bool mos_cal_utc_to_civil(uint64_t utc, int32_t offset_sec,
                          mos_cal_civil_t *out_local);

/* 校验规则字段是否自洽（不依赖 now）。 */
bool mos_cal_rule_valid(const mos_cal_rule_t *rule);

/*
 * 计算严格晚于 now_utc 的下一次触发。
 * ONCE 已过期、规则非法、指针空 → false；*out_next 仅在 true 时写入。
 */
bool mos_cal_next_utc(const mos_cal_rule_t *rule, uint64_t now_utc,
                      int32_t offset_sec, uint64_t *out_next);

#endif /* MOS_COMMON_ENABLE_CALENDAR */

#ifdef __cplusplus
}
#endif

#endif /* MOS_CALENDAR_H */
