/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_power_gate.h"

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
    mos_power_gate_t g;

    CHECK(mos_power_gate_init(&g, 8u));
    CHECK(mos_power_gate_can_sleep(&g));
    CHECK(mos_power_gate_hold_mask(&g) == 0u);

    CHECK(mos_power_gate_hold(&g, 1u));
    CHECK(mos_power_gate_hold(&g, 3u));
    CHECK(!mos_power_gate_can_sleep(&g));
    CHECK(mos_power_gate_hold_mask(&g) == ((1u << 1) | (1u << 3)));
    CHECK(mos_power_gate_sticky_mask(&g) == ((1u << 1) | (1u << 3)));

    CHECK(mos_power_gate_release(&g, 1u));
    CHECK(!mos_power_gate_can_sleep(&g));
    CHECK(mos_power_gate_release(&g, 3u));
    CHECK(mos_power_gate_can_sleep(&g));
    CHECK(mos_power_gate_sticky_mask(&g) == ((1u << 1) | (1u << 3)));

    mos_power_gate_clear_sticky(&g);
    CHECK(mos_power_gate_sticky_mask(&g) == 0u);

    CHECK(!mos_power_gate_hold(&g, 8u));
    CHECK(!mos_power_gate_init(&g, 0u));
    CHECK(!mos_power_gate_init(&g, 33u));

    printf("PASS mos_power_gate_selftest\n");
    return 0;
}
