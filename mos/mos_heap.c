/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_heap.h"
#include "mos_port.h"

#include <stddef.h>
#include <string.h>

/* 块状态同时充当轻量魔数，便于拒绝损坏或伪造的块头。 */
#define MOS_HEAP_BLOCK_FREE  0x4846u /* "HF"：空闲块 */
#define MOS_HEAP_BLOCK_USED  0x4855u /* "HU"：占用块 */

typedef struct mos_heap_block_s {
    uint16_t size;                    /* 本块 payload 的对齐后字节数 */
    uint16_t state;                   /* MOS_HEAP_BLOCK_FREE/USED */
} mos_heap_block_t;

#define MOS_HEAP_HEADER_SIZE                                                     \
    ((uint16_t)((sizeof(mos_heap_block_t) + (MOS_HEAP_ALIGN - 1u))              \
                & ~(MOS_HEAP_ALIGN - 1u)))

/* 遍历结果。prev 仅在 block 非 NULL 时表示其前一个物理块。 */
typedef struct heap_find_result_s {
    mos_heap_block_t *block;      /* 找到的块；未找到时为 NULL */
    mos_heap_block_t *prev;       /* block 的前一物理块；block 非 NULL 时有效 */
    bool chain_valid;             /* 从堆首到查找终点的块链完整性 */
} heap_find_result_t;

/* 堆对象是否已初始化且容量足以容纳一个最小块。 */
static bool heap_ready(const mos_heap_t *heap)
{
    return heap != NULL && heap->initialized && heap->mem != NULL &&
           heap->total_size >= (uint16_t)(MOS_HEAP_HEADER_SIZE + MOS_HEAP_ALIGN);
}

/* 取块的用户载荷地址（块头之后）。 */
static uint8_t *block_payload(mos_heap_block_t *block)
{
    return (uint8_t *)(void *)block + MOS_HEAP_HEADER_SIZE;
}

/* block_payload 的 const 版本。 */
static const uint8_t *block_payload_const(const mos_heap_block_t *block)
{
    return (const uint8_t *)(const void *)block + MOS_HEAP_HEADER_SIZE;
}

/* 验证当前块是否完整落在堆内，并返回下一块地址。 */
static bool block_next_checked(const mos_heap_t *heap,
                               mos_heap_block_t *block,
                               mos_heap_block_t **next)
{
    uint8_t *heap_end;
    uint8_t *cursor;
    uint32_t remain;

    heap_end = heap->mem + heap->total_size;
    cursor = (uint8_t *)(void *)block;
    if(cursor < heap->mem || cursor >= heap_end)
    {
        return false;
    }

    remain = (uint32_t)(heap_end - cursor);
    if(remain < MOS_HEAP_HEADER_SIZE ||
       (block->state != MOS_HEAP_BLOCK_FREE && block->state != MOS_HEAP_BLOCK_USED) ||
       block->size < MOS_HEAP_ALIGN ||
       (block->size & (MOS_HEAP_ALIGN - 1u)) != 0u ||
       (uint32_t)block->size > (remain - MOS_HEAP_HEADER_SIZE))
    {
        return false;
    }

    cursor += MOS_HEAP_HEADER_SIZE + block->size;
    if(cursor > heap_end)
    {
        return false;
    }
    *next = (cursor == heap_end) ? NULL : (mos_heap_block_t *)(void *)cursor;
    return true;
}

/* 按物理块边界寻找 payload，避免把堆内任意对齐地址误当成合法指针。 */
static heap_find_result_t heap_find_unlocked(const mos_heap_t *heap, const void *ptr)
{
    heap_find_result_t result = { NULL, NULL, true };
    mos_heap_block_t *block;
    mos_heap_block_t *prev = NULL;
    mos_heap_block_t *next;

    if(!heap_ready(heap))
    {
        result.chain_valid = false;
        return result;
    }

    block = (mos_heap_block_t *)(void *)heap->mem;
    for(;;)
    {
        if(!block_next_checked(heap, block, &next))
        {
            result.chain_valid = false;
            return result;
        }
        if(prev != NULL && prev->state == MOS_HEAP_BLOCK_FREE &&
           block->state == MOS_HEAP_BLOCK_FREE)
        {
            result.chain_valid = false;
            return result;
        }
        if(block_payload_const(block) == (const uint8_t *)ptr)
        {
            result.block = block;
            result.prev = prev;
        }
        if(next == NULL)
        {
            return result;
        }
        prev = block;
        block = next;
    }
}

