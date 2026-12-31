/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_LOG_TRACE_H
#define MOS_LOG_TRACE_H

/*
 * MOS trace -> log 桥接层
 *
 * 用法：
 * - 在工程里加入本文件和 mos_log_trace.c
 * - 本模块以强符号覆盖内核 weak 的 mos_trace_* / mos_on_*，链接后自动输出文本日志
 * - 若应用层想完全接管，可直接提供同名强符号覆盖本模块
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 调用者：初始化代码或任务诊断入口；0=关闭、非 0=开启对应日志类别。
 * 设置 post、dispatch、state 和 overflow 四类 trace 输出；无返回值。
 */
void mos_log_trace_set_mask(uint8_t enable_post, uint8_t enable_dispatch,
                            uint8_t enable_state, uint8_t enable_overflow);

#ifdef __cplusplus
}
#endif

#endif /* MOS_LOG_TRACE_H */
