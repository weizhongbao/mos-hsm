/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_FAULT_RECORD_H
#define MOS_FAULT_RECORD_H

/*
 * ============================================================
 * MOS Common — 故障快照（.noinit 风格 RAM）
 * ============================================================
 *
 * 捕获路径不分配、不加锁、不依赖 CMSIS 头文件。Cortex-M 寄存器/复位
 * 仅在 .c 内按 ARM 架构宏分支读取（兼容 GCC/Clang/AC6/AC5/IAR）；
 * host/selftest 用 mos_fault_record_capture() 注入寄存器即可。
 *
 * 记录体含 IEEE CRC-32（需 MOS_COMMON_ENABLE_CRC）。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_FAULT_RECORD_MAGIC   0x46524B54u
#define MOS_FAULT_RECORD_VERSION 1u

#ifndef MOS_FAULT_STACK_WORDS
#define MOS_FAULT_STACK_WORDS 16u
#endif

typedef enum
{
    MOS_FAULT_REASON_HARD_FAULT = 1,
    MOS_FAULT_REASON_MEM_MANAGE,
    MOS_FAULT_REASON_BUS_FAULT,
    MOS_FAULT_REASON_USAGE_FAULT,
    MOS_FAULT_REASON_ASSERT,
    MOS_FAULT_REASON_WATCHDOG_STARVATION,
    MOS_FAULT_REASON_USER
} mos_fault_reason_t;

typedef struct
{
    uint32_t magic;                /* MOS_FAULT_RECORD_MAGIC */
    uint32_t version;              /* MOS_FAULT_RECORD_VERSION */
    uint32_t sequence;             /* 单调捕获序号 */
    mos_fault_reason_t reason;
    uint32_t r0, r1, r2, r3, r12;  /* 异常帧核心寄存器 */
    uint32_t lr, pc, xpsr;
    uint32_t exc_return;           /* ARM EXC_RETURN；host 路径可为 0 */
    uint32_t msp, psp;
    uint32_t cfsr, hfsr, mmfar, bfar; /* 故障状态/地址（ARM 上可读） */
    char     thread_name[16];
    char     watchdog_channel[16];
    char     assert_file[32];
    uint32_t assert_line;
    uint32_t user_code;
    uint32_t user_argument_a;
    uint32_t user_argument_b;
    uint32_t stack[MOS_FAULT_STACK_WORDS]; /* 可选栈尾快照 */
    uint32_t stack_count;
    uint32_t crc32;                /* 整记录 IEEE CRC-32 */
} mos_fault_record_t;

/* 可选：当前线程名；捕获后钩子（host 上常用于避免复位）。 */
typedef const char *(*mos_fault_record_thread_name_t)(void);
typedef void (*mos_fault_record_post_capture_t)(void);

#if MOS_COMMON_ENABLE_FAULT_RECORD

void mos_fault_record_init(void);                 /* 校验 .noinit 已有快照（magic+version+CRC）并更新有效标志；不清零记录区 */
int mos_fault_record_valid(void);                 /* magic+crc 有效则非 0 */
const mos_fault_record_t *mos_fault_record_get(void);
void mos_fault_record_clear(void);                /* 擦掉 magic，表示已消费 */

void mos_fault_record_set_hooks(mos_fault_record_thread_name_t name_provider,
                                mos_fault_record_post_capture_t post_capture);
/* 限制栈快照拷贝范围，防越界读。 */
void mos_fault_record_set_stack_bounds(const uint32_t *low,
                                       const uint32_t *high);

/*
 * 可移植捕获：regs_or_null 为 8 字异常帧
 * [r0,r1,r2,r3,r12,lr,pc,xpsr]，NULL 则只记 reason。
 * 非 ARM 主机上不会触发系统复位。
 */
void mos_fault_record_capture(mos_fault_reason_t reason,
                              const uint32_t *regs_or_null);

/* ARM HardFault 等：带 EXC_RETURN 与栈帧指针。 */
void mos_fault_record_capture_from_exception(uint32_t *stack_frame,
                                             uint32_t exc_return,
                                             mos_fault_reason_t reason);
void mos_fault_record_capture_assert(const char *file, int line);
void mos_fault_record_capture_user(uint32_t code, uint32_t argument_a,
                                   uint32_t argument_b);
void mos_fault_record_capture_watchdog(const char *channel_name);

