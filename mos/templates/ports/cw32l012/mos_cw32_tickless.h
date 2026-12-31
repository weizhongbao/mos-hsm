/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/** @file mos_cw32_tickless.h @brief CW32L012 普通 Sleep tickless，独占 BTIM2。 */
#ifndef MOS_CW32_TICKLESS_H
#define MOS_CW32_TICKLESS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
#ifndef MOS_CW32_TICKLESS_MAX_SLEEP_MS
#define MOS_CW32_TICKLESS_MAX_SLEEP_MS 100u /* 小于硬件狗 2s 和 SysTick 24 位范围。 */
#endif
#if MOS_CW32_TICKLESS_MAX_SLEEP_MS < 1u || MOS_CW32_TICKLESS_MAX_SLEEP_MS > 100u
#error "MOS_CW32_TICKLESS_MAX_SLEEP_MS must be 1..100"
#endif
/* 调用者：板级启动代码；上下文：初始化阶段。
 * 配置 BTIM2 为 10kHz 自由运行时基并启动首个 SysTick 唤醒。
 */
void mos_cw32_tickless_init(void);
/* 由 SysTick ISR 调用；同步 BTIM2 实际经过时间，再恢复周期唤醒。 */
void mos_cw32_tickless_systick_isr(void);
/* 由内核 tickless idle hook 调用；临界区内编程唤醒并进入普通 Sleep。 */
void mos_cw32_tickless_idle(void);
/* 返回板级单调毫秒计数；只在 tickless 同步路径推进，允许 uint32 回绕。 */
uint32_t mos_cw32_tickless_now_ms(void);

#ifdef __cplusplus
}
#endif

#endif
