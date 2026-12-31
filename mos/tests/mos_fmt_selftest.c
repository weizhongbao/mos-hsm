/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖格式化转换、宽度/精度、截断和返回长度语义。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I . mos_fmt.c mos_fmt_selftest.c -o mos_fmt_selftest
 */
#include "mos_fmt.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 比较实际输出与期望字符串，不符时打印差异并返回失败编号。 */
static int expect_str(int code, const char *got, const char *want)
{
    if((got == NULL) || (want == NULL) || (strcmp(got, want) != 0))
    {
        fprintf(stderr, "fmt %d got=\"%s\" want=\"%s\"\n",
                code,
                (got != NULL) ? got : "(null)",
                (want != NULL) ? want : "(null)");
        return code;
    }
    return 0;
}

/* 校验 mos_snprintf 返回值等于期望串长，再比较输出内容。 */
static int expect_fmt(int code, const char *got, int n, const char *want)
{
    if(n != (int)strlen(want))
    {
        fprintf(stderr, "fmt %d n=%d want_n=%u got=\"%s\" want=\"%s\"\n",
                code, n, (unsigned)strlen(want),
                (got != NULL) ? got : "(null)", want);
        return code;
    }
    return expect_str(code, got, want);
}

/* 验证各类格式转换：整数/无符号/十六进制/指针/字符/字符串、
 * 宽度/精度/标志位，以及不支持的转换符返回错误码。 */
static int test_basic(void)
{
    char buf[64];
    char *bounded;
    int n;

    n = mos_snprintf(buf, sizeof(buf), "hello %d", 7);
    if(expect_fmt(1, buf, n, "hello 7") != 0)
    {
        return 1;
    }

    n = mos_snprintf(buf, sizeof(buf), "%d", INT_MIN);
    if(expect_fmt(2, buf, n, "-2147483648") != 0)
    {
        return 2;
    }

    n = mos_snprintf(buf, sizeof(buf), "%lu", (unsigned long)UINT32_MAX);
    if(expect_fmt(3, buf, n, "4294967295") != 0)
    {
        return 3;
    }

    n = mos_snprintf(buf, sizeof(buf), "%08lX", 0xABCul);
    if(expect_fmt(4, buf, n, "00000ABC") != 0)
    {
        return 4;
    }

    n = mos_snprintf(buf, sizeof(buf), "%lu.%03luHz", 12ul, 5ul);
    if(expect_fmt(5, buf, n, "12.005Hz") != 0)
    {
        return 5;
    }

    n = mos_snprintf(buf, sizeof(buf), "x0.1%%");
    if(expect_fmt(6, buf, n, "x0.1%") != 0)
    {
        return 6;
    }

    n = mos_snprintf(buf, sizeof(buf), "[%s]", (const char *)NULL);
    if(expect_fmt(7, buf, n, "[]") != 0)
    {
        return 7;
    }

    n = mos_snprintf(buf, sizeof(buf), "v=%f tail=%d", 1.25, 7);
    if((n != MOS_FMT_ERR_UNSUPPORTED) || (strcmp(buf, "v=") != 0))
    {
        return 8;
    }

    n = mos_snprintf(buf, sizeof(buf), "%p", (void *)(uintptr_t)0x20001000u);
    if(expect_fmt(9, buf, n, "0x20001000") != 0)
    {
        return 9;
    }

    n = mos_snprintf(buf, sizeof(buf), "%c %-5s %.2s", 'A', "xy", "hello");
    if(expect_fmt(19, buf, n, "A xy    he") != 0)
    {
        return 19;
    }

    bounded = (char *)malloc(3u);
    if(bounded == NULL)
    {
        return 29;
    }
    bounded[0] = 'a';
    bounded[1] = 'b';
    bounded[2] = 'c';
    n = mos_snprintf(buf, sizeof(buf), "%.3s", bounded);
    if(expect_fmt(30, buf, n, "abc") != 0)
    {
        free(bounded);
        return 30;
    }
    n = mos_snprintf(buf, sizeof(buf), "%.2s", bounded);
    if(expect_fmt(31, buf, n, "ab") != 0)
    {
        free(bounded);
        return 31;
    }
    free(bounded);
    n = mos_snprintf(buf, sizeof(buf), "%.5s", "xy");
    if(expect_fmt(32, buf, n, "xy") != 0)
    {
        return 32;
    }

    n = mos_snprintf(buf, sizeof(buf), "%u %x %X %i", 42u, 0x2au, 0x2au, -7);
    if(expect_fmt(20, buf, n, "42 2a 2A -7") != 0)
    {
        return 20;
    }

    n = mos_snprintf(buf, sizeof(buf), "%05d %-05d %.3u", -7, 7, 5u);
    if(expect_fmt(21, buf, n, "-0007 7     005") != 0)
    {
        return 21;
    }

    n = mos_snprintf(buf, sizeof(buf), "%hd %zd %lu",
                     (int)12, (int)13, 14ul);
    if(expect_fmt(22, buf, n, "12 13 14") != 0)
    {
        return 22;
    }

    buf[0] = 'Z';
    n = mos_snprintf(buf, sizeof(buf), "%lld tail=%u", 123ll, 7u);
    if((n != MOS_FMT_ERR_UNSUPPORTED) || (buf[0] != '\0'))
    {
        return 13;
    }

    n = mos_snprintf(buf, sizeof(buf), "bad=%q tail=%u", 7u);
    if((n != MOS_FMT_ERR_UNSUPPORTED) || (strcmp(buf, "bad=") != 0))
    {
        return 14;
    }

    n = mos_snprintf(buf, sizeof(buf), "tail%");
    if((n != MOS_FMT_ERR_UNSUPPORTED) || (strcmp(buf, "tail") != 0))
    {
        return 15;
    }

    n = mos_snprintf(buf, sizeof(buf), "hex=%#x", 0x2au);
    if((n != MOS_FMT_ERR_UNSUPPORTED) || (strcmp(buf, "hex=") != 0))
    {
        return 16;
    }
    n = mos_snprintf(buf, sizeof(buf), "signed=%+d", 7);
    if((n != MOS_FMT_ERR_UNSUPPORTED) || (strcmp(buf, "signed=") != 0))
    {
        return 17;
    }
    n = mos_snprintf(buf, sizeof(buf), "space=% d", 7);
    if((n != MOS_FMT_ERR_UNSUPPORTED) || (strcmp(buf, "space=") != 0))
    {
        return 18;
    }

    return 0;
}

