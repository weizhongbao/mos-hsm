/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_session.h"

#if MOS_COMMON_ENABLE_SESSION

#include <stddef.h>
#include <limits.h>

static void priv_set_failed(mos_session_t *s, mos_sess_action_t *act)
{
    s->state = MOS_SESS_FAILED;
    s->tries_left = 0u;
    if(act != NULL)
    {
        *act = MOS_SESS_ACT_FAILED;
    }
}

static bool priv_cfg_ok(const mos_sess_cfg_t *cfg)
{
    if((cfg == NULL) || (cfg->timeout_ms == 0u) || (cfg->max_tries == 0u) ||
       (cfg->backoff_mul == 0u) || (cfg->cap_ms < cfg->timeout_ms) ||
       (cfg->cap_ms > (uint32_t)INT32_MAX) ||
       (cfg->timeout_ms > (uint32_t)INT32_MAX))
    {
        return false;
    }
    return true;
}

static void priv_bump_wait(mos_session_t *s)
{
    uint32_t next;
    if(s->cfg.backoff_mul <= 1u)
    {
        s->wait_ms = s->cfg.timeout_ms;
        return;
    }
    if(s->wait_ms > s->cfg.cap_ms / s->cfg.backoff_mul)
    {
        next = s->cfg.cap_ms;
    }
    else
    {
        next = s->wait_ms * s->cfg.backoff_mul;
        if(next > s->cfg.cap_ms)
        {
            next = s->cfg.cap_ms;
        }
    }
    s->wait_ms = next;
}

bool mos_session_init(mos_session_t *s, const mos_sess_cfg_t *cfg)
{
    if((s == NULL) || !priv_cfg_ok(cfg))
    {
        return false;
    }
    s->cfg = *cfg;
    s->state = MOS_SESS_IDLE;
    s->tries_left = 0u;
    s->wait_ms = cfg->timeout_ms;
    s->corr = 0u;
    s->use_corr = 0u;
    return true;
}

static bool priv_start(mos_session_t *s, uint8_t use_corr, uint16_t corr,
                       mos_sess_action_t *act, uint32_t *wait_ms)
{
    if((s == NULL) || (act == NULL) || (wait_ms == NULL))
    {
        return false;
    }
    if(s->state == MOS_SESS_WAIT)
    {
        return false;
    }
    s->state = MOS_SESS_WAIT;
    s->tries_left = s->cfg.max_tries;
    s->wait_ms = s->cfg.timeout_ms;
    s->use_corr = use_corr;
    s->corr = corr;
    s->tries_left--;
    *act = MOS_SESS_ACT_SEND;
    *wait_ms = s->wait_ms;
    return true;
}

bool mos_session_start(mos_session_t *s, mos_sess_action_t *act, uint32_t *wait_ms)
{
    return priv_start(s, 0u, 0u, act, wait_ms);
}

bool mos_session_start_corr(mos_session_t *s, uint16_t corr,
                            mos_sess_action_t *act, uint32_t *wait_ms)
{
    return priv_start(s, 1u, corr, act, wait_ms);
}

bool mos_session_on_response(mos_session_t *s, uint16_t corr,
                             mos_sess_action_t *act)
{
    if((s == NULL) || (act == NULL))
    {
        return false;
    }
    *act = MOS_SESS_ACT_NONE;
    if(s->state != MOS_SESS_WAIT)
    {
        return false;
    }
    if((s->use_corr != 0u) && (corr != s->corr))
    {
        return true; /* 仍在等，忽略错包 */
    }
    s->state = MOS_SESS_DONE;
    s->tries_left = 0u;
    *act = MOS_SESS_ACT_DONE;
    return true;
}

bool mos_session_on_timeout(mos_session_t *s, mos_sess_action_t *act,
                            uint32_t *wait_ms)
{
    if((s == NULL) || (act == NULL) || (wait_ms == NULL))
    {
        return false;
    }
    if(s->state != MOS_SESS_WAIT)
    {
        return false;
    }
    if(s->tries_left == 0u)
    {
        priv_set_failed(s, act);
        return true;
    }
    s->tries_left--;
    priv_bump_wait(s);
    *act = MOS_SESS_ACT_SEND;
    *wait_ms = s->wait_ms;
    return true;
}

bool mos_session_cancel(mos_session_t *s, mos_sess_action_t *act)
{
    if((s == NULL) || (act == NULL))
    {
        return false;
    }
    if(s->state == MOS_SESS_WAIT)
    {
        priv_set_failed(s, act);
    }
    else
    {
        *act = MOS_SESS_ACT_NONE;
    }
    return true;
}

mos_sess_state_t mos_session_state(const mos_session_t *s)
{
    return (s != NULL) ? s->state : MOS_SESS_IDLE;
}

#else

typedef int mos_session_unused_t;

#endif /* MOS_COMMON_ENABLE_SESSION */
