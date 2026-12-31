/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_FMT_H
#define MOS_FMT_H

/*
 * 整数专用 snprintf，给日志和 shell 共用，避免 microlib 因无法证明
 * 格式串无浮点而拖入 printfa 和双精度软浮点。
 *
 * 支持：%% %c %s %d %i %u %x %X %p
 * 标志：- 0；# + 空格会明确返回 MOS_FMT_ERR_UNSUPPORTED
 * 宽度/精度：十进制数字，上限 512；不支持 *
 * 长度：l h z 均按 32 位取值（本 MCU 上 long/size_t 都是 32 位）
 *
 * 不支持：%f %e %g %o %n %lld / 64 位。遇到未知转换符、重复长度
 * 修饰符或结尾孤立的 '%' 时立即停止，缓冲保持 NUL 结尾并返回
 * MOS_FMT_ERR_UNSUPPORTED；不会继续读取后续变参。
 * %p 固定为 0x 前缀 + 小写十六进制。%s 遇到 NULL 输出空串。
 *
 * 返回值与 vsnprintf 相同：本应写出的字符数（不含 NUL）；缓冲始终 NUL 结尾。
 */

#include <stdarg.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_FMT_ERR_UNSUPPORTED (-1)

/* 调用者：日志、Shell 或应用；上下文：函数不访问共享状态。
 * dst 至少提供 dst_size 字节；有空间时始终 NUL 结尾，内容截断不影响返回的应写字符数。
 * 返回不含 NUL 的应写字符数；格式不支持时返回 MOS_FMT_ERR_UNSUPPORTED。
 */
int mos_vsnprintf(char *dst, size_t dst_size, const char *fmt, va_list ap);
/* 可变参数版本；格式规则、缓冲和返回值与 mos_vsnprintf() 相同。 */
int mos_snprintf(char *dst, size_t dst_size, const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* MOS_FMT_H */
