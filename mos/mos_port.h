/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_PORT_H
#define MOS_PORT_H

#include <stdint.h>
#include "mos_conf.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * ============================================================
 * MOS 移植层
 * ============================================================
 *
 * Cortex-M：默认 PRIMASK 内联临界区（见下方），无需额外 .c。
 * 非 ARM：mos_conf.h 设 MOS_PORT_ARCH_CUSTOM，板级实现：
 *   mos_critical_enter_save / mos_critical_exit_restore
 *
 * 钩子（mos_core.c 内 weak 或板级强符号覆盖）：
 *   mos_idle_hook      — mos_run 空闲时在临界状态下调用；BASEPRI 模式须用 mos_port_wfi()
 *   mos_progress_hook  — handler 完整返回后调用，可用于刷新硬件看门狗
 *   mos_trace_*        — 投递/分发/HSM 路径观察
 *   mos_port_prof_*    — MOS_ENABLE_PROF=1 时的 32-bit cycle 时钟（板级强符号）
 *   mos_on_overflow    — 队列满
 *   mos_on_assert      — MOS_ASSERT 失败
 *
 * SysTick 典型写法（tick 必须包裹在 isr_enter/exit 内，PREEMPT 下才能保证
 * tick 派生的调度只在最外层 mos_isr_exit() 离开临界后激活）：
 *   void SysTick_Handler(void) {
 *       mos_isr_enter();
 *       mos_tick_advance(1);   // 内部已关中断扫定时器并入队
 *       mos_isr_exit();
 *   }
 *
 * 不要在调用 tick_advance 外包一层临界区后再从其它 ISR 重入它。
 * 全局只应有一个 tick 源。
 *
 * BASEPRI 模式下，优先级数值小于 MOS_PORT_BASEPRI_PRIO 的 ISR 不得调用
 * 任何会进入临界区的 MOS 或 mos_common API；它们不受 MOS 临界区屏蔽。
 * ============================================================
 */

/* 包含 Cortex-M 的 PRIMASK 与 ARMv7-M+ BASEPRI 模式（保留原宏名以兼容旧配置）。 */
#define MOS_PORT_ARCH_ARM_PRIMASK  1
#define MOS_PORT_ARCH_CUSTOM       2

#ifndef MOS_PORT_ARCH
/* AC5（armcc）不定义 __ARM_ARCH_*，只定义 __TARGET_CPU_*，删掉这组宏会让
 * AC5 落到 CUSTOM 端口、只剩临界区声明，链接报 L6218E。 */
#if defined(__ARM_ARCH_6M__) || defined(__ARM_ARCH_7M__) || defined(__ARM_ARCH_7EM__) \
    || defined(__ARM_ARCH_8M_BASE__) || defined(__ARM_ARCH_8M_MAIN__) \
    || defined(__ARM_ARCH_8_1M_MAIN__) || defined(__CORTEX_M) \
    || defined(__TARGET_CPU_CORTEX_M0) || defined(__TARGET_CPU_CORTEX_M0PLUS) \
    || defined(__TARGET_CPU_CORTEX_M1) || defined(__TARGET_CPU_CORTEX_M3) \
    || defined(__TARGET_CPU_CORTEX_M4) || defined(__TARGET_CPU_CORTEX_M7) \
    || defined(__TARGET_CPU_CORTEX_M23) || defined(__TARGET_CPU_CORTEX_M33) \
    || defined(__TARGET_ARCH_6S_M) || defined(__TARGET_ARCH_7_M) || defined(__TARGET_ARCH_7E_M) \
    || (defined(__ARM_ARCH_PROFILE) && (__ARM_ARCH_PROFILE == 'M')) \
    || (defined(__ARM_ARCH_PROFILE__) && (__ARM_ARCH_PROFILE__ == 'M'))
#define MOS_PORT_ARCH MOS_PORT_ARCH_ARM_PRIMASK
#else
#define MOS_PORT_ARCH MOS_PORT_ARCH_CUSTOM
#endif
#endif

#if defined(__GNUC__) || defined(__clang__) || \
    (defined(__ARMCC_VERSION) && (__ARMCC_VERSION >= 6010050))
#define MOS_PORT_WEAK __attribute__((weak))
#elif defined(__ICCARM__) || defined(__CC_ARM) || defined(__ARMCC_VERSION)
#define MOS_PORT_WEAK __weak
#else
#define MOS_PORT_WEAK
#endif

