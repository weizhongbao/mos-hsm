/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_fmt.h"

#include <stdarg.h>
#include <stdint.h>
#include <string.h>

#define MOS_FMT_WIDTH_MAX 512

/* 把宽度值钳到 MOS_FMT_WIDTH_MAX 以内；宽度只来自格式串或调用方，过大值按上限处理。 */
static int fmt_clamp_width(unsigned value)
{
    return (value > (unsigned)MOS_FMT_WIDTH_MAX) ? MOS_FMT_WIDTH_MAX : (int)value;
}

/* 消费格式串中的十进制宽度；累积值饱和到实现上限，避免解析溢出。 */
static int fmt_parse_width(const char **fmt)
{
    unsigned value = 0u;

    while((**fmt >= '0') && (**fmt <= '9'))
    {
        if(value > ((unsigned)MOS_FMT_WIDTH_MAX / 10u))
        {
            value = (unsigned)MOS_FMT_WIDTH_MAX;
        }
        else
        {
            value = (value * 10u) + (unsigned)(**fmt - '0');
            if(value > (unsigned)MOS_FMT_WIDTH_MAX)
            {
                value = (unsigned)MOS_FMT_WIDTH_MAX;
            }
        }
        (*fmt)++;
    }
    return fmt_clamp_width(value);
}

/* 追加一个字符：越界时只累计 used 不写缓冲，保证返回值始终表示完整长度。 */
static void fmt_putc(char *dst, size_t dst_size, size_t *used, char c)
{
    if((dst != NULL) && ((*used + 1u) < dst_size))
    {
        dst[*used] = c;
    }
    (*used)++;
}

/* 写入结尾 NUL：缓冲区不足时截断在末尾，dst/dst_size 非法时不动缓冲。 */
static void fmt_terminate(char *dst, size_t dst_size, size_t used)
{
    size_t term;

    if((dst == NULL) || (dst_size == 0u))
    {
        return;
    }
    term = (used < (dst_size - 1u)) ? used : (dst_size - 1u);
    dst[term] = '\0';
}

/* 遇到不支持的格式说明符：封尾已写内容并返回错误码。 */
static int fmt_unsupported(char *dst, size_t dst_size, size_t used)
{
    fmt_terminate(dst, dst_size, used);
    return MOS_FMT_ERR_UNSUPPORTED;
}

/* 重复输出字符 n 次：用于补零、补空格等填充。 */
static void fmt_repeat(char *dst, size_t dst_size, size_t *used, char c, int n)
{
    while(n > 0)
    {
        fmt_putc(dst, dst_size, used, c);
        n--;
    }
}

/* 输出文本并按 width 左/右补空格；NULL 文本按空串处理。 */
static void fmt_text(char *dst, size_t dst_size, size_t *used,
                     const char *s, int len, int width, int left)
{
    int pad;

    if(s == NULL)
    {
        s = "";
        len = 0;
    }
    pad = (width > len) ? (width - len) : 0;
    if(left == 0)
    {
        fmt_repeat(dst, dst_size, used, ' ', pad);
    }
    while(len > 0)
    {
        fmt_putc(dst, dst_size, used, *s);
        s++;
        len--;
    }
    if(left != 0)
    {
        fmt_repeat(dst, dst_size, used, ' ', pad);
    }
}

/* 将 32 位无符号值转换为十进制/十六进制，并统一处理符号、精度和宽度填充。 */
static void fmt_uint(char *dst, size_t dst_size, size_t *used,
                     uint32_t value, unsigned base, int upper,
                     int width, int prec, int left, int pad0, int negative)
{
    char digits[10];
    const char *hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    int min_digits;
    int total;
    int space_pad;
    int i;

    if(base == 10u)
    {
        do
        {
            digits[n++] = (char)('0' + (value % 10u));
            value /= 10u;
        } while(value != 0u);
    }
    else
    {
        do
        {
            digits[n++] = hex[value & 15u];
            value >>= 4;
        } while(value != 0u);
    }

    min_digits = n;
    if((prec >= 0) && (prec > min_digits))
    {
        min_digits = prec;
    }
    if((pad0 != 0) && (left == 0) && (prec < 0) && (width > 0))
    {
        i = width - ((negative != 0) ? 1 : 0);
        if(i > min_digits)
        {
            min_digits = i;
        }
    }

    total = min_digits + ((negative != 0) ? 1 : 0);
    space_pad = ((width > total) && ((pad0 == 0) || (left != 0))) ? (width - total) : 0;
    if(left == 0)
    {
        fmt_repeat(dst, dst_size, used, ' ', space_pad);
    }
    if(negative != 0)
    {
        fmt_putc(dst, dst_size, used, '-');
    }
    fmt_repeat(dst, dst_size, used, '0', min_digits - n);
    for(i = n; i > 0; i--)
    {
        fmt_putc(dst, dst_size, used, digits[i - 1]);
    }
    if(left != 0)
    {
        fmt_repeat(dst, dst_size, used, ' ', space_pad);
    }
}

