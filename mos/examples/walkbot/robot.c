/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "robot.h"

/* USER CODE BEGIN includes */
#include "robot_ctx.h"
/* USER CODE END includes */

/* USER CODE BEGIN ctx */
/* USER CODE END ctx */

/* USER CODE BEGIN helpers */
/* 腿指令扇出：摆动相把腿命令广播到全部已注册腿组件，
 * 各腿迁移上的 swing 守卫（ctx->swing）决定本实例是否响应。
 * wk_l/wk_r 共用此助手，保持两条腿扇出逻辑唯一。 */
static void legs_fanout(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_ao_comp_dispatch(ao, evt);
}
/* USER CODE END helpers */

static mos_evt_rc_t robot_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", RB_S_TOP);
            /* USER CODE BEGIN TOP_entry */
                                                /* USER CODE END TOP_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", RB_S_TOP);
            /* USER CODE BEGIN TOP_exit */
                                                /* USER CODE END TOP_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", RB_S_TOP);
            MOS_TRAN(ao, RB_S_OFF);
        }

        case RB_EVT_ESTOP:
        {
            MOSSM_TRACE("handled", RB_S_TOP);
            MOSSM_TRACE("tran", RB_S_TOP);
            MOS_TRAN(ao, RB_S_ESTOP);
        }

        /* USER CODE BEGIN TOP_user */
                                /* USER CODE END TOP_user */

        default:
            MOSSM_TRACE("ignored", RB_S_TOP);
            return MOS_EVT_IGNORED;
    }
}

