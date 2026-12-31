/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_HEAP_H
#define MOS_HEAP_H

/*
 * MOS 变长内存堆
 *
 * 设计目标：
 * - 堆控制块和存储区均由调用方提供，不占用隐式全局 RAM
 * - 支持多个相互独立的堆实例
 * - 使用首个适配、块拆分和相邻空闲块合并
 * - 各公开操作内部的堆元数据访问受 MOS 临界区保护；realloc 扩容慢路径会在
 *   临界区外拷贝数据，同一指针的并发操作须由调用方所有权约定排除
 * - alloc/free/realloc/统计在临界区遍历并校验完整块链；alloc 即使找到适配块
 *   仍遍历到链尾以发现后续损坏，因此中断延迟随块数线性增长
 * - 提供容量、碎片和错误统计，便于定位现场内存问题
 *
 * 与 mos_pool 的区别：
 * - mos_pool 分配固定大小块，时间更可预测，优先用于 ISR/高频路径
 * - mos_heap 支持变长块，但分配、释放和统计均可能线性扫描整个堆
 *
 * mos_heap 不会自行调用系统 malloc，也不会隐式创建默认堆。虽然接口
 * 使用 MOS 临界区保护，但不建议在 ISR 中调用，以免线性扫描拉长关中断时间。
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 返回地址的对齐字节数。32 位目标默认 4 字节，64 位目标默认 8 字节。 */
#ifndef MOS_HEAP_ALIGN
#if UINTPTR_MAX > UINT32_MAX
#define MOS_HEAP_ALIGN 8u
#else
#define MOS_HEAP_ALIGN 4u
#endif
#endif

#if (MOS_HEAP_ALIGN != 4u) && (MOS_HEAP_ALIGN != 8u)
#error "MOS_HEAP_ALIGN must be 4 or 8"
#endif

/* 将静态存储区容量向上取整到堆对齐边界。 */
#define MOS_HEAP_STORAGE_BYTES(size_) \
    ((((uint32_t)(size_)) + (uint32_t)(MOS_HEAP_ALIGN - 1u)) & \
     ~(uint32_t)(MOS_HEAP_ALIGN - 1u))

typedef struct mos_heap_s {
    uint8_t  *mem;                    /* 调用方提供的堆存储区起始地址 */
    uint16_t  total_size;             /* 实际纳入管理的总字节数，含块头 */
    uint16_t  min_ever_free;          /* 初始化以来空闲 payload 的历史最低值 */
    uint32_t  allocation_failures;    /* 容量不足、尺寸非法等失败次数，饱和计数 */
    uint32_t  invalid_operations;     /* 非法指针、重复释放等拒绝次数，饱和计数 */
    uint32_t  corruption_count;       /* 遍历时检测到块链损坏的次数，饱和计数 */
    bool      initialized;            /* 已通过 mos_heap_init 完成初始化 */
} mos_heap_t;

typedef struct mos_heap_stats_s {
    uint16_t total_size;               /* 堆总字节数，包含所有块头开销 */
    uint16_t free_size;                /* 当前所有空闲块 payload 字节数之和 */
    uint16_t min_ever_free;            /* 历史最小空闲 payload 字节数 */
    uint16_t largest_free_block;       /* 当前最大连续可分配 payload 字节数 */
    uint16_t block_count;              /* 当前物理块总数，包括占用块和空闲块 */
    uint16_t free_block_count;         /* 当前空闲物理块数量 */
    uint32_t allocation_failures;      /* 累计分配失败次数，达到上限后饱和 */
    uint32_t invalid_operations;       /* 累计非法操作次数，达到上限后饱和 */
    uint32_t corruption_count;         /* 累计损坏检测次数，达到上限后饱和 */
} mos_heap_stats_t;

/*
 * 静态定义一个堆控制块及其配套存储区。
 * 存储区额外保留 MOS_HEAP_ALIGN - 1 字节，初始化时再选择对齐起点，
 * 因而不依赖目标平台对 uintptr_t 或 uint64_t 的自然对齐规则。
 * 定义后仍须在启动阶段调用 MOS_HEAP_INIT(name_)。
 */
