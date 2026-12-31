/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_deadline.h"

#include <stdio.h>
#include <stdint.h>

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
    mos_deadline_t d;
    mos_deadline_slot_t slots[4];
    uint32_t mask = 0u;

    CHECK(mos_deadline_init(&d, slots, 4u));
    CHECK(!mos_deadline_is_armed(&d, 0u));

    CHECK(mos_deadline_start(&d, 0u, 1000u, 50u));
    CHECK(mos_deadline_start(&d, 1u, 1000u, 100u));
    CHECK(mos_deadline_is_armed(&d, 0u));
    CHECK(mos_deadline_is_armed(&d, 1u));

    CHECK(mos_deadline_check(&d, 1049u, &mask) == 0u);
    CHECK(mask == 0u);
    CHECK(mos_deadline_is_armed(&d, 0u));

    CHECK(mos_deadline_check(&d, 1050u, &mask) == 1u);
    CHECK(mask == 0x1u);
    CHECK(!mos_deadline_is_armed(&d, 0u));
    CHECK(mos_deadline_is_armed(&d, 1u));

    CHECK(mos_deadline_cancel(&d, 1u));
    CHECK(!mos_deadline_is_armed(&d, 1u));
    CHECK(mos_deadline_check(&d, 2000u, &mask) == 0u);

    /* wrap: start near UINT32_MAX */
    CHECK(mos_deadline_start(&d, 2u, 0xFFFFFFF0u, 32u));
    CHECK(mos_deadline_check(&d, 0xFFFFFFF0u + 31u, &mask) == 0u);
    CHECK(mos_deadline_check(&d, 0xFFFFFFF0u + 32u, &mask) == 1u);
    CHECK(mask == (1u << 2));

    CHECK(!mos_deadline_start(&d, 0u, 0u, 0u));
    CHECK(!mos_deadline_start(&d, 9u, 0u, 10u));

    printf("PASS mos_deadline_selftest\n");
    return 0;
}
