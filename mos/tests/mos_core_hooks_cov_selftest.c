/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖 weak 默认钩子：空闲钩子可直接调用，默认 assert 钩子必须停机（用 SIGALRM 逃出）。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT  *       mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/tests/mos_core_hooks_cov_selftest.c
 */
#define _POSIX_C_SOURCE 200809L

#include "mos.h"

#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static sigjmp_buf s_assert_env;

/* SIGALRM 信号处理：longjmp 跳出默认 assert 钩子的死循环。 */
static void escape_assert(int signal_number)
{
    (void)signal_number;
    siglongjmp(s_assert_env, 1);
}

/* 主测试：直接调用 weak 默认空闲钩子，并验证默认 assert 钩子会停机。 */
int main(void)
{
    mos_idle_hook();

    if(signal(SIGALRM, escape_assert) == SIG_ERR)
    {
        return 1;
    }
    if(sigsetjmp(s_assert_env, 1) == 0)
    {
        alarm(1u);
        mos_on_assert("coverage", __FILE__, __LINE__);
        alarm(0u);
        return 1;
    }

    alarm(0u);
    puts("mos core hooks coverage selftest ok");
    return 0;
}
