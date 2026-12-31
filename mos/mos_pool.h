/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_POOL_H
#define MOS_POOL_H

/*
 * MOS 固定块内存池
 *
 * 设计目标：
 * - 完全静态分配，不依赖系统堆
 * - 适合事件 payload、协议帧、零拷贝缓存等固定大小对象
 * - 与 MOS 的浅拷贝事件模型配合使用：evt->ptr 可直接指向池内对象
 * - alloc/free 走 MOS 临界区，ISR 与任务可并发使用同一池
 *
 * 位图约定：
 * - bit=0 表示该块空闲（静态零初始化即可分配）
 * - bit=1 表示该块已占用
 * - 所有接口都以”整块”为单位分配和释放
 *
 * 用法举例：
 *
 *   // 1. 静态定义一个池（宏展开后生成全局变量）
 *   MOS_POOL_DEF(g_evt_pool, 32, 8);
 *   // → 展开为 mos_pool_t g_evt_pool，含 8 块 × 32B 的存储区
 *
 *   // 2. 从池中分配
 *   void *buf = mos_pool_alloc(&g_evt_pool);
 *   if (buf == NULL) {
 *       // 池已耗尽，需要等前面的块被释放
 *       return;
 *   }
 *
 *   // 3. 归还
 *   mos_pool_free(&g_evt_pool, buf);
 *
 *   // 4. 调试时查询池状态
 *   uint16_t free = mos_pool_free_count(&g_evt_pool);  // 还剩几块可用
 *   uint16_t cap  = mos_pool_capacity(&g_evt_pool);    // 总共多少块
 *
 *   // 5. 需要自己管理内存布局时的手动初始化写法
 *   static uint8_t g_buf[4 * 64];
 *   static uint8_t g_bitmap[1];  // 4 块只需 1 字节
 *   static mos_pool_t g_manual_pool;
 *   mos_pool_init(&g_manual_pool, g_buf, g_bitmap, 64, 4);
 */

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 宏定义池按本机指针/函数指针/uint64_t/double 的自然对齐分配。
 * 不保证编译器扩展的超对齐类型；手动 init 可管理纯字节块，类型对齐由调用方保证。 */
typedef union mos_pool_align_u {
    void *ptr;
    void (*fn)(void);
    uint64_t u64;
    double real;
} mos_pool_align_t;
typedef struct mos_pool_align_probe_s {
    char byte;
    mos_pool_align_t value;
} mos_pool_align_probe_t;
/* offsetof 展开含指针强转，在严格 C 的数组边界上下文里不是可靠的整数常量表达式
 * （armclang #28 就是这么来的）；GNU/clang/ARM 编译器走 __alignof__ 直取整数常量。
 * 两路取值相同：探测结构成员 value 的偏移即最大对齐。 */
#if defined(__GNUC__) || defined(__clang__) || defined(__CC_ARM) || defined(__ARMCC_VERSION)
#define MOS_POOL_ALIGNMENT __alignof__(mos_pool_align_t)
#else
#define MOS_POOL_ALIGNMENT offsetof(mos_pool_align_probe_t, value)
#endif
#define MOS_POOL_BLOCK_BYTES(size_) \
    ((((size_t)(size_) + MOS_POOL_ALIGNMENT - 1u) / MOS_POOL_ALIGNMENT) * MOS_POOL_ALIGNMENT)
typedef char mos_pool_link_alignment_check[
    (MOS_POOL_ALIGNMENT >= sizeof(uint16_t)) ? 1 : -1];

/* 计算保存 num_blocks_ 个块状态所需的位图字节数。 */
#define MOS_POOL_BITMAP_BYTES(num_blocks_) \
    ((uint16_t)((((uint16_t)(num_blocks_)) + 7u) / 8u))