/* 手写格式化为可日志字符串；返回写入长度（不含 NUL）。 */
size_t mos_fault_record_format(const mos_fault_record_t *record, char *buffer,
                               size_t size);

/*
 * HardFault 等入口：GCC/Clang/AC6 的 ARM Thumb 下生成 naked 汇编 + trampoline；
 * AC5 及其他平台回退为 C 包装函数调用 capture。不依赖 CMSIS 头。
 */
#ifdef __cplusplus
#define MOS_FAULT_LINKAGE_C extern "C"
#else
#define MOS_FAULT_LINKAGE_C
#endif

/* Clang / Arm Compiler 6 (armclang) 禁止在 naked 函数内使用带操作数的扩展汇编，
 * 故统一通过无操作数基础汇编跳转到带 reason 的 trampoline 函数。 */
#if (defined(__GNUC__) || defined(__clang__) || \
     (defined(__ARMCC_VERSION) && (__ARMCC_VERSION >= 6010050))) && \
    (defined(__arm__) || defined(__thumb__))
#if defined(__ARM_ARCH_6M__) || defined(__ARM_ARCH_8M_BASE__)
#define MOS_FAULT_HANDLER_DEFINE(handler_name, fault_reason)                   \
    MOS_FAULT_LINKAGE_C void handler_name##_mos_trampoline(                    \
        uint32_t *stack_frame, uint32_t exc_return) __attribute__((used));     \
    MOS_FAULT_LINKAGE_C void handler_name##_mos_trampoline(                    \
        uint32_t *stack_frame, uint32_t exc_return)                            \
    {                                                                          \
        mos_fault_record_capture_from_exception(                               \
            stack_frame, exc_return, (mos_fault_reason_t)(fault_reason));      \
    }                                                                          \
    MOS_FAULT_LINKAGE_C void handler_name(void) __attribute__((naked));        \
    MOS_FAULT_LINKAGE_C void handler_name(void)                                \
    {                                                                          \
        __asm__ volatile(                                                      \
            ".syntax unified\n"                                                \
            "mov r3, lr\n"                                                     \
            "movs r2, #4\n"                                                    \
            "tst r3, r2\n"                                                     \
            "beq 1f\n"                                                         \
            "mrs r0, psp\n"                                                    \
            "b 2f\n"                                                           \
            "1:\n"                                                             \
            "mrs r0, msp\n"                                                    \
            "2:\n"                                                             \
            "mov r1, lr\n"                                                     \
            "ldr r3, =" #handler_name "_mos_trampoline\n"                      \
            "bx r3\n");                                                       \
    }
#else
#define MOS_FAULT_HANDLER_DEFINE(handler_name, fault_reason)                   \
    MOS_FAULT_LINKAGE_C void handler_name##_mos_trampoline(                    \
        uint32_t *stack_frame, uint32_t exc_return) __attribute__((used));     \
    MOS_FAULT_LINKAGE_C void handler_name##_mos_trampoline(                    \
        uint32_t *stack_frame, uint32_t exc_return)                            \
    {                                                                          \
        mos_fault_record_capture_from_exception(                               \
            stack_frame, exc_return, (mos_fault_reason_t)(fault_reason));      \
    }                                                                          \
    MOS_FAULT_LINKAGE_C void handler_name(void) __attribute__((naked));        \
    MOS_FAULT_LINKAGE_C void handler_name(void)                                \
    {                                                                          \
        __asm__ volatile(                                                      \
            ".syntax unified\n"                                                \
            "tst lr, #4\n"                                                     \
            "beq 1f\n"                                                         \
            "mrs r0, psp\n"                                                    \
            "b 2f\n"                                                           \
            "1:\n"                                                             \
            "mrs r0, msp\n"                                                    \
            "2:\n"                                                             \
            "mov r1, lr\n"                                                     \
            "b " #handler_name "_mos_trampoline\n");                           \
    }
#endif
#else
#define MOS_FAULT_HANDLER_DEFINE(handler_name, fault_reason)                   \
    void handler_name(void)                                                    \
    {                                                                          \
        mos_fault_record_capture_from_exception(NULL, 0u, (fault_reason));     \
    }
#endif

#endif /* MOS_COMMON_ENABLE_FAULT_RECORD */

#ifdef __cplusplus
}
#endif

#endif /* MOS_FAULT_RECORD_H */