/* 汇总空闲空间。返回 false 表示块链结构已损坏。 */
static bool heap_measure_unlocked(const mos_heap_t *heap,
                                  uint16_t *free_size,
                                  uint16_t *largest_free,
                                  uint16_t *block_count,
                                  uint16_t *free_block_count)
{
    mos_heap_block_t *block;
    mos_heap_block_t *next;
    uint32_t free_sum = 0u;
    uint16_t largest = 0u;
    uint16_t blocks = 0u;
    uint16_t free_blocks = 0u;
    bool previous_free = false;

    if(!heap_ready(heap))
    {
        return false;
    }

    block = (mos_heap_block_t *)(void *)heap->mem;
    for(;;)
    {
        if(!block_next_checked(heap, block, &next))
        {
            return false;
        }
        blocks++;
        if(block->state == MOS_HEAP_BLOCK_FREE)
        {
            /* 正常释放路径会立即合并，相邻空闲块表示块链元数据已失配。 */
            if(previous_free)
            {
                return false;
            }
            free_blocks++;
            free_sum += block->size;
            if(block->size > largest)
            {
                largest = block->size;
            }
        }
        previous_free = (block->state == MOS_HEAP_BLOCK_FREE);
        if(next == NULL)
        {
            break;
        }
        block = next;
    }

    if(free_sum > UINT16_MAX)
    {
        return false;
    }
    if(free_size != NULL)
    {
        *free_size = (uint16_t)free_sum;
    }
    if(largest_free != NULL)
    {
        *largest_free = largest;
    }
    if(block_count != NULL)
    {
        *block_count = blocks;
    }
    if(free_block_count != NULL)
    {
        *free_block_count = free_blocks;
    }
    return true;
}

/* 统计计数加一，达到 UINT32_MAX 后饱和。 */
static void heap_counter_increment(uint32_t *counter)
{
    if(counter != NULL && *counter != UINT32_MAX)
    {
        (*counter)++;
    }
}

/* 记录一次块链损坏；供各处校验失败时统一计数。 */
static void heap_note_corruption(mos_heap_t *heap)
{
    if(heap != NULL)
    {
        heap_counter_increment(&heap->corruption_count);
    }
}

/* 调用方持有堆临界区时更新历史最低空闲量；链损坏则累计 corruption_count。 */
static void heap_update_low_water_unlocked(mos_heap_t *heap)
{
    uint16_t free_size;

    if(heap_measure_unlocked(heap, &free_size, NULL, NULL, NULL))
    {
        if(free_size < heap->min_ever_free)
        {
            heap->min_ever_free = free_size;
        }
    }
    else
    {
        heap_note_corruption(heap);
    }
}

/* 拒绝零或超出 16 位容量的请求，并向上对齐到 MOS_HEAP_ALIGN。 */
static bool heap_align_request(uint32_t size, uint16_t *aligned)
{
    uint32_t value;

    if(size == 0u || aligned == NULL || size > UINT16_MAX)
    {
        return false;
    }
    value = (size + (MOS_HEAP_ALIGN - 1u)) & ~(MOS_HEAP_ALIGN - 1u);
    if(value == 0u || value > UINT16_MAX)
    {
        return false;
    }
    *aligned = (uint16_t)value;
    return true;
}

/* 若剩余空间足以形成一个有效空闲块，则拆分当前块。 */
static void block_split_used(mos_heap_block_t *block, uint16_t wanted)
{
    uint16_t old_size = block->size;

    if((uint32_t)old_size >= (uint32_t)wanted + MOS_HEAP_HEADER_SIZE + MOS_HEAP_ALIGN)
    {
        mos_heap_block_t *tail =
            (mos_heap_block_t *)(void *)(block_payload(block) + wanted);
        tail->size = (uint16_t)(old_size - wanted - MOS_HEAP_HEADER_SIZE);
        tail->state = MOS_HEAP_BLOCK_FREE;
        block->size = wanted;
    }
    block->state = MOS_HEAP_BLOCK_USED;
}

/* 合并 block 后方连续的一个空闲块；调用前已验证 next 的块头。 */
static void block_merge_next(mos_heap_block_t *block, mos_heap_block_t *next)
{
    block->size = (uint16_t)((uint32_t)block->size + MOS_HEAP_HEADER_SIZE + next->size);
}

