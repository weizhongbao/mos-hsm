/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_sampler.h"

#include <stdio.h>

#define CHECK(cond)                                                            \
    do                                                                         \
    {                                                                          \
        if(!(cond))                                                            \
        {                                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            return 1;                                                          \
        }                                                                      \
    } while(0)

int main(void)
{
    mos_sampler_t s;
    mos_sampler_slot_t slots[4];
    uint32_t due = 0u;

    CHECK(mos_sampler_init(&s, slots, 4u));
    CHECK(mos_sampler_set_period(&s, 0u, 100u, 1000u));
    CHECK(mos_sampler_set_period(&s, 1u, 50u, 1000u));

    /* both due immediately */
    CHECK(mos_sampler_poll(&s, 1000u, &due) == 2u);
    CHECK(due == 0x3u);

    /* ch0 next 1100, ch1 next 1050 */
    CHECK(mos_sampler_poll(&s, 1049u, &due) == 0u);
    CHECK(mos_sampler_poll(&s, 1050u, &due) == 1u);
    CHECK(due == 0x2u);

    CHECK(mos_sampler_poll(&s, 1100u, &due) == 2u); /* 0 and 1 both */
    CHECK((due & 0x1u) != 0u);
    CHECK((due & 0x2u) != 0u);

    CHECK(mos_sampler_enable(&s, 0u, false, 2000u));
    CHECK(mos_sampler_poll(&s, 2000u, &due) == 1u);
    CHECK(due == 0x2u);

    CHECK(mos_sampler_set_period(&s, 1u, 0u, 0u));
    CHECK(mos_sampler_poll(&s, 3000u, &due) == 0u);

    /* catch-up: overdue by 3 periods → one fire, next after now */
    CHECK(mos_sampler_set_period(&s, 2u, 10u, 0u));
    CHECK(mos_sampler_poll(&s, 0u, &due) == 1u);
    CHECK(mos_sampler_poll(&s, 35u, &due) == 1u);
    CHECK(due == (1u << 2));
    CHECK(slots[2].next_due_ms == 40u);

    printf("PASS mos_sampler_selftest\n");
    return 0;
}
