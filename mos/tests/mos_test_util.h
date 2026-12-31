/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_TEST_UTIL_H
#define MOS_TEST_UTIL_H

/* 内核自测公共辅助：让同一份测试在 COOP/PREEMPT 两种内核下都能表达“先攒事件、再统一处理”。
 *
 * 两种内核的差异：COOP 下 post 只入队，由 mos_run_once() 逐个分发；
 * PREEMPT 下任务上下文 post 成功后更高优先级 AO 会立刻运行。
 * 测试里凡是需要“事件同时排队”的场景，都用 test_hold()/test_flush() 包裹：
 *   - COOP：hold 为空操作，flush 循环 mos_run_once() 直到空闲
 *   - PREEMPT：hold 提升调度锁到 MOS_MAX_AO，期间 post 只入队；flush 解锁并排空
 * 只要所有事件在 flush 前已入队，两种内核的“按优先级从高到低、同 AO 内 FIFO”
 * 分发顺序一致，因此可以用同一套期望值断言。
 */

#include "mos.h"

/* 攒批开始：返回值传给 test_flush()。 */
static inline mos_sched_status_t test_hold(void)
{
    return mos_sched_lock(MOS_MAX_AO);
}

/* 攒批结束并排空：恢复调度，直到没有可分发事件。 */
static inline void test_flush(mos_sched_status_t hold)
{
    mos_sched_unlock(hold);
    while(mos_run_once())
    {
    }
}

/* 无需攒批时的排空：COOP 逐个分发；PREEMPT 下 post 已同步运行，这里只兜底。 */
static inline void test_drain(void)
{
    while(mos_run_once())
    {
    }
}

#endif /* MOS_TEST_UTIL_H */
