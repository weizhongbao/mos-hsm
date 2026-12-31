/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef ROBOT_CTX_H
#define ROBOT_CTX_H

#include "mos.h"

/* 应用上下文：容器 AO + 两个正交腿组件 HSM + 摆动腿选择 + 步态计数器。
 * 容器与腿组件 handler 收到的都是容器 mos_ao_t，ao->user 指向本结构体，
 * 因此 leg 模型同样用 robot_ctx_t 访问共享数据；
 * 组件 action 里用 mos_current_hsm() 区分当前正在派发的是哪条腿。
 * 腿组件经 mos_ao_comp_init() 注册进 ao->comps，mos_start 时随容器自动启动；
 * wk_l/wk_r 用 mos_ao_comp_dispatch() 把腿指令扇出到两条腿，
 * 由各腿迁移上的 swing 守卫选出当前摆动腿响应。 */
typedef struct
{
    mos_ao_t   ao;           /* 容器 AO，须为首成员便于 (robot_ctx_t*)ao 互转 */
    mos_hsm_t  leg_l;        /* 正交组件 HSM：左腿状态机（g_leg_states 实例 1） */
    mos_hsm_t  leg_r;        /* 正交组件 HSM：右腿状态机（g_leg_states 实例 2） */
    mos_hsm_t *swing;        /* 当前摆动腿：wk_l/wk_r 的 ENTRY 置为 &leg_l/&leg_r，
                              * 腿组件迁移守卫据此决定本实例是否响应腿指令 */
    int        pos_l;        /* 左腿累计前伸量（LEG_FWD 迁移自增） */
    int        pos_r;        /* 右腿累计前伸量 */
    int        steps_l;      /* 左腿完成步数（STEP_SETTLE 迁移自增） */
    int        steps_r;      /* 右腿完成步数 */
} robot_ctx_t;

#endif /* ROBOT_CTX_H */
