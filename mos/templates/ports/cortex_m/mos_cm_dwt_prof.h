/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_CM_DWT_PROF_H
#define MOS_CM_DWT_PROF_H

/*
 * ============================================================
 * Cortex-M3 / M4（及带 DWT 的 ARMv7-M / ARMv8-M Mainline）
 * 可选 DWT->CYCCNT 耗时剖析参考头（供 MOS_ENABLE_PROF=1 使用）
 * ============================================================
 *
 * - 直接访问架构固定 CoreSight 寄存器地址，不依赖厂商 CMSIS 头文件。
 * - Cortex-M0 / M0+ / M1 / M23 不具备 DWT->CYCCNT，请改用芯片通用定时器。
 * - 使用方式：
 *     1. 在 mos_conf.h（或外部配置头）开启 MOS_ENABLE_PROF=1。
 *     2. 在启动阶段调用 mos_cm_dwt_prof_init()（返回 false 表示芯片裁剪了 CYCCNT）。
 *     3. 在**唯一一个**板级 .c 文件中定义 MOS_CM_DWT_PROF_IMPLEMENTATION 并提供时钟频率：
 *          #define MOS_CM_DWT_PROF_IMPLEMENTATION
 *          #define MOS_CM_DWT_CPU_HZ 72000000u  // 或改为 extern uint32_t SystemCoreClock; 配合 MOS_CM_DWT_CPU_HZ SystemCoreClock
 *          #include "mos.h"
 *          #include "mos_cm_dwt_prof.h"
 *     4. 若用于需要解锁 DWT->LAR 的 Cortex-M7，可额外定义 MOS_CM_DWT_UNLOCK_LAR=1u。
 * ============================================================
 */

#include <stdbool.h>
#include <stdint.h>

#if defined(__ARM_ARCH_6M__) || defined(__ARM_ARCH_8M_BASE__) || \
    defined(__TARGET_ARCH_6S_M) || defined(__TARGET_CPU_CORTEX_M0) || \
    defined(__TARGET_CPU_CORTEX_M0PLUS) || defined(__TARGET_CPU_CORTEX_M1) || \
    defined(__TARGET_CPU_CORTEX_M23)
#error "DWT->CYCCNT is unavailable on Cortex-M0/M0+/M1/M23; use a hardware timer instead"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_CM_DEMCR_ADDR      ((uintptr_t)0xE000EDFCu)
#define MOS_CM_DWT_CTRL_ADDR   ((uintptr_t)0xE0001000u)
#define MOS_CM_DWT_CYCCNT_ADDR ((uintptr_t)0xE0001004u)
#define MOS_CM_DWT_LAR_ADDR    ((uintptr_t)0xE0001FB0u)

#define MOS_CM_DEMCR_TRCENA_BIT    ((uint32_t)1u << 24)
#define MOS_CM_DWT_CYCCNTENA_BIT   ((uint32_t)1u << 0)
#define MOS_CM_DWT_NOCYCCNT_BIT    ((uint32_t)1u << 25)
#define MOS_CM_DWT_LAR_UNLOCK_KEY  ((uint32_t)0xC5ACCE55u)

#ifndef MOS_CM_DWT_UNLOCK_LAR
#define MOS_CM_DWT_UNLOCK_LAR 0u
#endif

static inline bool mos_cm_dwt_prof_init(void)
{
    volatile uint32_t *demcr = (volatile uint32_t *)MOS_CM_DEMCR_ADDR;
    volatile uint32_t *ctrl = (volatile uint32_t *)MOS_CM_DWT_CTRL_ADDR;
    volatile uint32_t *cyccnt = (volatile uint32_t *)MOS_CM_DWT_CYCCNT_ADDR;
#if MOS_CM_DWT_UNLOCK_LAR
    volatile uint32_t *lar = (volatile uint32_t *)MOS_CM_DWT_LAR_ADDR;
#endif

    *demcr |= MOS_CM_DEMCR_TRCENA_BIT;
    if((*ctrl & MOS_CM_DWT_NOCYCCNT_BIT) != 0u)
    {
        return false;
    }
#if MOS_CM_DWT_UNLOCK_LAR
    *lar = MOS_CM_DWT_LAR_UNLOCK_KEY;
#endif
    *cyccnt = 0u;
    *ctrl |= MOS_CM_DWT_CYCCNTENA_BIT;
    return true;
}

static inline uint32_t mos_cm_dwt_prof_now(void)
{
    return *(volatile const uint32_t *)MOS_CM_DWT_CYCCNT_ADDR;
}

#ifdef MOS_CM_DWT_PROF_IMPLEMENTATION
#ifndef MOS_CM_DWT_CPU_HZ
#error "Define MOS_CM_DWT_CPU_HZ (e.g. 72000000u or SystemCoreClock) before including mos_cm_dwt_prof.h with MOS_CM_DWT_PROF_IMPLEMENTATION"
#endif

uint32_t mos_port_prof_now(void)
{
    return mos_cm_dwt_prof_now();
}

uint32_t mos_port_prof_cycles_per_us(void)
{
    uint32_t mhz = (uint32_t)(MOS_CM_DWT_CPU_HZ) / 1000000u;
    return (mhz > 0u) ? mhz : 1u;
}
#endif /* MOS_CM_DWT_PROF_IMPLEMENTATION */

#ifdef __cplusplus
}
#endif

#endif /* MOS_CM_DWT_PROF_H */
