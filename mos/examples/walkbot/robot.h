/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef RB_H
#define RB_H

#include "mos.h"

#ifndef MOSSM_TRACE
#define MOSSM_TRACE(k_, s_) ((void)0)
#endif

typedef enum {
    RB_S_TOP = 0,
    RB_S_OFF = 1,
    RB_S_STAND = 2,
    RB_S_WALK = 3,
    RB_S_WK_L = 4,
    RB_S_WK_R = 5,
    RB_S_ESTOP = 6,
    RB_S_COUNT
} rb_state_id_t;

enum {
    RB_EVT_POWER_ON = 1,
    RB_EVT_WALK = 2,
    RB_EVT_STOP = 3,
    RB_EVT_ESTOP = 4,
    RB_EVT_RESET = 5,
    RB_EVT_LEG_LIFT = 6,
    RB_EVT_LEG_FWD = 7,
    RB_EVT_LEG_PLANT = 8,
    RB_EVT_STEP_SETTLE = 9,
    RB_EVT_MODE = 10,
    RB_EVT_STEP_DONE = 11
};

/* 用法：
 *   static robot_ctx_t storage; robot_ctx_t *ctx = &storage;
 *   static mos_evt_t q[8];
 *   mos_init();
 *   if(!robot_sm_bind(&ctx->ao, q, 8u, ctx, prio))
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
extern const mos_state_t g_robot_states[RB_S_COUNT];
#define RB_SM_INITIAL RB_S_TOP

/* 注册 AO 主状态机：填充 mos_ao_cfg_t 并调用 mos_ao_init()；
 * 成功后由 mos_start() 统一启动。prio 须在 1..MOS_MAX_AO 内且唯一。 */
static inline bool robot_sm_bind(mos_ao_t *ao, mos_evt_t *queue,
                                 uint8_t qsize, void *user, uint8_t prio)
{
    const mos_ao_cfg_t cfg = {
        .name        = "robot",
        .user        = user,
        .queue_buf       = queue,
        .queue_size       = qsize,
        .states      = g_robot_states,
        .state_count = (uint8_t)RB_S_COUNT,
        .initial     = (uint8_t)RB_SM_INITIAL,
        .prio        = prio,
        .pthre       = 0u
    };
    return mos_ao_init(ao, &cfg);
}

#endif
