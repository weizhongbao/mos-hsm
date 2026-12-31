/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_BATTERY_H
#define MOS_BATTERY_H

/*
 * ============================================================
 * MOS Common — 电压查表电量粗估（滤波 + 充放电迟滞 + 涨降速）
 * ============================================================
 *
 * 不是库仑计：适合无分流电阻的小设备。调用方喂毫伏、是否充电、now_ms。
 *
 * 流程：
 *   1) 可选 EMA 滤波电压
 *   2) 单调降压查表（线性插值）得目标百分比
 *   3) 充/放单向迟滞：充电只升、放电只降
 *   4) 按时间限速：max_rise/fall_ppt_per_s，避免一插充电器
 *      端电压抬升就显示满电
 *
 * 表点：按 mv 严格递减，percent 严格递减（满电→空电）。
 * percent 为 0..100。无浮点、无堆、不碰 ADC。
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
    uint16_t mv;      /* 电池端电压，毫伏 */
    uint8_t  percent; /* 0..100 */
} mos_batt_point_t;

typedef struct
{
    const mos_batt_point_t *points; /* 调用方常量表，count>=2 */
    uint8_t                 count;
    uint8_t filter_shift; /* 0=不滤波；否则 y += (x-y)>>shift，常用 2..4 */
    /* 百分比涨/降速（百分点/秒）。0=不限速，直接跟查表目标。 */
    uint8_t max_rise_ppt_per_s;
    uint8_t max_fall_ppt_per_s;
} mos_batt_cfg_t;

typedef struct
{
    mos_batt_cfg_t cfg;
    int32_t        filt_mv;
    uint32_t       last_ms;
    uint16_t       rise_accum_ms; /* 充电限速余数：Σ(dt*rate) 的毫秒小数 */
    uint16_t       fall_accum_ms;
    uint8_t        percent;
    uint8_t        has_filt;
    uint8_t        has_pct;
} mos_battery_t;

#if MOS_COMMON_ENABLE_BATTERY

bool mos_battery_init(mos_battery_t *b, const mos_batt_cfg_t *cfg);
void mos_battery_reset(mos_battery_t *b);

/*
 * 推入一次采样。
 * now_ms：与上次 feed 同一时钟，允许回绕；用于涨降速。
 * 返回 0..100；非法返回 0xFF。
 */
uint8_t mos_battery_feed(mos_battery_t *b, uint16_t mv, bool charging,
                         uint32_t now_ms);

uint8_t mos_battery_percent(const mos_battery_t *b);
int32_t mos_battery_filt_mv(const mos_battery_t *b);

uint8_t mos_battery_lookup(const mos_batt_point_t *points, uint8_t count,
                           uint16_t mv);

#endif /* MOS_COMMON_ENABLE_BATTERY */

#ifdef __cplusplus
}
#endif

#endif /* MOS_BATTERY_H */