#if defined(__ICCARM__) || defined(__IAR_SYSTEMS_ICC__)
#ifdef __cplusplus
}
#endif
#include <intrinsics.h>
#ifdef __cplusplus
extern "C" {
#endif
#endif

/* 位扫描：MOS_PORT_MSB32(x) 返回非零 x 的最高置位位号 0..31，用于就绪位图选最高优先级。
 * - 宿主 GCC/Clang 与 ARMv7-M 及以上有 CLZ 指令，分别使用 __builtin_clz / __CLZ / __clz
 * - Cortex-M0/M0+ 无 CLZ（builtin 会拉入 libgcc 慢速实现），改用 16 项半字节查表的可移植版本
 * - 可定义 MOS_PORT_MSB32_SOFT 强制使用可移植版本；CUSTOM 端口可直接定义 MOS_PORT_MSB32 覆盖
 */
#ifndef MOS_PORT_MSB32
#if (defined(__GNUC__) || defined(__clang__) || \
     (defined(__ARMCC_VERSION) && (__ARMCC_VERSION >= 6010050))) && !defined(MOS_PORT_MSB32_SOFT) && \
    (!defined(__arm__) || defined(__ARM_ARCH_7M__) || defined(__ARM_ARCH_7EM__) || \
     defined(__ARM_ARCH_8M_MAIN__) || defined(__ARM_ARCH_8_1M_MAIN__))
#define MOS_PORT_MSB32(x_) ((uint8_t)(31 - __builtin_clz((unsigned)(x_))))
#elif (defined(__ICCARM__) || defined(__IAR_SYSTEMS_ICC__)) && !defined(MOS_PORT_MSB32_SOFT) && \
      (defined(__ARM_ARCH_7M__) || defined(__ARM_ARCH_7EM__) || \
       defined(__ARM_ARCH_8M_MAIN__) || defined(__ARM_ARCH_8_1M_MAIN__))
#define MOS_PORT_MSB32(x_) ((uint8_t)(31u - (uint32_t)__CLZ((unsigned long)(x_))))
#elif defined(__CC_ARM) && !defined(MOS_PORT_MSB32_SOFT) && \
      (defined(__TARGET_ARCH_7_M) || defined(__TARGET_ARCH_7E_M) || \
       defined(__TARGET_CPU_CORTEX_M3) || defined(__TARGET_CPU_CORTEX_M4) || \
       defined(__TARGET_CPU_CORTEX_M7))
#define MOS_PORT_MSB32(x_) ((uint8_t)(31u - (uint32_t)__clz((unsigned int)(x_))))
#else
/* 高位优先逐级二分，最后 4 位查表；表只占 16 字节 ROM。 */
static inline uint8_t mos_port_msb32_soft(uint32_t x)
{
    static const uint8_t k_msb4[16] = { 0, 0, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3 };
    uint8_t n = 0u;

    if((x & 0xFFFF0000u) != 0u) { n = (uint8_t)(n + 16u); x >>= 16; }
    if((x & 0x0000FF00u) != 0u) { n = (uint8_t)(n + 8u);  x >>= 8; }
    if((x & 0x000000F0u) != 0u) { n = (uint8_t)(n + 4u);  x >>= 4; }
    return (uint8_t)(n + k_msb4[x & 0xFu]);
}
#define MOS_PORT_MSB32(x_) mos_port_msb32_soft((uint32_t)(x_))
#endif
#endif

typedef uintptr_t mos_crit_token_t;

#if MOS_PORT_ARCH == MOS_PORT_ARCH_ARM_PRIMASK

#define MOS_PORT_HAS_INLINE_CRIT 1

#define MOS_PORT_CRIT_PRIMASK 0
#define MOS_PORT_CRIT_BASEPRI 1

#ifndef MOS_PORT_CRIT_MODE
#define MOS_PORT_CRIT_MODE MOS_PORT_CRIT_PRIMASK
#endif

#if (MOS_PORT_CRIT_MODE != MOS_PORT_CRIT_PRIMASK) && \
    (MOS_PORT_CRIT_MODE != MOS_PORT_CRIT_BASEPRI)
#error "MOS_PORT_CRIT_MODE must be MOS_PORT_CRIT_PRIMASK or MOS_PORT_CRIT_BASEPRI"
#endif

#if MOS_PORT_CRIT_MODE == MOS_PORT_CRIT_BASEPRI

#if defined(__ARM_ARCH_6M__) || defined(__ARM_ARCH_8M_BASE__) || \
    defined(__TARGET_CPU_CORTEX_M0) || defined(__TARGET_CPU_CORTEX_M0PLUS) || \
    defined(__TARGET_CPU_CORTEX_M1) || defined(__TARGET_CPU_CORTEX_M23)