/* 整数/字符串格式化：不依赖浮点与 C 库 printf；
 * 返回完整输出长度（可能大于 dst_size），不支持说明符返回负错误码。 */
int mos_vsnprintf(char *dst, size_t dst_size, const char *fmt, va_list ap)
{
    size_t used = 0u;

    if(fmt == NULL)
    {
        if((dst != NULL) && (dst_size > 0u))
        {
            dst[0] = '\0';
        }
        return 0;
    }

    while(*fmt != '\0')
    {
        int left;
        int pad0;
        int width;
        int prec;
        int is_long;
        int length_count;
        char spec;

        if(*fmt != '%')
        {
            fmt_putc(dst, dst_size, &used, *fmt);
            fmt++;
            continue;
        }
        fmt++;
        if(*fmt == '\0')
        {
            return fmt_unsupported(dst, dst_size, used);
        }

        left = 0;
        pad0 = 0;
        while((*fmt == '-') || (*fmt == '0') || (*fmt == '+') || (*fmt == ' ') || (*fmt == '#'))
        {
            if((*fmt == '+') || (*fmt == ' ') || (*fmt == '#'))
            {
                return fmt_unsupported(dst, dst_size, used);
            }
            if(*fmt == '-')
            {
                left = 1;
                pad0 = 0;
            }
            else if(*fmt == '0')
            {
                if(left == 0)
                {
                    pad0 = 1;
                }
            }
            fmt++;
        }

        width = fmt_parse_width(&fmt);

        prec = -1;
        if(*fmt == '.')
        {
            fmt++;
            prec = 0;
            pad0 = 0;
            if((*fmt >= '0') && (*fmt <= '9'))
            {
                prec = fmt_parse_width(&fmt);
            }
        }

        is_long = 0;
        length_count = 0;
        while((*fmt == 'l') || (*fmt == 'h') || (*fmt == 'z'))
        {
            length_count++;
            if(length_count > 1)
            {
                return fmt_unsupported(dst, dst_size, used);
            }
            if(*fmt == 'l')
            {
                is_long = 1;
            }
            fmt++;
        }

        spec = *fmt;
        if(spec == '\0')
        {
            return fmt_unsupported(dst, dst_size, used);
        }
        fmt++;

        if(((spec != '%') && (spec != 'c') && (spec != 's') &&
            (spec != 'd') && (spec != 'i') && (spec != 'u') &&
            (spec != 'x') && (spec != 'X') && (spec != 'p')) ||
           ((length_count != 0) && (spec != 'd') && (spec != 'i') &&
            (spec != 'u') && (spec != 'x') && (spec != 'X')))
        {
            return fmt_unsupported(dst, dst_size, used);
        }

        if(spec == '%')
        {
            fmt_putc(dst, dst_size, &used, '%');
        }
        else if(spec == 'c')
        {
            char ch = (char)va_arg(ap, int);
            fmt_text(dst, dst_size, &used, &ch, 1, width, left);
        }
        else if(spec == 's')
        {
            const char *s = va_arg(ap, char *);
            int len;

            if(s == NULL)
            {
                s = "";
            }
            if(prec >= 0)
            {
                len = 0;
                while((len < prec) && (s[len] != '\0'))
                {
                    len++;
                }
            }
            else
            {
                len = (int)strlen(s);
            }
            fmt_text(dst, dst_size, &used, s, len, width, left);
        }
        else if((spec == 'd') || (spec == 'i'))
        {
            long value = is_long ? va_arg(ap, long) : (long)va_arg(ap, int);
            uint32_t mag;
            int negative = 0;

            if(value < 0)
            {
                negative = 1;
                mag = (uint32_t)(-(value + 1L)) + 1u;
            }
            else
            {
                mag = (uint32_t)value;
            }
            fmt_uint(dst, dst_size, &used, mag, 10u, 0, width, prec, left, pad0, negative);
        }
        else if(spec == 'p')
        {
            uint32_t mag = (uint32_t)(uintptr_t)va_arg(ap, void *);
            fmt_text(dst, dst_size, &used, "0x", 2, 0, 0);
            fmt_uint(dst, dst_size, &used, mag, 16u, 0, width, prec, left, pad0, 0);
        }
        else if((spec == 'u') || (spec == 'x') || (spec == 'X'))
        {
            uint32_t mag = is_long ? (uint32_t)va_arg(ap, unsigned long) :
                                     (uint32_t)va_arg(ap, unsigned int);
            unsigned base = ((spec == 'x') || (spec == 'X')) ? 16u : 10u;
            int upper = (spec == 'X') ? 1 : 0;

            fmt_uint(dst, dst_size, &used, mag, base, upper, width, prec, left, pad0, 0);
        }
    }

    fmt_terminate(dst, dst_size, used);
    if(used > (size_t)INT32_MAX)
    {
        return INT32_MAX;
    }
    return (int)used;
}

/* mos_vsnprintf 的可变参数包装；语义与返回值相同。 */
int mos_snprintf(char *dst, size_t dst_size, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = mos_vsnprintf(dst, dst_size, fmt, ap);
    va_end(ap);
    return n;
}
