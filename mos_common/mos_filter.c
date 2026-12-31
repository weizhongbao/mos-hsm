/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_filter.h"

#if MOS_COMMON_ENABLE_FILTER

#include <stddef.h>

bool mos_filter_avg_init(mos_filter_avg_t *f, int32_t *buf, uint16_t capacity)
{
    if((f == NULL) || (buf == NULL) || (capacity == 0u))
    {
        return false;
    }
    f->buf = buf;
    f->capacity = capacity;
    mos_filter_avg_reset(f);
    return true;
}

void mos_filter_avg_reset(mos_filter_avg_t *f)
{
    if(f == NULL)
    {
        return;
    }
    f->count = 0u;
    f->head = 0u;
    f->sum = 0;
}

bool mos_filter_avg_push(mos_filter_avg_t *f, int32_t sample, int32_t *out)
{
    if((f == NULL) || (f->buf == NULL) || (out == NULL) || (f->capacity == 0u))
    {
        return false;
    }
    if(f->count < f->capacity)
    {
        f->buf[f->head] = sample;
        f->sum += sample;
        f->count++;
        f->head++;
        if(f->head >= f->capacity)
        {
            f->head = 0u;
        }
    }
    else
    {
        f->sum -= f->buf[f->head];
        f->buf[f->head] = sample;
        f->sum += sample;
        f->head++;
        if(f->head >= f->capacity)
        {
            f->head = 0u;
        }
    }
    *out = (int32_t)(f->sum / (int64_t)f->count);
    return true;
}

void mos_filter_median3_reset(mos_filter_median3_t *f)
{
    if(f != NULL)
    {
        f->n = 0u;
        f->a = f->b = f->c = 0;
    }
}

bool mos_filter_median3_push(mos_filter_median3_t *f, int32_t sample, int32_t *out)
{
    int32_t x, y, z, med;

    if((f == NULL) || (out == NULL))
    {
        return false;
    }
    if(f->n == 0u)
    {
        f->a = sample;
        f->n = 1u;
        *out = sample;
        return true;
    }
    if(f->n == 1u)
    {
        f->b = sample;
        f->n = 2u;
        *out = sample;
        return true;
    }
    if(f->n == 2u)
    {
        f->c = sample;
        f->n = 3u;
    }
    else
    {
        f->a = f->b;
        f->b = f->c;
        f->c = sample;
    }
    x = f->a;
    y = f->b;
    z = f->c;
    if(x > y)
    {
        int32_t t = x;
        x = y;
        y = t;
    }
    if(y > z)
    {
        int32_t t = y;
        y = z;
        z = t;
    }
    if(x > y)
    {
        int32_t t = x;
        x = y;
        y = t;
    }
    med = y;
    *out = med;
    return true;
}

bool mos_filter_slew_init(mos_filter_slew_t *f, int32_t max_delta)
{
    if((f == NULL) || (max_delta < 0))
    {
        return false;
    }
    f->max_delta = max_delta;
    mos_filter_slew_reset(f);
    return true;
}

void mos_filter_slew_reset(mos_filter_slew_t *f)
{
    if(f != NULL)
    {
        f->has_last = 0u;
        f->last = 0;
    }
}

bool mos_filter_slew_push(mos_filter_slew_t *f, int32_t sample, int32_t *out)
{
    int32_t d;
    int32_t v;

    if((f == NULL) || (out == NULL))
    {
        return false;
    }
    if(f->has_last == 0u)
    {
        f->last = sample;
        f->has_last = 1u;
        *out = sample;
        return true;
    }
    {
        int64_t diff = (int64_t)sample - (int64_t)f->last;
        int64_t lim = (int64_t)f->max_delta;
        (void)d;
        if(diff > lim)
        {
            v = (int32_t)((int64_t)f->last + lim);
        }
        else if(diff < -lim)
        {
            v = (int32_t)((int64_t)f->last - lim);
        }
        else
        {
            v = sample;
        }
    }
    f->last = v;
    *out = v;
    return true;
}

#else

typedef int mos_filter_unused_t;

#endif /* MOS_COMMON_ENABLE_FILTER */