#error "BASEPRI is unavailable on Cortex-M0/M0+/M23; use MOS_PORT_CRIT_PRIMASK"
#endif

#ifndef MOS_PORT_NVIC_PRIO_BITS
#if defined(__NVIC_PRIO_BITS)
#define MOS_PORT_NVIC_PRIO_BITS __NVIC_PRIO_BITS
#else
#error "Define MOS_PORT_NVIC_PRIO_BITS for BASEPRI mode"
#endif
#endif

#if (MOS_PORT_NVIC_PRIO_BITS < 1) || (MOS_PORT_NVIC_PRIO_BITS > 8)
#error "MOS_PORT_NVIC_PRIO_BITS must be in range 1..8"
#endif

#ifndef MOS_PORT_BASEPRI_PRIO
#error "Define MOS_PORT_BASEPRI_PRIO for BASEPRI mode"
#else
#if (MOS_PORT_BASEPRI_PRIO < 1) || \
    (MOS_PORT_BASEPRI_PRIO >= (1u << MOS_PORT_NVIC_PRIO_BITS))
#error "MOS_PORT_BASEPRI_PRIO must be in range 1..(2^MOS_PORT_NVIC_PRIO_BITS-1)"
#endif
#endif

#define MOS_PORT_BASEPRI_VALUE \
    (((MOS_PORT_BASEPRI_PRIO) << (8u - (MOS_PORT_NVIC_PRIO_BITS))) & 0xFFu)

#ifndef MOS_PORT_CM7_R0P1_ERRATA
#define MOS_PORT_CM7_R0P1_ERRATA 0u
#endif

#if (MOS_PORT_CM7_R0P1_ERRATA != 0u) && (MOS_PORT_CM7_R0P1_ERRATA != 1u)
#error "MOS_PORT_CM7_R0P1_ERRATA must be 0 or 1"
#endif

#ifndef MOS_PORT_CHECK_ISR_PRIO
#define MOS_PORT_CHECK_ISR_PRIO 0u
#endif

#if (MOS_PORT_CHECK_ISR_PRIO != 0u) && (MOS_PORT_CHECK_ISR_PRIO != 1u)
#error "MOS_PORT_CHECK_ISR_PRIO must be 0 or 1"
#endif

#ifndef MOS_PORT_PRIO_VIOLATION
#define MOS_PORT_PRIO_VIOLATION() do { for(;;) { } } while(0)
#endif

#if MOS_PORT_CHECK_ISR_PRIO
/* 从 IPSR 定位异常优先级字节；线程态放行，固定高优先级异常或更高紧急度 IRQ 触发违例钩子。 */
static inline void mos_port_check_isr_prio(void)
{
    uint32_t exception;
    uint32_t priority_addr;
    uint8_t priority;

#if defined(__ICCARM__) || defined(__IAR_SYSTEMS_ICC__)
    exception = (uint32_t)__get_IPSR();
#elif defined(__CC_ARM)
    register uint32_t ipsr __asm("ipsr");
    exception = ipsr;
#else
    __asm__ volatile("mrs %0, ipsr" : "=r"(exception));
#endif

    if(exception == 0u)
    {
        return;
    }
    if(exception >= 16u)
    {
        priority_addr = 0xE000E400u + (exception - 16u);
    }
    else if(exception >= 4u)
    {
        priority_addr = 0xE000ED18u + (exception - 4u);
    }
    else
    {
        MOS_PORT_PRIO_VIOLATION();
        return;
    }

    priority = *(volatile const uint8_t *)(uintptr_t)priority_addr;
    if(priority < MOS_PORT_BASEPRI_VALUE)
    {
        MOS_PORT_PRIO_VIOLATION();
    }
}
#endif

#endif /* MOS_PORT_CRIT_MODE == MOS_PORT_CRIT_BASEPRI */

#if defined(__ICCARM__) || defined(__IAR_SYSTEMS_ICC__)
#if MOS_PORT_CRIT_MODE == MOS_PORT_CRIT_PRIMASK

static inline mos_crit_token_t mos_critical_enter_save(void)
{
    mos_crit_token_t saved = (mos_crit_token_t)__get_interrupt_state();
    __disable_interrupt();
    return saved;
}

static inline void mos_critical_exit_restore(mos_crit_token_t key)
{
    __set_interrupt_state((unsigned)key);
}

#else

