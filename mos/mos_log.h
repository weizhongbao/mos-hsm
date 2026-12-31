/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_LOG_H
#define MOS_LOG_H

/*
 * MOS 调试日志接口（v2 — 支持 TAG/过滤/时间戳）
 *
 * 设计要点：
 * - 全局等级是**上限**：设成 ERROR 则整个系统静默，TAG 只能在上限之下做差异化
 * - TAG 等级独立收紧：“MEAS” 可以设成 WARN，其他模块保持 INFO（前提是全局 ≥ INFO）
 * - TAG 过滤器：白名单模式，只输出命中过滤表的模块日志
 * - 时间戳由应用层注入回调，框架不绑定具体时基
 *
 * 用法举例：
 *
 *   // 1. 初始化
 *   mos_log_init(my_output);
 *   mos_log_set_timestamp(bsp_board_now_ms);
 *
 *   // 2. 按模块输出
 *   MOS_LOGE("FLASH", "erase fail @0x%08lX\r\n", addr);
 *   MOS_LOGI("MEAS",  "R=%ld X=%ld Z=%lu\r\n", r, x, z);
 *   MOS_LOGD("ADS",   "drdy=%lu dma=%lu\r\n", drdy, dma);
 *
 *   // 输出格式：
 *   // [00012.345] ERROR [FLASH] erase fail @0x08007C00
 *   // [00012.789] INFO  [MEAS]  R=1234 X=56 Z=1265
 *
 *   // 3. 运行时控制（通过 shell）
 *   // mos_log_set_level(MOS_LOG_LEVEL_ERROR);       // 全局静默
 *   // mos_log_set_tag_level("ADS", MOS_LOG_LEVEL_DEBUG); // 单模块放行
 *   // mos_log_add_tag_filter("MEAS");               // 只看测量模块
 *   // mos_log_clear_tag_filters();                  // 恢复全部
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#include "mos_conf.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 运行期日志等级，数值越大输出越详细。 */
#define MOS_LOG_LEVEL_OFF    0u
#define MOS_LOG_LEVEL_ERROR  1u
#define MOS_LOG_LEVEL_WARN   2u
#define MOS_LOG_LEVEL_INFO   3u
#define MOS_LOG_LEVEL_DEBUG  4u

#ifndef MOS_LOG_COMPILE_LEVEL
/* 编译期开关：比它更详细的宏会在预处理阶段被裁掉。 */
#define MOS_LOG_COMPILE_LEVEL MOS_LOG_LEVEL_INFO
#endif

/* 输出回调：底层可绑定到 UART、SWO、USB CDC 等。 */
typedef void (*mos_log_output_fn_t)(const uint8_t *data, uint16_t len);
/* 时间戳回调：返回当前毫秒计数值，传 NULL 则不输出时间戳。 */
typedef uint32_t (*mos_log_timestamp_fn_t)(void);

/* 基础日志接口：
 * - 调用者：应用；上下文：建议在任务中调用，模块不提供并发串行化
 * - init 绑定输出回调；timestamp 传 NULL 关闭时间戳，回调返回毫秒计数
 * - level 范围为 OFF..DEBUG；get_level 返回当前全局上限
 * - write 接收 NUL 结尾字符串；printf/vprintf 使用 mos_fmt.h 的整数格式规则
 * - hex 输出 len 字节；输出回调收到的数据仅在回调期间有效
 */
void mos_log_init(mos_log_output_fn_t output_fn);
void mos_log_set_timestamp(mos_log_timestamp_fn_t fn);
void mos_log_set_level(uint8_t level);
uint8_t mos_log_get_level(void);
void mos_log_write(const char *str);
void mos_log_printf(const char *fmt, ...);
void mos_log_vprintf(const char *fmt, va_list ap);
void mos_log_hex(const void *data, uint16_t len);

/* ── TAG 等级控制 ── */

/* 为一个 TAG 设置独立等级。tag_level 必须 ≤ 当前全局等级；
 * 若全局等级后续降低，已设的 TAG 等级会被夹紧但不会被自动遗忘。
 * 调用者须提供 NUL 结尾 TAG；成功返回 true，槽位耗尽或参数无效返回 false。
 * 容量见 MOS_LOG_MAX_TAG_LEVELS。
 */
bool mos_log_set_tag_level(const char *tag, uint8_t level);
/* 删除已配置的 TAG 等级；找到并删除返回 true，未找到或参数无效返回 false。 */
bool mos_log_remove_tag_level(const char *tag);

/* 查询某 TAG 当前生效的等级（已考虑全局上限夹紧）。传 NULL 返回全局等级。 */
uint8_t mos_log_get_tag_level(const char *tag);

/* ── TAG 过滤（白名单） ── */

/* 添加 NUL 结尾 TAG 到白名单；添加后仅命中白名单的日志输出，成功返回 true。 */
bool mos_log_add_tag_filter(const char *tag);
/* 删除白名单 TAG；找到并删除返回 true，未找到或参数无效返回 false。 */
bool mos_log_remove_tag_filter(const char *tag);
/* 清空所有 TAG 白名单过滤项；随后所有 TAG 均可输出。 */
void mos_log_clear_tag_filters(void);
/* 返回当前白名单项数；数量受 MOS_LOG_MAX_TAG_FILTERS 限制。 */
uint8_t mos_log_get_filter_count(void);

/* ── 内部格式化入口（供宏使用，一般不直接调用） ── */

void mos_log_output(uint8_t level, const char *tag, const char *fmt, ...);

/* ── 便捷宏 ──
 * 每个宏接受两段参数：tag 和 printf 格式串。
 * 先经过编译期裁剪，再做运行期全局 + TAG 双重等级判断。
 * tag 传 "" 或 NULL 表示无 TAG，退化为和旧版一致的行为。
 */

#if MOS_LOG_COMPILE_LEVEL >= MOS_LOG_LEVEL_ERROR
#define MOS_LOGE(tag, ...) mos_log_output(MOS_LOG_LEVEL_ERROR, tag, __VA_ARGS__)
#else
#define MOS_LOGE(tag, ...) do { } while(0)
#endif

#if MOS_LOG_COMPILE_LEVEL >= MOS_LOG_LEVEL_WARN
#define MOS_LOGW(tag, ...) mos_log_output(MOS_LOG_LEVEL_WARN,  tag, __VA_ARGS__)
#else
#define MOS_LOGW(tag, ...) do { } while(0)
#endif

#if MOS_LOG_COMPILE_LEVEL >= MOS_LOG_LEVEL_INFO
#define MOS_LOGI(tag, ...) mos_log_output(MOS_LOG_LEVEL_INFO,  tag, __VA_ARGS__)
#else
#define MOS_LOGI(tag, ...) do { } while(0)
#endif

#if MOS_LOG_COMPILE_LEVEL >= MOS_LOG_LEVEL_DEBUG
#define MOS_LOGD(tag, ...) mos_log_output(MOS_LOG_LEVEL_DEBUG, tag, __VA_ARGS__)
#else
#define MOS_LOGD(tag, ...) do { } while(0)
#endif

#ifdef __cplusplus
}
#endif

#endif /* MOS_LOG_H */
