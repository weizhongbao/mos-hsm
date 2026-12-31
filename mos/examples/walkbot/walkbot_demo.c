/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 多电机（双腿）行走机器人：正交组件模式端到端验证。
 *   robot AO = 容器 HSM：TOP -> {off, stand, walk{wk_l, wk_r}, estop}
 *     - ESTOP 声明在 TOP（超状态捕获，任意子态可达 estop）
 *     - 双腿经 mos_ao_comp_init() 注册，mos_start 时随容器自动启动
 *     - wk_l/wk_r 用 mos_ao_comp_dispatch() 把腿指令扇出到双腿，
 *       由各腿迁移上的 swing 守卫（ctx->swing）选出当前摆动腿响应
 *     - ESTOP 的 ENTRY 扇出 RB_EVT_MODE 模式通知（模式同步约定，
 *       见 mos/README.md），腿组件收到后自行迁回支撑相
 *     - STEP_DONE 在 wk_l <-> wk_r 间切换摆动腿
 *   leg      = 组件 HSM（同一 g_leg_states 表实例化两次）：
 *     stance -> lift -> fwd -> plant -> stance
 *
 * 信号数值对齐：容器转发原始 evt，leg.json 用 signal_base=6
 * 使 LEG_* 与 RB_EVT_* 共享编号 6..9。
 *
 * 驱动方式：main 直接 mos_hsm_dispatch(&ao, &ao.hsm, &evt) 注入事件，
 * 不经过 AO 队列（COOP/PREEMPT 下行为一致）。
 * COOP / PREEMPT 双内核共用：编译期 -DMOS_KERNEL=MOS_KERNEL_COOP|MOS_KERNEL_PREEMPT。
 */
#include <stdio.h>
#include <string.h>

#include "mos.h"

#include "robot_ctx.h"
#include "robot.h"
#include "leg.h"

static robot_ctx_t s_ctx;
static mos_evt_t   s_queue[8];

static int s_fail;
static int s_tick;

#define CHECK(c_) do { if(!(c_)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c_); \
    s_fail = 1; \
} } while(0)

/* 信号/状态的可读名称，用于步态轨迹打印。 */
static const char *sig_name(mos_sig_t sig)
{
    switch(sig)
    {
        case RB_EVT_POWER_ON:    return "POWER_ON";
        case RB_EVT_WALK:        return "WALK";
        case RB_EVT_STOP:        return "STOP";
        case RB_EVT_ESTOP:       return "ESTOP";
        case RB_EVT_RESET:       return "RESET";
        case RB_EVT_LEG_LIFT:    return "LEG_LIFT";
        case RB_EVT_LEG_FWD:     return "LEG_FWD";
        case RB_EVT_LEG_PLANT:   return "LEG_PLANT";
        case RB_EVT_STEP_SETTLE: return "STEP_SETTLE";
        case RB_EVT_STEP_DONE:   return "STEP_DONE";
        case RB_EVT_MODE:        return "MODE";
        default:                 return "?";
    }
}

static const char *robot_state_name(uint8_t s)
{
    switch(s)
    {
        case RB_S_TOP:   return "TOP";
        case RB_S_OFF:   return "off";
        case RB_S_STAND: return "stand";
        case RB_S_WALK:  return "walk";
        case RB_S_WK_L:  return "wk_l";
        case RB_S_WK_R:  return "wk_r";
        case RB_S_ESTOP: return "estop";
        default:         return "?";
    }
}

static const char *leg_state_name(uint8_t s)
{
    switch(s)
    {
        case LEG_S_TOP:    return "TOP";
        case LEG_S_STANCE: return "stance";
        case LEG_S_LIFT:   return "lift";
        case LEG_S_FWD:    return "fwd";
        case LEG_S_PLANT:  return "plant";
        default:           return "?";
    }
}