static inline mos_crit_token_t mos_critical_enter_save(void)
{
    uint32_t old = (uint32_t)__get_BASEPRI();
#if MOS_PORT_CM7_R0P1_ERRATA
    uint32_t primask;
#endif

#if MOS_PORT_CHECK_ISR_PRIO
    mos_port_check_isr_prio();
#endif

#if MOS_PORT_CM7_R0P1_ERRATA
    primask = (uint32_t)__get_PRIMASK();
    __disable_interrupt();
    if(old == 0u || old > MOS_PORT_BASEPRI_VALUE)
    {
        __set_BASEPRI(MOS_PORT_BASEPRI_VALUE);
    }
    __DSB();
    __ISB();
    __set_PRIMASK(primask);
#else
    if(old == 0u || old > MOS_PORT_BASEPRI_VALUE)
    {
        __set_BASEPRI(MOS_PORT_BASEPRI_VALUE);
    }
    __DSB();
    __ISB();
#endif

    return (mos_crit_token_t)old;
}

static inline void mos_critical_exit_restore(mos_crit_token_t key)
{
    __set_BASEPRI((uint32_t)key);
}

#endif

/* BASEPRI 屏蔽的 pending IRQ 不能唤醒 WFI：先保存两种屏蔽状态，
 * 以 PRIMASK 暂时全屏蔽并清除 BASEPRI，WFI 后按原值恢复。
 */
#if MOS_PORT_CRIT_MODE == MOS_PORT_CRIT_PRIMASK
static inline void mos_port_wfi(void)
{
    __DSB();
    __WFI();
    __ISB();
}
#else
static inline void mos_port_wfi(void)
{
    uint32_t basepri = (uint32_t)__get_BASEPRI();
    uint32_t primask = (uint32_t)__get_PRIMASK();
    __disable_interrupt();
    __set_BASEPRI(0u);
    __DSB();
    __WFI();
    __ISB();
    __set_BASEPRI(basepri);
    __DSB();
    __ISB();
    __set_PRIMASK(primask);
}
#endif

#elif defined(__CC_ARM)

#if MOS_PORT_CRIT_MODE == MOS_PORT_CRIT_PRIMASK

static __inline mos_crit_token_t mos_critical_enter_save(void)
{
    uint32_t primask;
    __asm { mrs primask, PRIMASK }
    __disable_irq();
    __schedule_barrier();
    return (mos_crit_token_t)primask;
}

static __inline void mos_critical_exit_restore(mos_crit_token_t key)
{
    uint32_t primask = (uint32_t)key;
    __schedule_barrier();
    __asm { msr PRIMASK, primask }
}

#else

static __inline mos_crit_token_t mos_critical_enter_save(void)
{
    register uint32_t basepri_reg __asm("basepri");
    register uint32_t basepri_max_reg __asm("basepri_max");
#if MOS_PORT_CM7_R0P1_ERRATA
    register uint32_t primask_reg __asm("primask");
    uint32_t primask;
#endif
    uint32_t old = basepri_reg;

#if MOS_PORT_CHECK_ISR_PRIO
    mos_port_check_isr_prio();
#endif

#if MOS_PORT_CM7_R0P1_ERRATA
    primask = primask_reg;
    __disable_irq();
    basepri_max_reg = MOS_PORT_BASEPRI_VALUE;
    __dsb(0xF);
    __isb(0xF);
    primask_reg = primask;
#else
    basepri_max_reg = MOS_PORT_BASEPRI_VALUE;
    __dsb(0xF);
    __isb(0xF);
#endif

    __schedule_barrier();
    return (mos_crit_token_t)old;
}

static __inline void mos_critical_exit_restore(mos_crit_token_t key)
{
    register uint32_t basepri_reg __asm("basepri");
    __schedule_barrier();
    basepri_reg = (uint32_t)key;
}

#endif

/* BASEPRI 屏蔽的 pending IRQ 不能唤醒 WFI；暂时以 PRIMASK 屏蔽并清除 BASEPRI，
 * 醒来后恢复保存的 BASEPRI 和 PRIMASK。
 */
#if MOS_PORT_CRIT_MODE == MOS_PORT_CRIT_PRIMASK
static __inline void mos_port_wfi(void)
{
    __dsb(0xF);
    __asm { wfi }
    __isb(0xF);
}
#else
static __inline void mos_port_wfi(void)
{
    register uint32_t basepri_reg __asm("basepri");
    register uint32_t primask_reg __asm("primask");
    uint32_t basepri = basepri_reg;
    uint32_t primask = primask_reg;
    __disable_irq();
    basepri_reg = 0u;
    __dsb(0xF);
    __asm { wfi }
    __isb(0xF);
    basepri_reg = basepri;
    __dsb(0xF);
    __isb(0xF);
    primask_reg = primask;
}
#endif

