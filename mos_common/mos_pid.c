/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_pid.h"

#if MOS_COMMON_ENABLE_PID

#include <stddef.h>

static int32_t priv_integral_limit(const mos_pid_t *pid)
{
    int64_t limit;

    if(pid->integral_limit > 0)
    {
        return pid->integral_limit;
    }
    limit = (((int64_t)pid->out_max - (int64_t)pid->out_min) * 2) / 5;
    if(limit < 1)
    {
        limit = 1;
    }
    return (int32_t)limit;
}

bool mos_pid_init(mos_pid_t *pid, int32_t kp_milli, int32_t ki_milli,
                  int32_t kd_milli, int32_t out_min, int32_t out_max)
{
    if((pid == NULL) || (out_min > out_max))
    {
        return false;
    }
    pid->kp_milli = kp_milli;
    pid->ki_milli = ki_milli;
    pid->kd_milli = kd_milli;
    pid->out_min = out_min;
    pid->out_max = out_max;
    pid->integral_limit = 0;
    pid->integral_rem = 0;
    mos_pid_reset(pid);
    return true;
}

void mos_pid_reset(mos_pid_t *pid)
{
    if(pid == NULL)
    {
        return;
    }
    pid->integral = 0;
    pid->integral_rem = 0;
    pid->prev_error = 0;
    pid->first_run = 1u;
}

void mos_pid_set_gains(mos_pid_t *pid, int32_t kp_milli, int32_t ki_milli,
                       int32_t kd_milli)
{
    if(pid == NULL)
    {
        return;
    }
    pid->kp_milli = kp_milli;
    pid->ki_milli = ki_milli;
    pid->kd_milli = kd_milli;
}

void mos_pid_set_limits(mos_pid_t *pid, int32_t out_min, int32_t out_max)
{
    if((pid == NULL) || (out_min > out_max))
    {
        return;
    }
    pid->out_min = out_min;
    pid->out_max = out_max;
}

void mos_pid_set_integral_limit(mos_pid_t *pid, int32_t limit)
{
    int32_t effective_limit;

    if((pid == NULL) || (limit < 0))
    {
        return;
    }
    pid->integral_limit = limit;
    effective_limit = priv_integral_limit(pid);
    if(pid->integral > effective_limit)
    {
        pid->integral = effective_limit;
    }
    if(pid->integral < -effective_limit)
    {
        pid->integral = -effective_limit;
    }
}

static int64_t priv_add_sat_i64(int64_t a, int64_t b)
{
    if((b > 0) && (a > (INT64_MAX - b)))
    {
        return INT64_MAX;
    }
    if((b < 0) && (a < (INT64_MIN - b)))
    {
        return INT64_MIN;
    }
    return a + b;
}

static int64_t priv_mul_sat_i64(int64_t a, int64_t b)
{
    if((a == 0) || (b == 0))
    {
        return 0;
    }
    if(a > 0)
    {
        if(b > 0)
        {
            return (a > (INT64_MAX / b)) ? INT64_MAX : (a * b);
        }
        return (b < (INT64_MIN / a)) ? INT64_MIN : (a * b);
    }
    if(b > 0)
    {
        return (a < (INT64_MIN / b)) ? INT64_MIN : (a * b);
    }
    return (a < (INT64_MAX / b)) ? INT64_MAX : (a * b);
}

int32_t mos_pid_update(mos_pid_t *pid, int32_t setpoint, int32_t measurement,
                       int32_t dt_ms)
{
    int64_t error;
    int64_t p_term;
    int64_t d_term;
    int64_t out64;
    int64_t integ_limit;
    int32_t integral_before;
    int32_t integral_rem_before;
    int64_t delta_acc;
    int64_t acc;
    int64_t q;
    int64_t new_integral;
    int32_t new_rem;

    if(pid == NULL)
    {
        return 0;
    }
    if(dt_ms <= 0)
    {
        dt_ms = 1;
    }

    error = (int64_t)setpoint - (int64_t)measurement;
    integ_limit = (int64_t)priv_integral_limit(pid);

    integral_before = pid->integral;
    integral_rem_before = pid->integral_rem;
    delta_acc = priv_mul_sat_i64(
        priv_mul_sat_i64((int64_t)pid->ki_milli, error), (int64_t)dt_ms);
    acc = priv_add_sat_i64(delta_acc, (int64_t)pid->integral_rem);
    q = acc / 1000000LL;
    new_rem = (int32_t)(acc - q * 1000000LL);
    new_integral = priv_add_sat_i64((int64_t)pid->integral, q);
    if(new_integral > integ_limit)
    {
        new_integral = integ_limit;
    }
    if(new_integral < -integ_limit)
    {
        new_integral = -integ_limit;
    }

    if(pid->first_run != 0u)
    {
        d_term = 0;
        pid->first_run = 0u;
    }
    else
    {
        int64_t d_err = error - (int64_t)pid->prev_error;
        int64_t rate = priv_mul_sat_i64(d_err, 1000LL) / (int64_t)dt_ms;
        d_term = priv_mul_sat_i64(rate, (int64_t)pid->kd_milli) / 1000LL;
    }
    pid->prev_error = (error > (int64_t)INT32_MAX)
                          ? INT32_MAX
                          : ((error < (int64_t)INT32_MIN) ? INT32_MIN
                                                         : (int32_t)error);

    p_term = priv_mul_sat_i64((int64_t)pid->kp_milli, error) / 1000LL;
    out64 = priv_add_sat_i64(priv_add_sat_i64(p_term, new_integral), d_term);

    if(out64 > (int64_t)pid->out_max)
    {
        if(delta_acc > 0)
        {
            pid->integral = integral_before;
            pid->integral_rem = integral_rem_before;
        }
        else
        {
            pid->integral = (int32_t)new_integral;
            pid->integral_rem = new_rem;
        }
        return pid->out_max;
    }
    if(out64 < (int64_t)pid->out_min)
    {
        if(delta_acc < 0)
        {
            pid->integral = integral_before;
            pid->integral_rem = integral_rem_before;
        }
        else
        {
            pid->integral = (int32_t)new_integral;
            pid->integral_rem = new_rem;
        }
        return pid->out_min;
    }
    pid->integral = (int32_t)new_integral;
    pid->integral_rem = new_rem;
    return (int32_t)out64;
}

#else

typedef int mos_pid_unused_t;

#endif /* MOS_COMMON_ENABLE_PID */