/* 直接向容器 AO 主 HSM 派发一个事件并打印一行步态轨迹。 */
static void drive(mos_sig_t sig)
{
    mos_evt_t evt;

    evt.sig = sig;
    evt.src = MOS_AO_ISR;          /* 外部注入：等同于 ISR/上位机来源 */
    evt.dst = s_ctx.ao.prio;
    evt.arg = 0u;
    evt.ptr = NULL;

    mos_hsm_dispatch(&s_ctx.ao, &s_ctx.ao.hsm, &evt);
    s_tick++;

    printf("t=%02d sig=%-11s robot=%-5s legL=%-6s legR=%-6s "
           "pos_l=%d pos_r=%d steps=%d/%d\n",
           s_tick, sig_name(sig),
           robot_state_name(mos_ao_state(&s_ctx.ao)),
           leg_state_name(mos_hsm_state(&s_ctx.leg_l)),
           leg_state_name(mos_hsm_state(&s_ctx.leg_r)),
           s_ctx.pos_l, s_ctx.pos_r, s_ctx.steps_l, s_ctx.steps_r);
}

/* 喂一步完整步态：抬腿 -> 前摆 -> 落腿 -> 稳定 -> 换腿。
 * active 为当前应动作的腿 ('L'/'R')。 */
static void feed_step(char active)
{
    uint8_t      expected_phase = (active == 'L') ? RB_S_WK_L : RB_S_WK_R;
    mos_hsm_t   *active_leg = (active == 'L') ? &s_ctx.leg_l : &s_ctx.leg_r;
    mos_hsm_t   *idle_leg   = (active == 'L') ? &s_ctx.leg_r : &s_ctx.leg_l;
    uint8_t      idle_before;

    CHECK(mos_ao_state(&s_ctx.ao) == expected_phase);
    idle_before = mos_hsm_state(idle_leg);

    drive(RB_EVT_LEG_LIFT);
    CHECK(mos_hsm_state(active_leg) == LEG_S_LIFT);
    CHECK(mos_hsm_state(idle_leg) == idle_before); /* 另一条腿不受影响 */

    drive(RB_EVT_LEG_FWD);
    CHECK(mos_hsm_state(active_leg) == LEG_S_FWD);
    CHECK(mos_hsm_state(idle_leg) == idle_before);

    drive(RB_EVT_LEG_PLANT);
    CHECK(mos_hsm_state(active_leg) == LEG_S_PLANT);
    CHECK(mos_hsm_state(idle_leg) == idle_before);

    drive(RB_EVT_STEP_SETTLE);
    CHECK(mos_hsm_state(active_leg) == LEG_S_STANCE);
    CHECK(mos_hsm_state(idle_leg) == idle_before);

    drive(RB_EVT_STEP_DONE); /* 相位切换交给下一步校验 */
}