#else

#if MOS_PORT_CRIT_MODE == MOS_PORT_CRIT_PRIMASK

static inline mos_crit_token_t mos_critical_enter_save(void)
{
    uint32_t primask;
    __asm__ volatile("mrs %0, primask\n\t"
                   "cpsid i"
                   : "=r"(primask)
                   :
                   : "memory");
    return (mos_crit_token_t)primask;
}

static inline void mos_critical_exit_restore(mos_crit_token_t key)
{
    uint32_t primask = (uint32_t)key;
    __asm__ volatile("msr primask, %0" : : "r"(primask) : "memory");
}

#else

static inline mos_crit_token_t mos_critical_enter_save(void)
{
    uint32_t old;
    uint32_t value = (uint32_t)MOS_PORT_BASEPRI_VALUE;
#if MOS_PORT_CM7_R0P1_ERRATA
    uint32_t primask;
#endif

#if MOS_PORT_CHECK_ISR_PRIO
    mos_port_check_isr_prio();
#endif

#if MOS_PORT_CM7_R0P1_ERRATA
    __asm__ volatile("mrs %0, basepri\n\t"
                     "mrs %1, primask\n\t"
                     "cpsid i\n\t"
                     "msr basepri_max, %2\n\t"
                     "dsb 0xF\n\t"
                     "isb 0xF\n\t"
                     "msr primask, %1"
                   : "=&r"(old), "=&r"(primask)
                   : "r"(value)
                   : "memory");
#else
    __asm__ volatile("mrs %0, basepri\n\t"
                     "msr basepri_max, %1\n\t"
                     "dsb 0xF\n\t"
                     "isb 0xF"
                   : "=&r"(old)
                   : "r"(value)
                   : "memory");
#endif

    return (mos_crit_token_t)old;
}

static inline void mos_critical_exit_restore(mos_crit_token_t key)
{
    uint32_t basepri = (uint32_t)key;
    __asm__ volatile("msr basepri, %0" : : "r"(basepri) : "memory");
}

#endif

/* BASEPRI 屏蔽的 pending IRQ 不能唤醒 WFI；暂时以 PRIMASK 屏蔽并清除 BASEPRI，
 * 醒来后恢复保存的 BASEPRI 和 PRIMASK。
 */
#if MOS_PORT_CRIT_MODE == MOS_PORT_CRIT_PRIMASK
static inline void mos_port_wfi(void)
{
    __asm__ volatile("dsb 0xF\n\twfi\n\tisb 0xF" : : : "memory");
}
#else
static inline void mos_port_wfi(void)
{
    uint32_t basepri;
    uint32_t primask;
    uint32_t zero = 0u;
    __asm__ volatile("mrs %0, basepri\n\t"
                     "mrs %1, primask\n\t"
                     "cpsid i\n\t"
                     "msr basepri, %2\n\t"
                     "dsb 0xF\n\t"
                     "wfi\n\t"
                     "isb 0xF\n\t"
                     "msr basepri, %0\n\t"
                     "dsb 0xF\n\t"
                     "isb 0xF\n\t"
                     "msr primask, %1"
                   : "=&r"(basepri), "=&r"(primask)
                   : "r"(zero)
                   : "memory");
}
#endif

#endif

#elif MOS_PORT_ARCH == MOS_PORT_ARCH_CUSTOM

#define MOS_PORT_HAS_INLINE_CRIT 0

mos_crit_token_t mos_critical_enter_save(void);
void mos_critical_exit_restore(mos_crit_token_t key);

#else
#error "MOS_PORT_ARCH must be MOS_PORT_ARCH_ARM_PRIMASK or MOS_PORT_ARCH_CUSTOM"
#endif

#if MOS_ENABLE_PROF
/* 高分辨剖析时钟（仅 MOS_ENABLE_PROF=1 时需要板级实现；无 weak 空实现）。
 * now：自由运行 32-bit cycle；单次 dispatch 用无符号差值，不必 64-bit。
 * cycles_per_us：如 SystemCoreClock/1000000，不得返回 0。
 * Cortex-M 典型读 DWT->CYCCNT；无 DWT 可用 32-bit 定时器 CNT。 */
uint32_t mos_port_prof_now(void);
uint32_t mos_port_prof_cycles_per_us(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* MOS_PORT_H */
