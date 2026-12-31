/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_pid.h"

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
    mos_pid_t pid;
    int32_t out;
    int32_t y;
    unsigned i;
    int32_t before_integral;
    int32_t before_rem;

    CHECK(mos_pid_init(&pid, 1000, 0, 0, -100, 100)); /* kp=1 */
    out = mos_pid_update(&pid, 50, 0, 10);
    CHECK(out == 50);

    mos_pid_reset(&pid);
    mos_pid_set_gains(&pid, 2000, 0, 0); /* kp=2 */
    out = mos_pid_update(&pid, 40, 0, 10);
    CHECK(out == 80);

    /* 限幅 */
    out = mos_pid_update(&pid, 1000, 0, 10);
    CHECK(out == 100);

    /* 默认积分限幅保持 40% 输出量程。 */
    CHECK(mos_pid_init(&pid, 500, 2000, 0, 0, 1000));
    y = 0;
    for(i = 0u; i < 200000u; ++i)
    {
        y = mos_pid_update(&pid, 800, y, 10);
    }
    CHECK(y == 533);

    mos_pid_set_integral_limit(NULL, 100);
    mos_pid_set_integral_limit(&pid, 1000);
    CHECK(pid.integral_limit == 1000);
    mos_pid_reset(&pid);
    y = 0;
    for(i = 0u; i < 200000u; ++i)
    {
        y = mos_pid_update(&pid, 800, y, 10);
    }
    CHECK((y >= 799) && (y <= 801));

    pid.integral = 900;
    mos_pid_set_integral_limit(&pid, 0);
    CHECK((pid.integral_limit == 0) && (pid.integral == 400));
    mos_pid_set_integral_limit(&pid, 250);
    pid.integral = 200;
    mos_pid_set_integral_limit(&pid, -1);
    CHECK((pid.integral_limit == 250) && (pid.integral == 200));
    pid.integral = 300;
    mos_pid_set_integral_limit(&pid, 100);
    CHECK((pid.integral_limit == 100) && (pid.integral == 100));
    pid.integral = -300;
    mos_pid_set_integral_limit(&pid, 100);
    CHECK(pid.integral == -100);
    pid.integral_rem = 12345;
    mos_pid_reset(&pid);
    CHECK((pid.integral_limit == 100) && (pid.integral_rem == 0));

    /* 每两步的 0.5 积分增量必须保留余数；正负方向对称限幅。 */
    CHECK(mos_pid_init(&pid, 0, 100, 0, -1000, 1000));
    (void)mos_pid_update(&pid, 500, 0, 10);
    CHECK((pid.integral == 0) && (pid.integral_rem == 500000));
    (void)mos_pid_update(&pid, 500, 0, 10);
    CHECK((pid.integral == 1) && (pid.integral_rem == 0));
    mos_pid_reset(&pid);
    for(i = 0u; i < 2000u; ++i)
    {
        (void)mos_pid_update(&pid, 500, 0, 10);
    }
    CHECK(pid.integral == 800);
    mos_pid_reset(&pid);
    for(i = 0u; i < 2000u; ++i)
    {
        (void)mos_pid_update(&pid, 0, 500, 10);
    }
    CHECK(pid.integral == -800);

    /* 饱和撤销本步积分时，积分值和余数都恢复到步前状态。 */
    CHECK(mos_pid_init(&pid, 0, 100, 0, 0, 0));
    (void)mos_pid_update(&pid, 500, 0, 10);
    before_integral = pid.integral;
    before_rem = pid.integral_rem;
    (void)mos_pid_update(&pid, 500, 0, 10);
    CHECK((pid.integral == before_integral) &&
          (pid.integral_rem == before_rem));

    CHECK(mos_pid_init(&pid, 0, 100, 0, 0, 0));
    (void)mos_pid_update(&pid, 0, 500, 10);
    before_integral = pid.integral;
    before_rem = pid.integral_rem;
    (void)mos_pid_update(&pid, 0, 500, 10);
    CHECK((pid.integral == before_integral) &&
          (pid.integral_rem == before_rem));

    /* int64 限幅计算避免全量程差值在 int32 中溢出。 */
    CHECK(mos_pid_init(&pid, 0, 0, 0, -2000000000, 2000000000));
    (void)mos_pid_update(&pid, 1, 0, 1);

    printf("PASS mos_pid_selftest\n");
    return 0;
}
