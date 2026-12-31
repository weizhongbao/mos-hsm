/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_WATCHDOG_SERVICE_TEMPLATE_H
#define MOS_WATCHDOG_SERVICE_TEMPLATE_H

#include "mos.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    mos_ao_t       ao;                /* 内核 AO 控制块 */
    mos_timer_id_t window_timer;      /* 本轮喂狗窗口定时器 */
    uint32_t       window_generation;  /* 区分暂停前已入队的窗口事件 */
    uint32_t       required_mask;     /* 必须报活的参与者位图 */
    uint32_t       seen_mask;         /* 本窗口已报活位图；AO 写入 */
    volatile uint32_t pending_alive_mask; /* 跨上下文合并的待收割报活位图 */
    uint32_t       last_missing_mask; /* 最近一次缺失位图；AO 写入 */
    uint32_t       window_ms;         /* 喂狗窗口时长，单位毫秒 */
    uint32_t       feed_count;        /* 成功喂狗次数；AO 累计 */
    uint32_t       miss_window_count; /* 缺失窗口数；AO 累计 */
    uint32_t       timer_fail_count;  /* 定时器装载失败数；AO 饱和累计 */
    uint8_t        max_miss;          /* 允许连续缺失窗口数 */
    uint8_t        miss_streak;       /* 当前连续缺失窗口数；AO 写入 */
} mos_watchdog_service_template_t;

/* 在 AO 任务中执行一次非阻塞硬件喂狗，避免 ISR 执行设备操作。 */
void mos_watchdog_service_template_port_feed(mos_watchdog_service_template_t *ctx);

bool mos_watchdog_service_template_init(mos_watchdog_service_template_t *ctx,
                                        mos_evt_t *queue_storage, uint8_t qsize,
                                        uint8_t prio, uint32_t required_mask,
                                        uint32_t window_ms, uint8_t max_miss);
bool mos_watchdog_service_template_alive(mos_watchdog_service_template_t *ctx,
                                         uint32_t module_mask);

#ifdef __cplusplus
}
#endif

#endif
