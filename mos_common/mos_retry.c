/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_retry.h"

#include <stddef.h>
#include <limits.h>

#if MOS_COMMON_ENABLE_RETRY

/* 初始化指数退避：multiplier 须非 0，initial<=maximum，maximum<=INT32_MAX。 */
bool mos_retry_init(mos_retry_t *r, uint16_t limit, uint32_t initial_ms,
                    uint32_t maximum_ms, uint8_t multiplier)
{
    if(r == NULL || multiplier == 0u || initial_ms > maximum_ms ||
       maximum_ms > INT32_MAX)
    {
        return false;
    }
    r->initial_ms = initial_ms;
    r->maximum_ms = maximum_ms;
    r->next_ms = initial_ms;
    r->limit = limit;
    r->used = 0u;
    r->multiplier = multiplier;
    return true;
}

/* 成功后复位：已用次数清零，下次延时回到 initial_ms。 */
void mos_retry_reset(mos_retry_t *r)
{
    if(r != NULL)
    {
        r->used = 0u;
        r->next_ms = r->initial_ms;
    }
}

/*
 * 记录一次失败：*delay_ms 给出本次应等待的毫秒数并消耗一次额度，
 * 下次延时按 multiplier 倍增、封顶 maximum_ms；额度耗尽返回 false。
 */
bool mos_retry_fail(mos_retry_t *r, uint32_t *delay_ms)
{
    if(r == NULL || delay_ms == NULL || r->multiplier == 0u ||
       r->used >= r->limit)
    {
        return false;
    }

    *delay_ms = r->next_ms;
    r->used++;

    /*
     * 先做 maximum / multiplier，再决定是否相乘。
     * 若 next_ms * multiplier 会超过 maximum（或 uint32 溢出），直接封顶。
     */
    if(r->next_ms > r->maximum_ms / r->multiplier)
    {
        r->next_ms = r->maximum_ms;
    }
    else
    {
        r->next_ms *= r->multiplier;
    }
    return true;
}

#endif /* MOS_COMMON_ENABLE_RETRY */
