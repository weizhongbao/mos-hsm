/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* Build: gcc -std=c99 -Wall -Wextra -Werror -I . mos_fmt_internal_cov_selftest.c -o mos_fmt_internal_cov_selftest */
#include <stdio.h>

#include "mos_fmt.c"

/* 内部覆盖测试：直接调用 mos_fmt.c 内部函数，覆盖 NULL 文本的宽度填充与终止符写入。 */
int main(void)
{
    char output[8];
    size_t used = 0u;

    fmt_text(output, sizeof(output), &used, NULL, 3, 5, 0);
    fmt_terminate(output, sizeof(output), used);
    if(used != 5u || output[0] != ' ' || output[4] != ' ' || output[5] != '\0')
    {
        return 1;
    }
    puts("mos fmt internal coverage selftest ok");
    return 0;
}