#define MOS_HEAP_DEF(name_, size_)                                                   \
    static union { uintptr_t align;                                                  \
                   char size_le_u16[((uint32_t)(size_) <= (uint32_t)UINT16_MAX) ?    \
                                    1 : -1];                                         \
                   uint8_t bytes[MOS_HEAP_STORAGE_BYTES(size_) +                     \
                                 (MOS_HEAP_ALIGN - 1u)];                             \
    } name_##_storage = { 0u };                                                      \
    static mos_heap_t name_

/* 初始化由 MOS_HEAP_DEF 创建的堆。 */
#define MOS_HEAP_INIT(name_)                                                         \
    mos_heap_init(&(name_),                                                          \
                  (void *)(uintptr_t)((((uintptr_t)(void *)(name_##_storage).bytes) +\
                                        (MOS_HEAP_ALIGN - 1u)) &                     \
                                       ~((uintptr_t)MOS_HEAP_ALIGN - 1u)),            \
                  ((sizeof((name_##_storage).bytes) -                                \
                    (MOS_HEAP_ALIGN - 1u)) > UINT16_MAX) ?                           \
                      (uint32_t)UINT16_MAX :                                         \
                      (uint32_t)(sizeof((name_##_storage).bytes) -                   \
                                 (MOS_HEAP_ALIGN - 1u)))

/* 可变长堆 API：
 * - 调用者提供 heap 与存储区，生命周期覆盖所有分配指针；reset 会使旧指针失效
 * - 内部通过 MOS 临界区保护堆元数据；调用上下文仍须符合目标 port 的 ISR 限制
 * - 所有容量以字节计；分配指针按 MOS_HEAP_ALIGN 对齐，失败返回 NULL
 * - init 对非法尺寸/参数返回 false；查询失败按各接口约定返回 0/false
 */
bool mos_heap_init(mos_heap_t *heap, void *mem, uint32_t size);
/* 清空整个堆。调用前必须确保不存在仍被使用的旧指针。 */
bool mos_heap_reset(mos_heap_t *heap);
/* 分配 size 字节，返回按 MOS_HEAP_ALIGN 对齐的地址；失败返回 NULL。 */
void *mos_heap_alloc(mos_heap_t *heap, uint32_t size);
/* 分配 count * size 字节并清零；乘法溢出或空间不足时返回 NULL。 */
void *mos_heap_calloc(mos_heap_t *heap, uint32_t count, uint32_t size);
/* 调整已分配块大小；失败时原块及其内容保持有效。 */
void *mos_heap_realloc(mos_heap_t *heap, void *ptr, uint32_t new_size);
/* 释放当前堆中的已分配块；非法指针或重复释放返回 false。 */
bool mos_heap_free(mos_heap_t *heap, void *ptr);
/* 判断 ptr 是否为已分配块起点；扫描发现块链损坏时累计 corruption_count。 */
bool mos_heap_owns(mos_heap_t *heap, const void *ptr);
/* 返回块实际可用字节数；非法、已释放或块链损坏时返回 0。 */
uint16_t mos_heap_usable_size(mos_heap_t *heap, const void *ptr);
/*
 * 获取一致的堆状态快照；检测到块链损坏时返回 false，并累计 corruption_count。
 * 失败时当前测量字段全部清零，累计统计字段仍返回有效值。
 */
bool mos_heap_stats_snapshot(mos_heap_t *heap, mos_heap_stats_t *stats);
/* 返回当前全部空闲 payload 字节数；堆无效或损坏时返回 0。 */
uint16_t mos_heap_free_size(mos_heap_t *heap);
/* 返回当前最大连续空闲 payload 字节数；可与 free_size 对比判断碎片。 */
uint16_t mos_heap_largest_free(mos_heap_t *heap);
/* 返回初始化以来的最小空闲 payload 字节数。 */
uint16_t mos_heap_min_ever_free(const mos_heap_t *heap);

#ifdef __cplusplus
}
#endif

#endif /* MOS_HEAP_H */