typedef struct mos_pool_s {
    uint8_t  *mem;         /* 调用方持有的数据区；每块间距 block_size 字节 */
    uint8_t  *bitmap;      /* 调用方持有的位图；每位对应一块，0=空闲，1=占用 */
    uint16_t  block_size;  /* 实际块间距，单位字节；由 init/定义宏设置 */
    uint16_t  num_blocks;  /* 块总数；由 init/定义宏设置 */
    uint16_t  next_fresh;  /* 下一个从未分配块的索引 */
    uint16_t  free_head;   /* 空闲链表头：块号加一，0 表示空 */
    uint16_t  used;        /* 当前已占用块数 */
} mos_pool_t;

/* 静态定义一个池对象及其配套存储区；零初始化后直接可分配。
 * block_size 向上取整为实际块间距，block_size() 返回取整后的可用字节数。
 * 适合放在全局或静态上下文里，避免手工分配对齐和位图空间。
 */
#define MOS_POOL_DEF(name_, block_size_, num_blocks_)                         \
    static union { mos_pool_align_t align;                                    \
        uint8_t bytes[MOS_POOL_BLOCK_BYTES(block_size_) * (size_t)(num_blocks_) + \
        0u * sizeof(char[                                                     \
        ((block_size_) > 0 && (block_size_) <= UINT16_MAX &&                    \
         MOS_POOL_BLOCK_BYTES(block_size_) <= UINT16_MAX &&                    \
         (num_blocks_) > 0 && (num_blocks_) <= UINT16_MAX &&                   \
         (size_t)(num_blocks_) <= SIZE_MAX / MOS_POOL_BLOCK_BYTES(block_size_)) ? 1 : -1])]; \
    } name_##_storage = { { 0 } };                                             \
    static uint8_t name_##_bitmap[MOS_POOL_BITMAP_BYTES(num_blocks_)];          \
    /* 初始化器必须直接用 storage.bytes：中间 const 指针再被引用属于"读对象值"，
     * 不是地址常量，armclang 会报 #28（GCC 放松所以宿主自测发现不了）。 */ \
    static mos_pool_t name_ = { name_##_storage.bytes, name_##_bitmap,           \
        (uint16_t)MOS_POOL_BLOCK_BYTES(block_size_), (uint16_t)(num_blocks_),     \
        0u, 0u, 0u }

/* 固定块池 API：
 * - 调用者提供控制块、数据区和位图，并保证三者在使用期间有效
 * - 任务/ISR 可并发使用同一池：alloc/free 内部走 MOS 临界区
 * - init 成功返回 true；分配成功返回块首地址，失败返回 NULL
 * - block_size 至少 sizeof(uint16_t)，供空闲块保存侵入式链表链接；
 *   num_blocks 必须非零；bitmap 至少 MOS_POOL_BITMAP_BYTES(num_blocks) 字节
 */
bool mos_pool_init(mos_pool_t *pool, void *mem, uint8_t *bitmap,
                   uint16_t block_size, uint16_t num_blocks);
/* 重置池状态，所有块恢复为空闲；必须确保不存在在用块/并发用户。 */
void mos_pool_reset(mos_pool_t *pool);
/* 分配一个空闲块，失败返回 NULL。 */
void *mos_pool_alloc(mos_pool_t *pool);
/* 归还一个来自该池的块；非法或重复释放会被忽略。
 * 侵入式空闲链表复用块首 sizeof(uint16_t) 字节存链接，释放后不可再读原数据。 */
void mos_pool_free(mos_pool_t *pool, void *ptr);
/* 判断指针是否属于该池且落在块边界上。 */
bool mos_pool_owns(const mos_pool_t *pool, const void *ptr);
/* 统计当前空闲块数量。 */
uint16_t mos_pool_free_count(const mos_pool_t *pool);
/* 读取每块大小。 */
uint16_t mos_pool_block_size(const mos_pool_t *pool);
/* 读取池容量。 */
uint16_t mos_pool_capacity(const mos_pool_t *pool);

#ifdef __cplusplus
}
#endif

#endif /* MOS_POOL_H */