/* 用外部静态存储建立变长堆：地址必须 MOS_HEAP_ALIGN 对齐，size 截到 16 位与对齐边界。 */
static void heap_reset_unlocked(mos_heap_t *heap)
{
    mos_heap_block_t *first = (mos_heap_block_t *)(void *)heap->mem;

    first->size = (uint16_t)(heap->total_size - MOS_HEAP_HEADER_SIZE);
    first->state = MOS_HEAP_BLOCK_FREE;
    heap->min_ever_free = first->size;
    heap->allocation_failures = 0u;
    heap->invalid_operations = 0u;
    heap->corruption_count = 0u;
}

bool mos_heap_init(mos_heap_t *heap, void *mem, uint32_t size)
{
    mos_crit_token_t key;
    uint32_t managed_size;

    if(heap == NULL || mem == NULL ||
       (((uintptr_t)mem & (MOS_HEAP_ALIGN - 1u)) != 0u) ||
       size > UINT16_MAX)
    {
        return false;
    }

    managed_size = size & ~(uint32_t)(MOS_HEAP_ALIGN - 1u);
    if(managed_size < (uint32_t)MOS_HEAP_HEADER_SIZE + MOS_HEAP_ALIGN)
    {
        return false;
    }

    key = mos_critical_enter_save();
    heap->initialized = false;
    heap->mem = (uint8_t *)mem;
    heap->total_size = (uint16_t)managed_size;
    heap_reset_unlocked(heap);
    heap->initialized = true;
    mos_critical_exit_restore(key);
    return true;
}

/* 把整个堆重置为单一大空闲块并清零统计；已有分配全部作废。 */
bool mos_heap_reset(mos_heap_t *heap)
{
    mos_crit_token_t key;

    if(heap == NULL)
    {
        return false;
    }

    key = mos_critical_enter_save();
    if(!heap_ready(heap))
    {
        mos_critical_exit_restore(key);
        return false;
    }
    heap_reset_unlocked(heap);
    mos_critical_exit_restore(key);
    return true;
}

/* 分配 size 字节：按地址序走块链首次适配（首块对齐），剩余够一个最小块则拆分；
 * 失败计入统计并返回 NULL；块链损坏时提前中止并累计 corruption_count。 */
void *mos_heap_alloc(mos_heap_t *heap, uint32_t size)
{
    mos_crit_token_t key;
    mos_heap_block_t *block;
    mos_heap_block_t *next;
    mos_heap_block_t *candidate = NULL;
    uint16_t wanted;
    void *result = NULL;
    bool chain_valid = true;
    bool previous_free = false;
    uint32_t free_sum = 0u;

    if(heap == NULL)
    {
        return NULL;
    }

    key = mos_critical_enter_save();
    if(!heap_ready(heap))
    {
        mos_critical_exit_restore(key);
        return NULL;
    }
    if(!heap_align_request(size, &wanted))
    {
        heap_counter_increment(&heap->allocation_failures);
        mos_critical_exit_restore(key);
        return NULL;
    }

    block = (mos_heap_block_t *)(void *)heap->mem;
    for(;;)
    {
        if(!block_next_checked(heap, block, &next))
        {
            heap_note_corruption(heap);
            chain_valid = false;
            break;
        }
        if(block->state == MOS_HEAP_BLOCK_FREE)
        {
            if(previous_free)
            {
                heap_note_corruption(heap);
                chain_valid = false;
                break;
            }
            free_sum += block->size;
            if(candidate == NULL && block->size >= wanted)
            {
                candidate = block;
            }
        }
        previous_free = (block->state == MOS_HEAP_BLOCK_FREE);
        if(next == NULL)
        {
            break;
        }
        block = next;
    }
    if(chain_valid && candidate != NULL)
    {
        uint16_t consumed = candidate->size;

        if((uint32_t)candidate->size >=
           (uint32_t)wanted + MOS_HEAP_HEADER_SIZE + MOS_HEAP_ALIGN)
        {
            consumed = (uint16_t)(wanted + MOS_HEAP_HEADER_SIZE);
        }
        block_split_used(candidate, wanted);
        result = block_payload(candidate);
        free_sum -= consumed;
        if(free_sum < heap->min_ever_free)
        {
            heap->min_ever_free = (uint16_t)free_sum;
        }
    }
    else if(chain_valid)
    {
        heap_counter_increment(&heap->allocation_failures);
    }
    mos_critical_exit_restore(key);
    return result;
}

