/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_button.h"

#if MOS_COMMON_ENABLE_BUTTON

#include <stddef.h>

enum
{
    ST_IDLE = 0u,
    ST_DEB_DOWN,
    ST_DOWN,
    ST_DEB_UP,
    ST_WAIT_DBL
};

static int32_t priv_dt(uint32_t now, uint32_t then)
{
    return (int32_t)(now - then);
}

bool mos_button_init(mos_button_t *btn, const mos_btn_cfg_t *cfg)
{
    if((btn == NULL) || (cfg == NULL))
    {
        return false;
    }
    if((cfg->repeat_ms != 0u) && (cfg->long_ms == 0u))
    {
        return false;
    }
    btn->cfg = *cfg;
    btn->state = ST_IDLE;
    btn->stable_down = 0u;
    btn->raw_down = 0u;
    btn->long_sent = 0u;
    btn->wait_double = 0u;
    btn->t_edge = 0u;
    btn->t_long = 0u;
    btn->t_repeat = 0u;
    btn->t_double = 0u;
    return true;
}

mos_btn_evt_t mos_button_feed(mos_button_t *btn, uint32_t now_ms, bool raw_down)
{
    uint8_t raw = raw_down ? 1u : 0u;

    if(btn == NULL)
    {
        return MOS_BTN_NONE;
    }

    if(raw != btn->raw_down)
    {
        btn->raw_down = raw;
        btn->t_edge = now_ms;
        if(raw != 0u)
        {
            if(btn->state == ST_WAIT_DBL &&
               (priv_dt(now_ms, btn->t_double) >= (int32_t)btn->cfg.double_ms))
            {
                btn->wait_double = 0u;
            }
            if(btn->state == ST_IDLE || btn->state == ST_WAIT_DBL)
            {
                btn->state = ST_DEB_DOWN;
            }
            else if(btn->state == ST_DEB_UP)
            {
                btn->state = ST_DOWN; /* 抬起消抖中又按下：回到按下 */
            }
        }
        else
        {
            if(btn->state == ST_DOWN)
            {
                btn->state = ST_DEB_UP;
            }
            else if(btn->state == ST_DEB_DOWN)
            {
                btn->state = (btn->wait_double != 0u) ? ST_WAIT_DBL : ST_IDLE;
            }
        }
    }

    switch(btn->state)
    {
    case ST_DEB_DOWN:
        if((btn->cfg.debounce_ms == 0u) ||
           (priv_dt(now_ms, btn->t_edge) >= (int32_t)btn->cfg.debounce_ms))
        {
            if(btn->raw_down != 0u)
            {
                uint8_t was_wait = btn->wait_double;
                btn->stable_down = 1u;
                btn->state = ST_DOWN;
                btn->long_sent = 0u;
                btn->t_long = now_ms;
                btn->t_repeat = now_ms;
                btn->wait_double = 0u;
                btn->double_sent = 0u;
                if((was_wait != 0u) && (btn->cfg.double_ms != 0u) &&
                   (priv_dt(now_ms, btn->t_double) < (int32_t)btn->cfg.double_ms))
                {
                    btn->double_sent = 1u;
                    return MOS_BTN_DOUBLE;
                }
                return MOS_BTN_PRESS;
            }
            btn->state = (btn->wait_double != 0u) ? ST_WAIT_DBL : ST_IDLE;
        }
        break;

    case ST_DOWN:
        if((btn->cfg.long_ms != 0u) && (btn->long_sent == 0u) &&
           (priv_dt(now_ms, btn->t_long) >= (int32_t)btn->cfg.long_ms))
        {
            btn->long_sent = 1u;
            btn->t_repeat = now_ms;
            return MOS_BTN_LONG;
        }
        if((btn->long_sent != 0u) && (btn->cfg.repeat_ms != 0u) &&
           (priv_dt(now_ms, btn->t_repeat) >= (int32_t)btn->cfg.repeat_ms))
        {
            btn->t_repeat = now_ms;
            return MOS_BTN_REPEAT;
        }
        break;

    case ST_DEB_UP:
        if((btn->cfg.debounce_ms == 0u) ||
           (priv_dt(now_ms, btn->t_edge) >= (int32_t)btn->cfg.debounce_ms))
        {
            if(btn->raw_down == 0u)
            {
                uint8_t long_sent = btn->long_sent;
                uint8_t double_sent = btn->double_sent;
                btn->stable_down = 0u;
                btn->double_sent = 0u;
                btn->state = ST_IDLE;
                if((long_sent != 0u) || (double_sent != 0u))
                {
                    return MOS_BTN_RELEASE;
                }
                if(btn->cfg.double_ms != 0u)
                {
                    btn->wait_double = 1u;
                    btn->t_double = now_ms;
                    btn->state = ST_WAIT_DBL;
                    return MOS_BTN_RELEASE;
                }
                return MOS_BTN_SHORT;
            }
            btn->state = ST_DOWN;
        }
        break;

    case ST_WAIT_DBL:
        if(priv_dt(now_ms, btn->t_double) >= (int32_t)btn->cfg.double_ms)
        {
            btn->wait_double = 0u;
            btn->state = ST_IDLE;
            return MOS_BTN_SHORT;
        }
        break;

    default:
        break;
    }
    return MOS_BTN_NONE;
}

#else

typedef int mos_button_unused_t;

#endif /* MOS_COMMON_ENABLE_BUTTON */