/* 验证截断与边界行为：小缓冲截断、NULL/零长缓冲、NULL 格式串、
 * 宽度上限钳制和零精度字符串。 */
static int test_truncate(void)
{
    char buf[4];
    char wide[600];
    int n;

    memset(buf, 0x5A, sizeof(buf));
    n = mos_snprintf(buf, sizeof(buf), "hello");
    if((n != 5) || (buf[0] != 'h') || (buf[1] != 'e') || (buf[2] != 'l') ||
       (buf[3] != '\0'))
    {
        return 10;
    }

    n = mos_snprintf(NULL, 0u, "%08lX", 0x1ul);
    if(n != 8)
    {
        return 11;
    }

    buf[0] = 'Z';
    n = mos_snprintf(buf, 0u, "abc");
    if((n != 3) || (buf[0] != 'Z'))
    {
        return 12;
    }

    buf[0] = 'Z';
    n = mos_snprintf(buf, sizeof(buf), NULL);
    if(n != 0 || buf[0] != '\0')
    {
        return 23;
    }

    n = mos_snprintf(wide, sizeof(wide), "%999999999999999999999d", 1);
    if(n != 512 || wide[511] != '1' || wide[512] != '\0')
    {
        return 24;
    }
    n = mos_snprintf(wide, sizeof(wide), "%600d", 1);
    if(n != 512 || wide[511] != '1' || wide[512] != '\0')
    {
        return 25;
    }
    if(mos_snprintf(NULL, 1u, NULL) != 0)
    {
        return 26;
    }
    buf[0] = 'Z';
    if(mos_snprintf(buf, 0u, NULL) != 0 || buf[0] != 'Z')
    {
        return 27;
    }
    if(mos_snprintf(buf, sizeof(buf), "%.s", "ignored") != 0 || buf[0] != '\0')
    {
        return 28;
    }

    return 0;
}

/* 主测试：依次运行格式转换与截断边界两组用例。 */
int main(void)
{
    int rc;

    rc = test_basic();
    if(rc != 0)
    {
        return rc;
    }
    rc = test_truncate();
    if(rc != 0)
    {
        return rc;
    }

    puts("mos fmt selftest ok");
    return 0;
}
