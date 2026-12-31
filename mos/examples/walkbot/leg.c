/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "leg.h"

/* USER CODE BEGIN includes */
#include "robot_ctx.h"
/* USER CODE END includes */

/* USER CODE BEGIN ctx */
/* USER CODE END ctx */

/* USER CODE BEGIN helpers */
/* USER CODE END helpers */

static mos_evt_rc_t leg_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", LEG_S_TOP);
            /* USER CODE BEGIN TOP_entry */
                                    /* USER CODE END TOP_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", LEG_S_TOP);
            /* USER CODE BEGIN TOP_exit */
                                    /* USER CODE END TOP_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", LEG_S_TOP);
            MOS_TRAN(ao, LEG_S_STANCE);
        }

        /* USER CODE BEGIN TOP_user */
                        /* USER CODE END TOP_user */

        default:
            MOSSM_TRACE("ignored", LEG_S_TOP);
            return MOS_EVT_IGNORED;
    }
}

static mos_evt_rc_t leg_stance(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", LEG_S_STANCE);
            /* USER CODE BEGIN STANCE_entry */
                                    /* USER CODE END STANCE_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", LEG_S_STANCE);
            /* USER CODE BEGIN STANCE_exit */
                                    /* USER CODE END STANCE_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", LEG_S_STANCE);
            return MOS_EVT_OK;
        }

        case LEG_EVT_LEG_LIFT:
        {
            if(mos_current_hsm() == ctx->swing)
            {
                MOSSM_TRACE("handled", LEG_S_STANCE);
                MOSSM_TRACE("tran", LEG_S_STANCE);
                MOS_TRAN(ao, LEG_S_LIFT);
            }
            MOSSM_TRACE("super", LEG_S_STANCE);
            return MOS_EVT_SUPER;
        }

        /* USER CODE BEGIN STANCE_user */
        case LEG_EVT_MODE:
            /* 已在支撑相：模式变化无需动作，显式消费避免无谓冒泡。 */
            MOSSM_TRACE("handled", LEG_S_STANCE);
            return MOS_EVT_OK;
                /* USER CODE END STANCE_user */

        default:
            MOSSM_TRACE("super", LEG_S_STANCE);
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t leg_lift(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", LEG_S_LIFT);
            /* USER CODE BEGIN LIFT_entry */
                                    /* USER CODE END LIFT_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", LEG_S_LIFT);
            /* USER CODE BEGIN LIFT_exit */
                                    /* USER CODE END LIFT_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", LEG_S_LIFT);
            return MOS_EVT_OK;
        }

        case LEG_EVT_LEG_FWD:
        {
            if(mos_current_hsm() == ctx->swing)
            {
                MOSSM_TRACE("handled", LEG_S_LIFT);
                if(mos_current_hsm() == &ctx->leg_l){ctx->pos_l++;}else{ctx->pos_r++;}
                MOSSM_TRACE("tran", LEG_S_LIFT);
                MOS_TRAN(ao, LEG_S_FWD);
            }
            MOSSM_TRACE("super", LEG_S_LIFT);
            return MOS_EVT_SUPER;
        }

        /* USER CODE BEGIN LIFT_user */
        case LEG_EVT_MODE:
            /* 模式同步约定：腿对任何模式变化的策略都是回支撑相，
             * 不看 swing 守卫——模式变化对双腿一视同仁。 */
            MOSSM_TRACE("handled", LEG_S_LIFT);
            MOSSM_TRACE("tran", LEG_S_LIFT);
            MOS_TRAN(ao, LEG_S_STANCE);
                /* USER CODE END LIFT_user */

        default:
            MOSSM_TRACE("super", LEG_S_LIFT);
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t leg_fwd(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", LEG_S_FWD);
            /* USER CODE BEGIN FWD_entry */
                                    /* USER CODE END FWD_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", LEG_S_FWD);
            /* USER CODE BEGIN FWD_exit */
                                    /* USER CODE END FWD_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", LEG_S_FWD);
            return MOS_EVT_OK;
        }

        case LEG_EVT_LEG_PLANT:
        {
            if(mos_current_hsm() == ctx->swing)
            {
                MOSSM_TRACE("handled", LEG_S_FWD);
                MOSSM_TRACE("tran", LEG_S_FWD);
                MOS_TRAN(ao, LEG_S_PLANT);
            }
            MOSSM_TRACE("super", LEG_S_FWD);
            return MOS_EVT_SUPER;
        }

        /* USER CODE BEGIN FWD_user */
        case LEG_EVT_MODE:
            MOSSM_TRACE("handled", LEG_S_FWD);
            MOSSM_TRACE("tran", LEG_S_FWD);
            MOS_TRAN(ao, LEG_S_STANCE);
                /* USER CODE END FWD_user */

        default:
            MOSSM_TRACE("super", LEG_S_FWD);
            return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t leg_plant(mos_ao_t *ao, const mos_evt_t *evt)
{
    robot_ctx_t *ctx = (robot_ctx_t *)ao->user;
    (void)ctx;
    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
        {
            MOSSM_TRACE("entry", LEG_S_PLANT);
            /* USER CODE BEGIN PLANT_entry */
                                    /* USER CODE END PLANT_entry */
            return MOS_EVT_OK;
        }

        case MOS_SIG_EXIT:
        {
            MOSSM_TRACE("exit", LEG_S_PLANT);
            /* USER CODE BEGIN PLANT_exit */
                                    /* USER CODE END PLANT_exit */
            return MOS_EVT_OK;
        }

        case MOS_SIG_INIT:
        {
            MOSSM_TRACE("init", LEG_S_PLANT);
            return MOS_EVT_OK;
        }

        case LEG_EVT_STEP_SETTLE:
        {
            if(mos_current_hsm() == ctx->swing)
            {
                MOSSM_TRACE("handled", LEG_S_PLANT);
                if(mos_current_hsm() == &ctx->leg_l){ctx->steps_l++;}else{ctx->steps_r++;}
                MOSSM_TRACE("tran", LEG_S_PLANT);
                MOS_TRAN(ao, LEG_S_STANCE);
            }
            MOSSM_TRACE("super", LEG_S_PLANT);
            return MOS_EVT_SUPER;
        }

        /* USER CODE BEGIN PLANT_user */
        case LEG_EVT_MODE:
            MOSSM_TRACE("handled", LEG_S_PLANT);
            MOSSM_TRACE("tran", LEG_S_PLANT);
            MOS_TRAN(ao, LEG_S_STANCE);
                /* USER CODE END PLANT_user */

        default:
            MOSSM_TRACE("super", LEG_S_PLANT);
            return MOS_EVT_SUPER;
    }
}

const mos_state_t g_leg_states[LEG_S_COUNT] = {
    [LEG_S_TOP] = MOS_STATE(MOS_HSM_ROOT_PARENT, leg_top),
    [LEG_S_STANCE] = MOS_STATE(LEG_S_TOP, leg_stance),
    [LEG_S_LIFT] = MOS_STATE(LEG_S_TOP, leg_lift),
    [LEG_S_FWD] = MOS_STATE(LEG_S_TOP, leg_fwd),
    [LEG_S_PLANT] = MOS_STATE(LEG_S_TOP, leg_plant),
};

/* USER CODE BEGIN tail */
/* USER CODE END tail */