static mos_evt_rc_t robot_off(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", RB_S_OFF);
            /* USER CODE BEGIN OFF_entry */
                                                /* USER CODE END OFF_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", RB_S_OFF);
            /* USER CODE BEGIN OFF_exit */
                                                /* USER CODE END OFF_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", RB_S_OFF);
            return MOS_EVT_OK;
        }

        case RB_EVT_POWER_ON:
        {
            MOSSM_TRACE("handled", RB_S_OFF);
            MOSSM_TRACE("tran", RB_S_OFF);
            MOS_TRAN(ao, RB_S_STAND);
        }

        /* USER CODE BEGIN OFF_user */
                                /* USER CODE END OFF_user */

        default:
            MOSSM_TRACE("super", RB_S_OFF);
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t robot_stand(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", RB_S_STAND);
            /* USER CODE BEGIN STAND_entry */
                                                /* USER CODE END STAND_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", RB_S_STAND);
            /* USER CODE BEGIN STAND_exit */
                                                /* USER CODE END STAND_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", RB_S_STAND);
            return MOS_EVT_OK;
        }

        case RB_EVT_WALK:
        {
            MOSSM_TRACE("handled", RB_S_STAND);
            MOSSM_TRACE("tran", RB_S_STAND);
            MOS_TRAN(ao, RB_S_WALK);
        }

        /* USER CODE BEGIN STAND_user */
                                /* USER CODE END STAND_user */

        default:
            MOSSM_TRACE("super", RB_S_STAND);
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t robot_walk(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", RB_S_WALK);
            /* USER CODE BEGIN WALK_entry */
            /* 腿组件由 mos_ao_comp_init() 注册进 ao->comps，mos_start() 已自动启动，
             * 此处无需手工 mos_hsm_start。 */
                                                /* USER CODE END WALK_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", RB_S_WALK);
            /* USER CODE BEGIN WALK_exit */
                                                /* USER CODE END WALK_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", RB_S_WALK);
            MOS_TRAN(ao, RB_S_WK_L);
        }

        case RB_EVT_STOP:
        {
            MOSSM_TRACE("handled", RB_S_WALK);
            MOSSM_TRACE("tran", RB_S_WALK);
            MOS_TRAN(ao, RB_S_STAND);
        }

        /* USER CODE BEGIN WALK_user */
                                /* USER CODE END WALK_user */

        default:
            MOSSM_TRACE("super", RB_S_WALK);
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t robot_wk_l(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", RB_S_WK_L);
            /* USER CODE BEGIN WK_L_entry */
            /* 左腿摆动相：扇出事件时只有左腿的迁移守卫通过。 */
            ctx->swing = &ctx->leg_l;
                                                /* USER CODE END WK_L_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", RB_S_WK_L);
            /* USER CODE BEGIN WK_L_exit */
                                                /* USER CODE END WK_L_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", RB_S_WK_L);
            return MOS_EVT_OK;
        }

        case RB_EVT_STEP_DONE:
        {
            MOSSM_TRACE("handled", RB_S_WK_L);
            MOSSM_TRACE("tran", RB_S_WK_L);
            MOS_TRAN(ao, RB_S_WK_R);
        }

        /* USER CODE BEGIN WK_L_user */
        /* 左腿摆动相：腿指令扇出到全部组件，右腿因 swing 守卫不通过而保持当前状态。 */
        case RB_EVT_LEG_LIFT:
        case RB_EVT_LEG_FWD:
        case RB_EVT_LEG_PLANT:
        case RB_EVT_STEP_SETTLE:
        {
            legs_fanout(ao, evt);
            return MOS_EVT_OK;
        }
                                /* USER CODE END WK_L_user */

        default:
            MOSSM_TRACE("super", RB_S_WK_L);
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t robot_wk_r(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", RB_S_WK_R);
            /* USER CODE BEGIN WK_R_entry */
            /* 右腿摆动相：扇出事件时只有右腿的迁移守卫通过。 */
            ctx->swing = &ctx->leg_r;
                                                /* USER CODE END WK_R_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", RB_S_WK_R);
            /* USER CODE BEGIN WK_R_exit */
                                                /* USER CODE END WK_R_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", RB_S_WK_R);
            return MOS_EVT_OK;
        }

        case RB_EVT_STEP_DONE:
        {
            MOSSM_TRACE("handled", RB_S_WK_R);
            MOSSM_TRACE("tran", RB_S_WK_R);
            MOS_TRAN(ao, RB_S_WK_L);
        }

        /* USER CODE BEGIN WK_R_user */
        /* 右腿摆动相：腿指令扇出到全部组件，左腿因 swing 守卫不通过而保持当前状态。 */
        case RB_EVT_LEG_LIFT:
        case RB_EVT_LEG_FWD:
        case RB_EVT_LEG_PLANT:
        case RB_EVT_STEP_SETTLE:
        {
            legs_fanout(ao, evt);
            return MOS_EVT_OK;
        }
                                /* USER CODE END WK_R_user */

        default:
            MOSSM_TRACE("super", RB_S_WK_R);
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t robot_estop(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", RB_S_ESTOP);
            /* USER CODE BEGIN ESTOP_entry */
            /* 模式同步约定：急停是全局模式切换，在 ENTRY 扇出通知；
             * 腿组件自行决定响应（迁移守卫不适用——模式变化对双腿一视同仁）。 */
            {
                mos_evt_t mode = { 0 };
                mode.sig = RB_EVT_MODE;
                mode.src = ao->prio;
                mode.dst = ao->prio;
                mode.arg = RB_S_ESTOP;
                mos_ao_comp_dispatch(ao, &mode);
            }
                                                /* USER CODE END ESTOP_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", RB_S_ESTOP);
            /* USER CODE BEGIN ESTOP_exit */
                                                /* USER CODE END ESTOP_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", RB_S_ESTOP);
            return MOS_EVT_OK;
        }

        case RB_EVT_RESET:
        {
            MOSSM_TRACE("handled", RB_S_ESTOP);
            MOSSM_TRACE("tran", RB_S_ESTOP);
            MOS_TRAN(ao, RB_S_OFF);
        }

        /* USER CODE BEGIN ESTOP_user */
                                /* USER CODE END ESTOP_user */

        default:
            MOSSM_TRACE("super", RB_S_ESTOP);
            return MOS_EVT_SUPER;
    }
}

const mos_state_t g_robot_states[RB_S_COUNT] = {
    [RB_S_TOP] = MOS_STATE(MOS_HSM_ROOT_PARENT, robot_top),
    [RB_S_OFF] = MOS_STATE(RB_S_TOP, robot_off),
    [RB_S_STAND] = MOS_STATE(RB_S_TOP, robot_stand),
    [RB_S_WALK] = MOS_STATE(RB_S_TOP, robot_walk),
    [RB_S_WK_L] = MOS_STATE(RB_S_WALK, robot_wk_l),
    [RB_S_WK_R] = MOS_STATE(RB_S_WALK, robot_wk_r),
    [RB_S_ESTOP] = MOS_STATE(RB_S_TOP, robot_estop),
};

/* USER CODE BEGIN tail */
/* USER CODE END tail */