int main(void)
{
    int i;

    memset(&s_ctx, 0, sizeof(s_ctx));
    s_fail = 0;
    s_tick = 0;

    CHECK(mos_init());
    CHECK(robot_sm_bind(&s_ctx.ao, s_queue, 8u, &s_ctx, 1u));
    /* 双腿注册为容器 AO 的正交组件：mos_start 在主 HSM 之后按注册顺序自动启动。 */
    CHECK(mos_ao_comp_init(&s_ctx.ao, &s_ctx.leg_l, g_leg_states,
                           (uint8_t)LEG_S_COUNT, (uint8_t)LEG_S_STANCE));
    CHECK(mos_ao_comp_init(&s_ctx.ao, &s_ctx.leg_r, g_leg_states,
                           (uint8_t)LEG_S_COUNT, (uint8_t)LEG_S_STANCE));
    CHECK(mos_ao_comp_count(&s_ctx.ao) == 2u);
    CHECK(mos_start());
    CHECK(mos_ao_state(&s_ctx.ao) == RB_S_OFF);
    /* 组件已随容器自动启动：ENTRY/INIT 链完成，落在支撑相。 */
    CHECK(mos_hsm_state(&s_ctx.leg_l) == LEG_S_STANCE);
    CHECK(mos_hsm_state(&s_ctx.leg_r) == LEG_S_STANCE);

    /* off 状态腿指令无人转发，组件不动。 */
    drive(RB_EVT_LEG_LIFT);
    CHECK(mos_hsm_state(&s_ctx.leg_l) == LEG_S_STANCE);

    /* 上电 -> 站立 -> 行走：walk ENTRY 启动双腿，INIT 下钻到 wk_l。 */
    drive(RB_EVT_POWER_ON);
    CHECK(mos_ao_state(&s_ctx.ao) == RB_S_STAND);
    drive(RB_EVT_WALK);
    CHECK(mos_ao_state(&s_ctx.ao) == RB_S_WK_L);
    CHECK(mos_hsm_state(&s_ctx.leg_l) == LEG_S_STANCE);
    CHECK(mos_hsm_state(&s_ctx.leg_r) == LEG_S_STANCE);

    /* 4 个步态周期：相位 wk_l/wk_r 交替，双腿轮流迈步。 */
    for(i = 0; i < 4; i++)
    {
        feed_step((i % 2 == 0) ? 'L' : 'R');
        /* STEP_DONE 后相位应已换到另一条腿。 */
        CHECK(mos_ao_state(&s_ctx.ao) ==
              ((i % 2 == 0) ? RB_S_WK_R : RB_S_WK_L));
    }
    CHECK(s_ctx.steps_l == 2);
    CHECK(s_ctx.steps_r == 2);
    CHECK(s_ctx.pos_l == 2);
    CHECK(s_ctx.pos_r == 2);

    /* 抬左腿到半空再急停：模式同步约定让腿收回支撑相。
     * 结果断言：不关心实现路径，只断言急停后双腿都回到 stance。 */
    drive(RB_EVT_LEG_LIFT);
    CHECK(mos_hsm_state(&s_ctx.leg_l) == LEG_S_LIFT);
    drive(RB_EVT_ESTOP);
    CHECK(mos_ao_state(&s_ctx.ao) == RB_S_ESTOP);
    CHECK(mos_hsm_state(&s_ctx.leg_l) == LEG_S_STANCE);
    CHECK(mos_hsm_state(&s_ctx.leg_r) == LEG_S_STANCE);

    /* estop 中腿指令被容器忽略：无扇出、无模式变化，双腿保持支撑相。 */
    drive(RB_EVT_LEG_FWD);
    CHECK(mos_hsm_state(&s_ctx.leg_l) == LEG_S_STANCE);
    CHECK(mos_hsm_state(&s_ctx.leg_r) == LEG_S_STANCE);
    CHECK(s_ctx.pos_l == 2);
    CHECK(s_ctx.pos_r == 2);

    /* 复位 -> off -> 重新上电 -> 再次行走（组件保持已启动）。 */
    drive(RB_EVT_RESET);
    CHECK(mos_ao_state(&s_ctx.ao) == RB_S_OFF);
    drive(RB_EVT_POWER_ON);
    CHECK(mos_ao_state(&s_ctx.ao) == RB_S_STAND);
    drive(RB_EVT_WALK);
    CHECK(mos_ao_state(&s_ctx.ao) == RB_S_WK_L);

    /* 再走两步确认复位后步态恢复。 */
    feed_step('L');
    CHECK(mos_ao_state(&s_ctx.ao) == RB_S_WK_R);
    feed_step('R');
    CHECK(mos_ao_state(&s_ctx.ao) == RB_S_WK_L);
    CHECK(s_ctx.steps_l == 3);
    CHECK(s_ctx.steps_r == 3);

    /* 停止行走 -> stand -> STOP 的父态冒泡路径已验证；再 POWER_OFF 语义为
     * ESTOP 回 off 已由上文覆盖，这里验证 STOP 后组件不再收事件。 */
    drive(RB_EVT_STOP);
    CHECK(mos_ao_state(&s_ctx.ao) == RB_S_STAND);
    drive(RB_EVT_LEG_LIFT);
    CHECK(mos_hsm_state(&s_ctx.leg_l) == LEG_S_STANCE);

    /* 空闲时无派发上下文。 */
    CHECK(mos_current_hsm() == NULL);

    if(s_fail)
    {
        puts("walkbot FAIL");
        return 1;
    }
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    puts("walkbot PASS (MOS_KERNEL_PREEMPT)");
#else
    puts("walkbot PASS (MOS_KERNEL_COOP)");
#endif
    return 0;
}
