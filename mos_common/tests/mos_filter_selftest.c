/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_filter.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(c_) do { if(!(c_)) { \
    fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c_); exit(1); \
} } while(0)

#if !MOS_COMMON_ENABLE_FILTER
int main(void) { puts("mos_filter_selftest PASS (disabled)"); return 0; }
#else

int main(void)
{
    mos_filter_avg_t avg;
    mos_filter_median3_t med;
    mos_filter_slew_t slew;
    int32_t buf[4];
    int32_t out;

    CHECK(mos_filter_avg_init(&avg, buf, 4u));
    CHECK(mos_filter_avg_push(&avg, 10, &out) && out == 10);
    CHECK(mos_filter_avg_push(&avg, 20, &out) && out == 15);
    CHECK(mos_filter_avg_push(&avg, 30, &out) && out == 20);
    CHECK(mos_filter_avg_push(&avg, 40, &out) && out == 25);
    CHECK(mos_filter_avg_push(&avg, 50, &out) && out == 35); /* 20+30+40+50 */

    mos_filter_median3_reset(&med);
    CHECK(mos_filter_median3_push(&med, 1, &out) && out == 1);
    CHECK(mos_filter_median3_push(&med, 9, &out) && out == 9);
    CHECK(mos_filter_median3_push(&med, 5, &out) && out == 5);
    CHECK(mos_filter_median3_push(&med, 100, &out) && out == 9); /* 9,5,100 */

    CHECK(mos_filter_slew_init(&slew, 10));
    CHECK(mos_filter_slew_push(&slew, 0, &out) && out == 0);
    CHECK(mos_filter_slew_push(&slew, 100, &out) && out == 10);
    CHECK(mos_filter_slew_push(&slew, 100, &out) && out == 20);

    puts("mos_filter_selftest PASS");
    return 0;
}
#endif
