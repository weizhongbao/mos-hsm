/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef LEG_H
#define LEG_H

#include "mos.h"

#ifndef MOSSM_TRACE
#define MOSSM_TRACE(k_, s_) ((void)0)
#endif

typedef enum {
    LEG_S_TOP = 0,
    LEG_S_STANCE = 1,
    LEG_S_LIFT = 2,
    LEG_S_FWD = 3,
    LEG_S_PLANT = 4,
    LEG_S_COUNT
} leg_state_id_t;

enum {
    LEG_EVT_LEG_LIFT = 6,
    LEG_EVT_LEG_FWD = 7,
    LEG_EVT_LEG_PLANT = 8,
    LEG_EVT_STEP_SETTLE = 9,
    LEG_EVT_MODE = 10
};

/* 用法：
 *   static robot_ctx_t storage; robot_ctx_t *ctx = &storage;
 *   static mos_evt_t q[8];
 *   mos_init();
 *   if(!leg_sm_bind(&ctx->ao, q, 8u, ctx, prio))
 *   {
 *       return;  // 注册失败
 *   }
 *   mos_start();  // 统一启动全部已注册 AO（ENTRY/INIT 链）
 * ctx_type 须在 C 文件 includes USER CODE 区包含其定义；
 * ctx->ao 须为 mos_ao_t。
 * 调度内核由编译期 MOS_KERNEL 选择（MOS_KERNEL_COOP / MOS_KERNEL_PREEMPT），
 * 本文件只用状态表与 handler API，与内核选择无关。
 * 动作在 MOS_TRAN 之前执行（即先于源状态 EXIT）；守卫按迁移列表顺序
 * 求值，可能被多次求值，不要有副作用。定义 MOSSM_TRACE(kind, state)
 * 可接入日志或仿真对拍。
 */
extern const mos_state_t g_leg_states[LEG_S_COUNT];
#define LEG_SM_INITIAL LEG_S_TOP

/* 注册 AO 主状态机：填充 mos_ao_cfg_t 并调用 mos_ao_init()；
 * 成功后由 mos_start() 统一启动。prio 须在 1..MOS_MAX_AO 内且唯一。 */
static inline bool leg_sm_bind(mos_ao_t *ao, mos_evt_t *queue,
                               uint8_t qsize, void *user, uint8_t prio)
{
    const mos_ao_cfg_t cfg = {
        .name        = "leg",
        .user        = user,
        .queue_buf       = queue,
        .queue_size       = qsize,
        .states      = g_leg_states,
        .state_count = (uint8_t)LEG_S_COUNT,
        .initial     = (uint8_t)LEG_SM_INITIAL,
        .prio        = prio,
        .pthre       = 0u
    };
    return mos_ao_init(ao, &cfg);
}

#endif