/* 分配并清零 count*size 字节；乘法溢出或参数为 0 记失败并返回 NULL。 */
void *mos_heap_calloc(mos_heap_t *heap, uint32_t count, uint32_t size)
{
    uint32_t total;
    void *ptr;

    if(count == 0u || size == 0u || count > (UINT32_MAX / size))
    {
        if(heap != NULL)
        {
            mos_crit_token_t key = mos_critical_enter_save();
            if(heap_ready(heap))
            {
                heap_counter_increment(&heap->allocation_failures);
            }
            mos_critical_exit_restore(key);
        }
        return NULL;
    }
    total = count * size;
    ptr = mos_heap_alloc(heap, total);
    if(ptr != NULL)
    {
        memset(ptr, 0, total);
    }
    return ptr;
}

/* 释放载荷指针：校验属于本堆且块在链中、状态为占用；
 * 与前后相邻空闲块合并；野指针/重复释放记 invalid_operations 并返回 false。 */
bool mos_heap_free(mos_heap_t *heap, void *ptr)
{
    mos_crit_token_t key;
    heap_find_result_t found;
    mos_heap_block_t *next;

    if(heap == NULL || ptr == NULL)
    {
        return false;
    }

    key = mos_critical_enter_save();
    if(!heap_ready(heap))
    {
        mos_critical_exit_restore(key);
        return false;
    }
    found = heap_find_unlocked(heap, ptr);
    if(!found.chain_valid)
    {
        heap_counter_increment(&heap->invalid_operations);
        heap_note_corruption(heap);
        mos_critical_exit_restore(key);
        return false;
    }
    if(found.block == NULL || found.block->state != MOS_HEAP_BLOCK_USED)
    {
        heap_counter_increment(&heap->invalid_operations);
        mos_critical_exit_restore(key);
        return false;
    }

    found.block->state = MOS_HEAP_BLOCK_FREE;
    if(block_next_checked(heap, found.block, &next) && next != NULL &&
       next->state == MOS_HEAP_BLOCK_FREE)
    {
        block_merge_next(found.block, next);
    }
    if(found.prev != NULL && found.prev->state == MOS_HEAP_BLOCK_FREE)
    {
        block_merge_next(found.prev, found.block);
    }
    mos_critical_exit_restore(key);
    return true;
}

/* 调整已分配块大小：原地扩大（合并后继空闲块）或缩小（拆分）；
 * 无法原地扩大时分配新块、拷贝旧数据并释放旧块。 */
void *mos_heap_realloc(mos_heap_t *heap, void *ptr, uint32_t new_size)
{
    mos_crit_token_t key;
    heap_find_result_t found;
    mos_heap_block_t *next;
    uint16_t wanted;
    uint16_t old_size;
    void *replacement;

    if(ptr == NULL)
    {
        return mos_heap_alloc(heap, new_size);
    }
    if(new_size == 0u)
    {
        (void)mos_heap_free(heap, ptr);
        return NULL;
    }
    if(heap == NULL)
    {
        return NULL;
    }

    key = mos_critical_enter_save();
    if(!heap_ready(heap))
    {
        mos_critical_exit_restore(key);
        return NULL;
    }
    if(!heap_align_request(new_size, &wanted))
    {
        heap_counter_increment(&heap->allocation_failures);
        mos_critical_exit_restore(key);
        return NULL;
    }
    found = heap_find_unlocked(heap, ptr);
    if(!found.chain_valid)
    {
        heap_counter_increment(&heap->invalid_operations);
        heap_note_corruption(heap);
        mos_critical_exit_restore(key);
        return NULL;
    }
    if(found.block == NULL || found.block->state != MOS_HEAP_BLOCK_USED)
    {
        heap_counter_increment(&heap->invalid_operations);
        mos_critical_exit_restore(key);
        return NULL;
    }

    old_size = found.block->size;
    if(wanted <= old_size)
    {
        block_split_used(found.block, wanted);
        if(block_next_checked(heap, found.block, &next) && next != NULL &&
           next->state == MOS_HEAP_BLOCK_FREE)
        {
            mos_heap_block_t *after_tail;
            if(block_next_checked(heap, next, &after_tail) && after_tail != NULL &&
               after_tail->state == MOS_HEAP_BLOCK_FREE)
            {
                block_merge_next(next, after_tail);
            }
        }
        mos_critical_exit_restore(key);
        return ptr;
    }

    if(block_next_checked(heap, found.block, &next) && next != NULL &&
       next->state == MOS_HEAP_BLOCK_FREE &&
       (uint32_t)old_size + MOS_HEAP_HEADER_SIZE + next->size >= wanted)
    {
        block_merge_next(found.block, next);
        block_split_used(found.block, wanted);
        heap_update_low_water_unlocked(heap);
        mos_critical_exit_restore(key);
        return ptr;
    }
    mos_critical_exit_restore(key);

    /* 无法原地扩展时先申请新块；失败不会破坏调用方仍持有的原块。 */
    replacement = mos_heap_alloc(heap, new_size);
    if(replacement == NULL)
    {
        return NULL;
    }
    memcpy(replacement, ptr, old_size);
    if(!mos_heap_free(heap, ptr))
    {
        /* 正常用法中不会发生；若块链被并发误用，避免泄露新块。 */
        (void)mos_heap_free(heap, replacement);
        return NULL;
    }
    return replacement;
}

