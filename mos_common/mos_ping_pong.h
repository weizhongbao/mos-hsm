/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_PING_PONG_H
#define MOS_PING_PONG_H

/*
 * ============================================================
 * MOS Common — DMA 双半区 ping-pong 缓冲
 * ============================================================
 *
 * 用途：循环 DMA 半传输(HT)/传输完成(TC) 或软件切换 DMA 目标地址。
 * 连续 memory 为 2 × half_size_bytes；半区状态 FREE → READY → HELD → FREE。
 *
 * 并发契约：
 *   - 单一生产者（通常 DMA ISR）：mark_ready / swap_from_isr
 *   - 单一消费者（通常 AO）：acquire_ready → 处理 → release
 *   - 默认优先使用可覆写的临界区钩子 MOS_PP_CRIT_ENTER/MOS_PP_CRIT_EXIT；
 *     GCC/Clang（具备 32 位硬件原子时）使用 __atomic_*（CAS/exchange）；
 *     ARMCC5 / Cortex-M0 无原子内建时自动退回 PRIMASK 关中断保护
 *
 * 裁剪：MOS_COMMON_ENABLE_PING_PONG。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 可在包含本头前自定义 MOS_PP_CRIT_ENTER(key_) / MOS_PP_CRIT_EXIT(key_) 临界区保护。 */
#if !defined(MOS_PP_CRIT_ENTER) && !defined(MOS_PP_CRIT_EXIT)
#if defined(__CC_ARM)
#define MOS_PP_CRIT_ENTER(key_) uint32_t key_ = (uint32_t)__disable_irq(); MOS_COMMON_MEMORY_BARRIER()
#define MOS_PP_CRIT_EXIT(key_)  do { MOS_COMMON_MEMORY_BARRIER(); if((key_) == 0u) { __enable_irq(); } } while(0)
#elif defined(__ICCARM__)
#include <intrinsics.h>
#define MOS_PP_CRIT_ENTER(key_) uint32_t key_ = (uint32_t)__get_PRIMASK(); __disable_interrupt(); MOS_COMMON_MEMORY_BARRIER()
#define MOS_PP_CRIT_EXIT(key_)  do { MOS_COMMON_MEMORY_BARRIER(); __set_PRIMASK(key_); } while(0)
#elif (defined(__GNUC__) || defined(__clang__) || \
       (defined(__ARMCC_VERSION) && (__ARMCC_VERSION >= 6010050))) && \
      (defined(__ARM_ARCH_6M__) || defined(__ARM_ARCH_8M_BASE__))
#define MOS_PP_CRIT_ENTER(key_) uint32_t key_; __asm__ volatile ("mrs %0, primask\n\tcpsid i" : "=r"(key_) : : "memory")
#define MOS_PP_CRIT_EXIT(key_)  __asm__ volatile ("msr primask, %0" : : "r"(key_) : "memory")
#endif
#endif

#define MOS_PING_PONG_FREE  0u /* 可写（DMA/生产者可占） */
#define MOS_PING_PONG_READY 1u /* 已填满，等待消费者 */
#define MOS_PING_PONG_HELD  2u /* 消费者持有处理中 */

typedef struct
{
    uint8_t         *memory;            /* 连续两半区；DEFINE/init 绑定 */
    uint32_t         half_size_bytes;   /* 单半区字节数 */
    volatile uint32_t half_state[2];    /* FREE/READY/HELD */
    volatile uint32_t ready_sequence[2];/* 发布序号，按序交付 READY */
    uint32_t         next_sequence;     /* 下一发布序号；仅生产者写 */
    volatile uint32_t overrun_count;    /* 覆盖非 FREE 半区次数 */
    uint32_t         held_half;         /* 消费者当前 HELD 半区 */
    uint32_t         dma_half;          /* 软件切换 DMA 当前写入半区 */
} mos_ping_pong_t;

/*
 * 静态定义控制块 + 对齐存储（2 × elements_per_half 个元素）。
 *   MOS_PING_PONG_DEFINE(g_adc, uint16_t, 128);
 */
#define MOS_PING_PONG_DEFINE(name_, type_, elements_per_half_)                 \
    static union                                                               \
    {                                                                          \
        uintptr_t align;                                                       \
        type_     elems[2u * (elements_per_half_)];                            \
    } name_##_storage;                                                         \
    static mos_ping_pong_t name_ = {                                           \
        (uint8_t *)(void *)name_##_storage.elems,                              \
        (uint32_t)(sizeof(type_) * (uint32_t)(elements_per_half_)),            \
        {MOS_PING_PONG_FREE, MOS_PING_PONG_FREE},                              \
        {0u, 0u},                                                              \
        0u,                                                                    \
        0u,                                                                    \
        0u,                                                                    \
        0u                                                                     \
    }

#if MOS_COMMON_ENABLE_PING_PONG

/* 运行时绑定连续 2×half_size_bytes 内存；也可只用 DEFINE 宏跳过 init。 */
bool mos_ping_pong_init(mos_ping_pong_t *pp, void *memory,
                        uint32_t half_size_bytes);
/* 半区状态与序号清零；不释放 memory。 */
void mos_ping_pong_reset(mos_ping_pong_t *pp);

void *mos_ping_pong_dma_area(mos_ping_pong_t *pp); /* 整块基址（两半区） */
uint32_t mos_ping_pong_half_size_bytes(const mos_ping_pong_t *pp);
void *mos_ping_pong_current_dma_target(mos_ping_pong_t *pp); /* dma_half 半区 */

/* 生产者（ISR）：标记半区就绪；覆盖非 FREE 时累加 overrun_count。 */
void mos_ping_pong_mark_ready(mos_ping_pong_t *pp, uint32_t half_index);

/* 生产者（ISR）：标记当前 DMA 半区完成，切到另一半，返回新目标地址。 */
void *mos_ping_pong_swap_from_isr(mos_ping_pong_t *pp);

/* 消费者（AO）：按 ready_sequence 领取最早 READY 半区；成功 *data 指向半区。 */
bool mos_ping_pong_acquire_ready(mos_ping_pong_t *pp, void **data);

/* 消费者（AO）：释放当前 HELD；若 ISR 已重发 READY 则 CAS 失败并保留。 */
void mos_ping_pong_release(mos_ping_pong_t *pp);

uint32_t mos_ping_pong_overrun_count(const mos_ping_pong_t *pp);

#endif /* MOS_COMMON_ENABLE_PING_PONG */

#ifdef __cplusplus
}
#endif

#endif /* MOS_PING_PONG_H */
