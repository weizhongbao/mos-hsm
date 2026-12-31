/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_POWER_SERVICE_TEMPLATE_H
#define MOS_POWER_SERVICE_TEMPLATE_H

#include "mos.h"
#include "../../mos_common/mos_power_gate.h"
#if !MOS_COMMON_ENABLE_POWER_GATE
#error "mos_power_service_template requires MOS_COMMON_ENABLE_POWER_GATE"
#endif

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    mos_ao_t         ao;
    mos_power_gate_t gate;
    mos_timer_id_t   poll_timer;
    uint32_t         poll_generation;
    uint32_t         poll_ms;          /* 周期检查 can_sleep；0=仅事件驱动 */
    uint32_t         sleep_enter_count;
    uint32_t         wake_count;
    uint32_t         timer_fail_count;
    uint8_t          gate_capacity;
    bool             slept;            /* 本次进入 SLEEP 态是否实际执行了休眠回调 */
} mos_power_service_template_t;

/* 注意：多 AO 生产工程建议在内核空闲钩子中判定休眠并使用 mos_port_wfi()（勿在 BASEPRI 下裸调 __WFI()）；
 * 本模板 AO 队列深度建议 >= 2，确保休眠返回后可合并投递 WAKE 事件。
 * 在 AO 任务中进入非阻塞低功耗；返回后平台可能已因中断唤醒。 */
void mos_power_service_template_port_enter_sleep(mos_power_service_template_t *ctx);
/* 在 AO 任务中恢复时钟和外设且不阻塞状态机调度。 */
void mos_power_service_template_port_leave_sleep(mos_power_service_template_t *ctx);

bool mos_power_service_template_init(mos_power_service_template_t *ctx,
                                     mos_evt_t *queue, uint8_t queue_size,
                                     uint8_t prio, uint32_t poll_ms,
                                     uint8_t gate_capacity);
bool mos_power_service_template_hold(mos_power_service_template_t *ctx,
                                     uint8_t id);
bool mos_power_service_template_release(mos_power_service_template_t *ctx,
                                        uint8_t id);
bool mos_power_service_template_wake(mos_power_service_template_t *ctx);

#ifdef __cplusplus
}
#endif

#endif