/* 指针是否落在本堆管理的存储范围内（不校验是否为有效分配）。 */
bool mos_heap_owns(mos_heap_t *heap, const void *ptr)
{
    mos_crit_token_t key;
    heap_find_result_t found;
    bool owns;

    if(heap == NULL || ptr == NULL)
    {
        return false;
    }
    key = mos_critical_enter_save();
    if(!heap_ready(heap))
    {
        mos_critical_exit_restore(key);
        return false;
    }
    found = heap_find_unlocked(heap, ptr);
    if(!found.chain_valid)
    {
        heap_note_corruption(heap);
    }
    owns = found.chain_valid && found.block != NULL &&
           found.block->state == MOS_HEAP_BLOCK_USED;
    mos_critical_exit_restore(key);
    return owns;
}

/* 返回指针所属块的用户可用字节数；非法指针返回 0。 */
uint16_t mos_heap_usable_size(mos_heap_t *heap, const void *ptr)
{
    mos_crit_token_t key;
    heap_find_result_t found;
    uint16_t size = 0u;

    if(heap == NULL || ptr == NULL)
    {
        return 0u;
    }
    key = mos_critical_enter_save();
    if(!heap_ready(heap))
    {
        mos_critical_exit_restore(key);
        return 0u;
    }
    found = heap_find_unlocked(heap, ptr);
    if(!found.chain_valid)
    {
        heap_note_corruption(heap);
    }
    else if(found.block != NULL &&
       found.block->state == MOS_HEAP_BLOCK_USED)
    {
        size = found.block->size;
    }
    mos_critical_exit_restore(key);
    return size;
}

/* 复制一份当前堆统计到 out；堆未初始化或 out 为 NULL 返回 false。 */
bool mos_heap_stats_snapshot(mos_heap_t *heap, mos_heap_stats_t *stats)
{
    mos_crit_token_t key;
    bool valid;

    if(stats == NULL)
    {
        return false;
    }
    memset(stats, 0, sizeof(*stats));
    if(heap == NULL)
    {
        return false;
    }

    key = mos_critical_enter_save();
    if(!heap_ready(heap))
    {
        mos_critical_exit_restore(key);
        return false;
    }
    valid = heap_measure_unlocked(heap, &stats->free_size, &stats->largest_free_block,
                                  &stats->block_count, &stats->free_block_count);
    if(!valid)
    {
        heap_note_corruption(heap);
    }
    stats->total_size = heap->total_size;
    stats->min_ever_free = heap->min_ever_free;
    stats->allocation_failures = heap->allocation_failures;
    stats->invalid_operations = heap->invalid_operations;
    stats->corruption_count = heap->corruption_count;
    mos_critical_exit_restore(key);
    return valid;
}

/* 当前空闲字节总数（各空闲块求和）。 */
uint16_t mos_heap_free_size(mos_heap_t *heap)
{
    mos_heap_stats_t stats;

    return mos_heap_stats_snapshot(heap, &stats) ? stats.free_size : 0u;
}

/* 当前最大单个空闲块字节数。 */
uint16_t mos_heap_largest_free(mos_heap_t *heap)
{
    mos_heap_stats_t stats;

    return mos_heap_stats_snapshot(heap, &stats) ? stats.largest_free_block : 0u;
}

/* 历史最低空闲量；用于评估堆容量余量。 */
uint16_t mos_heap_min_ever_free(const mos_heap_t *heap)
{
    mos_crit_token_t key;
    uint16_t value;

    if(heap == NULL)
    {
        return 0u;
    }
    key = mos_critical_enter_save();
    if(!heap_ready(heap))
    {
        mos_critical_exit_restore(key);
        return 0u;
    }
    value = heap->min_ever_free;
    mos_critical_exit_restore(key);
    return value;
}
