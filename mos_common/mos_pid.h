/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_PID_H
#define MOS_PID_H

/*
 * ============================================================
 * MOS Common — 定点 PID（无浮点）
 * ============================================================
 *
 * 增益与输出均为 int32；kp/ki/kd 按「毫单位」解释（1000 = 1.0）。
 * dt 为毫秒。积分抗饱和 + 首周期抑微分。无堆、无 RTOS。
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
    int32_t kp_milli;
    int32_t ki_milli;
    int32_t kd_milli;
    int32_t out_min;
    int32_t out_max;
    int32_t integral; /* 已含 Ki 的累积（同 out 量纲） */
    int32_t prev_error;
    uint8_t first_run;
    int32_t integral_limit;
    int32_t integral_rem;
} mos_pid_t;

#if MOS_COMMON_ENABLE_PID

bool mos_pid_init(mos_pid_t *pid, int32_t kp_milli, int32_t ki_milli,
                  int32_t kd_milli, int32_t out_min, int32_t out_max);
void mos_pid_reset(mos_pid_t *pid);
void mos_pid_set_gains(mos_pid_t *pid, int32_t kp_milli, int32_t ki_milli,
                       int32_t kd_milli);
void mos_pid_set_limits(mos_pid_t *pid, int32_t out_min, int32_t out_max);
/* 默认（limit=0）保持输出量程 40% 的积分限幅，避免改变旧调用方行为；
 * 正值设为自定义 ±限幅并立即夹紧当前积分；负值忽略。 */
void mos_pid_set_integral_limit(mos_pid_t *pid, int32_t limit);

/* setpoint/measurement/输出同一量纲；dt_ms<=0 按 1ms。 */
int32_t mos_pid_update(mos_pid_t *pid, int32_t setpoint, int32_t measurement,
                       int32_t dt_ms);

#endif /* MOS_COMMON_ENABLE_PID */

#ifdef __cplusplus
}
#endif

#endif /* MOS_PID_H */
