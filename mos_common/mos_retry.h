/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_RETRY_H
#define MOS_RETRY_H

/*
 * ============================================================
 * MOS Common — 有限重试与退避策略
 * ============================================================
 *
 * 只计算“下一次该等多久、还能不能试”，不申请定时器、不阻塞、
 * 不投递事件。调用方在 AO 里用返回的 delay_ms 去 arm 软定时器。
 *
 * 一轮事务：
 *   1. init() 或成功后 reset()
 *   2. 第一次真正的操作不计入 limit（limit=3 表示失败后再试 3 次）
 *   3. 失败时 fail(&delay_ms)：还有预算则输出等待时间并 used++
 *   4. 预算耗尽或对象无效时 fail() 返回 false，不改 *delay_ms
 *
 * 退避：
 *   multiplier==1  固定间隔，每次都是 initial_ms
 *   multiplier>=2  指数：initial, initial*m, initial*m^2, ... 封顶 maximum_ms
 *   initial_ms 允许 0（立即重试）；maximum_ms 最多 INT32_MAX
 *   乘法前用除法判断是否会超过上限，避免 uint32 回绕
 *
 * 无内部锁；一个 AO 独占，或与其它入口统一加锁。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t initial_ms;  /* 第一次重试等待，允许 0 */
    uint32_t maximum_ms;  /* 退避上限，<= INT32_MAX */
    uint32_t next_ms;     /* 下一次 fail() 将返回的延迟 */
    uint16_t limit;       /* 本轮最多发放的重试次数；0 表示失败即放弃 */
    uint16_t used;        /* 本轮已经发放的次数 */
    uint8_t  multiplier;  /* 1=固定间隔；2..255=指数底数 */
} mos_retry_t;

#if MOS_COMMON_ENABLE_RETRY

/* 参数无效时不修改 *retry。multiplier 必须 >= 1，且 initial_ms <= maximum_ms。 */
bool mos_retry_init(mos_retry_t *retry, uint16_t limit, uint32_t initial_ms,
                    uint32_t maximum_ms, uint8_t multiplier);

/* 新事务开始或上次成功后调用，恢复全部重试预算和初始延迟。 */
void mos_retry_reset(mos_retry_t *retry);

/*
 * true：写入本次等待时间并消耗一次预算，同时算好下一次退避。
 * false：已用尽或对象无效；*delay_ms 保持不变。
 */
bool mos_retry_fail(mos_retry_t *retry, uint32_t *delay_ms);

#endif /* MOS_COMMON_ENABLE_RETRY */

#ifdef __cplusplus
}
#endif

#endif /* MOS_RETRY_H */
