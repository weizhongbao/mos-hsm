/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_RING_H
#define MOS_RING_H

/*
 * ============================================================
 * MOS Common — 无锁 SPSC 固定元素环形队列
 * ============================================================
 *
 * 典型用法：UART/SPI/ADC ISR 做唯一生产者，对应 AO 做唯一消费者。
 * 不分配堆，存储由调用方提供。
 *
 * 并发契约（必须遵守，否则会丢数据或读到半写入元素）：
 *   - 同一队列只能有一个生产者、一个消费者
 *   - 生产者只调用 push；消费者只调用 pop / peek / count / free
 *   - overflow_count 仅由生产者在 push 失败时更新
 *   - reset / init 必须在双方都停机时调用（例如初始化或重配波特率前）
 *   - 多个 ISR 不能写同一队列；需要汇合时在各自 ISR 写各自队列
 *
 * 序号模型：
 *   head/tail 是单调递增的 uint16 发布序号，用无符号减法得到已用数量，
 *   自然回绕。槽下标 = 序号 & (capacity - 1)。
 *   capacity 必须是 2 的幂（1..32768）：uint16 序号在 65536 处回绕，
 *   只有 2 的幂才能与按位掩码一一对应。非 2 的幂会在回绕后写到错误槽。
 *   满队条件： (head - tail) >= capacity，空队：head == tail。
 *
 * 内存序：push 先写槽再发布 head；pop 先读槽再发布 tail。中间插入
 * MOS_COMMON_MEMORY_BARRIER()，阻止编译器重排。单核 MCU 足够；
 * 多核需换成硬件屏障。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t          *storage;        /* 调用方提供的 capacity * element_size 字节区 */
    uint16_t          capacity;       /* 可保存的元素数量，必须是 2 的幂，1..32768 */
    uint16_t          element_size;   /* 每个元素的字节数，必须 > 0 */
    volatile uint16_t head;           /* 下一写入序号；仅 producer 写 */
    volatile uint16_t tail;           /* 下一读取序号；仅 consumer 写 */
    uint32_t          overflow_count; /* push 满队失败次数，饱和到 UINT32_MAX */
} mos_ring_t;

/* 计算 type_ 元素、capacity_ 个槽所需的存储字节数。 */
#define MOS_RING_STORAGE_BYTES(type_, capacity_) \
    ((uint32_t)sizeof(type_) * (uint32_t)(capacity_))

/* 编译期/运行期共用：容量为 1、2、4、…、32768。 */
#define MOS_RING_CAPACITY_OK(capacity_) \
    (((capacity_) >= 1u) && ((uint32_t)(capacity_) <= 0x8000u) && \
     ((((uint32_t)(capacity_)) & ((uint32_t)(capacity_) - 1u)) == 0u))

/*
 * 静态定义队列控制块及对齐后的存储。
 * 展开后得到 name_（mos_ring_t）和 name__storage，已按 uintptr_t 对齐。
 * capacity_ 必须是 2 的幂，否则编译失败。
 *
 *   MOS_RING_DEF(g_uart_rx, uint8_t, 128);
 *   (void)mos_ring_push(&g_uart_rx, &ch);   // ISR
 *   (void)mos_ring_pop(&g_uart_rx, &ch);    // AO
 */
#define MOS_RING_DEF(name_, type_, capacity_)                                      \
    typedef char name_##_capacity_must_be_power_of_two[                            \
        MOS_RING_CAPACITY_OK(capacity_) ? 1 : -1];                                 \
    static union { uintptr_t align;                                                \
                   uint8_t bytes[MOS_RING_STORAGE_BYTES(type_, capacity_)];        \
    } name_##_storage = { 0u };                                                    \
    static mos_ring_t name_ = { name_##_storage.bytes, (uint16_t)(capacity_),      \
                                (uint16_t)sizeof(type_), 0u, 0u, 0u }

#if MOS_COMMON_ENABLE_RING

/* 绑定外部存储。失败时不修改 *ring。capacity 必须是 2 的幂，范围 1..32768。 */
bool mos_ring_init(mos_ring_t *ring, void *storage,
                   uint16_t capacity, uint16_t element_size);

/* 清空序号和溢出计数；不擦存储内容。双方必须已停机。 */
void mos_ring_reset(mos_ring_t *ring);

/* 入队一份 element_size 字节。满队返回 false 并累加 overflow_count。 */
bool mos_ring_push(mos_ring_t *ring, const void *element);

/* 出队到 element。空队返回 false，不改 *element。 */
bool mos_ring_pop(mos_ring_t *ring, void *element);

/* 复制队头但不消费。空队返回 false。 */
bool mos_ring_peek(const mos_ring_t *ring, void *element);

uint16_t mos_ring_count(const mos_ring_t *ring);           /* 当前元素数 */
uint16_t mos_ring_free(const mos_ring_t *ring);            /* 还能 push 几个 */
uint32_t mos_ring_overflow_count(const mos_ring_t *ring);  /* 满队失败累计 */

#endif /* MOS_COMMON_ENABLE_RING */

#ifdef __cplusplus
}
#endif

#endif /* MOS_RING_H */
