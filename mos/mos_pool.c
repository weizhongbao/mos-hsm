/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_pool.h"
#include "mos_port.h"

#include <string.h>

/* 读取块状态：0=空闲，1=占用，静态零初始化即可使用。 */
static bool pool_bit_free(const mos_pool_t *pool, uint16_t idx)
{
    uint16_t byte_idx;
    uint8_t mask;

    if(pool == NULL || pool->bitmap == NULL || idx >= pool->num_blocks)
    {
        return false;
    }

    byte_idx = (uint16_t)(idx >> 3u);
    mask = (uint8_t)(1u << (idx & 7u));
    return (pool->bitmap[byte_idx] & mask) == 0u;
}

/* 把指定块标记为空闲；参数由内部调用方保证有效。 */
static void pool_bit_mark_free(mos_pool_t *pool, uint16_t idx)
{
    uint16_t byte_idx;
    uint8_t mask;

    if(pool == NULL || pool->bitmap == NULL || idx >= pool->num_blocks)
    {
        return;
    }

    byte_idx = (uint16_t)(idx >> 3u);
    mask = (uint8_t)(1u << (idx & 7u));
    pool->bitmap[byte_idx] &= (uint8_t)~mask;
}

/* 把指定块标记为占用；参数由内部调用方保证有效。 */
static void pool_bit_mark_used(mos_pool_t *pool, uint16_t idx)
{
    uint16_t byte_idx;
    uint8_t mask;

    if(pool == NULL || pool->bitmap == NULL || idx >= pool->num_blocks)
    {
        return;
    }

    byte_idx = (uint16_t)(idx >> 3u);
    mask = (uint8_t)(1u << (idx & 7u));
    pool->bitmap[byte_idx] |= mask;
}

/* 建立池对象与外部静态存储区的绑定关系，并清空为全空闲状态。 */
bool mos_pool_init(mos_pool_t *pool, void *mem, uint8_t *bitmap,
                   uint16_t block_size, uint16_t num_blocks)
{
    if(pool == NULL || mem == NULL || bitmap == NULL ||
       block_size < sizeof(uint16_t) || num_blocks == 0u)
    {
        return false;
    }

    pool->mem = (uint8_t *)mem;
    pool->bitmap = bitmap;
    pool->block_size = block_size;
    pool->num_blocks = num_blocks;
    mos_pool_reset(pool);
    return true;
}

/* 只重置分配状态，不主动清零 mem 数据区内容。 */
void mos_pool_reset(mos_pool_t *pool)
{
    mos_crit_token_t key;

    if(pool == NULL)
    {
        return;
    }

    key = mos_critical_enter_save();
    if(pool->bitmap != NULL)
    {
        memset(pool->bitmap, 0, MOS_POOL_BITMAP_BYTES(pool->num_blocks));
    }
    pool->next_fresh = 0u;
    pool->free_head = 0u;
    pool->used = 0u;
    mos_critical_exit_restore(key);
}

/* 优先弹出回收链表，否则按序取一个从未分配过的块。 */
void *mos_pool_alloc(mos_pool_t *pool)
{
    mos_crit_token_t key;
    uint16_t idx;
    uint16_t next;
    uint8_t *ptr;

    if(pool == NULL || pool->mem == NULL || pool->bitmap == NULL || pool->block_size == 0u ||
       pool->block_size < sizeof(uint16_t) || pool->num_blocks == 0u)
    {
        return NULL;
    }

    key = mos_critical_enter_save();
    if(pool->free_head != 0u)
    {
        if(pool->free_head > pool->num_blocks)
        {
            mos_critical_exit_restore(key);
            return NULL;
        }
        idx = (uint16_t)(pool->free_head - 1u);
        ptr = pool->mem + (uint32_t)idx * pool->block_size;
        memcpy(&next, ptr, sizeof(next));
        if(next > pool->num_blocks || !pool_bit_free(pool, idx))
        {
            mos_critical_exit_restore(key);
            return NULL;
        }
        pool->free_head = next;
    }
    else if(pool->next_fresh < pool->num_blocks)
    {
        idx = pool->next_fresh;
        if(!pool_bit_free(pool, idx))
        {
            mos_critical_exit_restore(key);
            return NULL;
        }
        pool->next_fresh++;
        ptr = pool->mem + (uint32_t)idx * pool->block_size;
    }
    else
    {
        mos_critical_exit_restore(key);
        return NULL;
    }

    pool_bit_mark_used(pool, idx);
    pool->used++;
    mos_critical_exit_restore(key);
    return ptr;
}

/* 判断指针是否落在池管理区域内，且恰好位于块起始边界。 */
bool mos_pool_owns(const mos_pool_t *pool, const void *ptr)
{
    uintptr_t paddr;
    uintptr_t base;
    uint32_t total_bytes;
    uint32_t offset;

    if(pool == NULL || ptr == NULL || pool->mem == NULL ||
       pool->block_size < sizeof(uint16_t) ||
       pool->num_blocks == 0u)
    {
        return false;
    }

    base = (uintptr_t)pool->mem;
    paddr = (uintptr_t)ptr;
    total_bytes = (uint32_t)pool->block_size * (uint32_t)pool->num_blocks;
    if(paddr < base || (paddr - base) >= total_bytes)
    {
        return false;
    }

    offset = (uint32_t)(paddr - base);
    return ((offset % pool->block_size) == 0u);
}

/* 释放块时做两层保护：
 * - 非本池对象直接忽略
 * - 已经空闲的块再次释放也直接忽略，避免位图被重复写坏
 */
void mos_pool_free(mos_pool_t *pool, void *ptr)
{
    mos_crit_token_t key;
    uintptr_t paddr;
    uintptr_t base;
    uint32_t offset;
    uint16_t idx;

    key = mos_critical_enter_save();
    if(!mos_pool_owns(pool, ptr))
    {
        mos_critical_exit_restore(key);
        return;
    }

    base = (uintptr_t)pool->mem;
    paddr = (uintptr_t)ptr;
    offset = (uint32_t)(paddr - base);
    idx = (uint16_t)(offset / pool->block_size);
    if(!pool_bit_free(pool, idx))
    {
        pool_bit_mark_free(pool, idx);
        memcpy(pool->mem + (uint32_t)idx * pool->block_size,
               &pool->free_head, sizeof(pool->free_head));
        pool->free_head = (uint16_t)(idx + 1u);
        if(pool->used != 0u)
        {
            pool->used--;
        }
    }
    mos_critical_exit_restore(key);
}

/* 读取维护的空闲块计数，通常用于自检、调试或容量观测。 */
uint16_t mos_pool_free_count(const mos_pool_t *pool)
{
    mos_crit_token_t key;
    uint16_t count;

    if(pool == NULL || pool->bitmap == NULL)
    {
        return 0u;
    }

    key = mos_critical_enter_save();
    count = (uint16_t)(pool->num_blocks - pool->used);
    mos_critical_exit_restore(key);
    return count;
}

/* 查询池块大小。 */
uint16_t mos_pool_block_size(const mos_pool_t *pool)
{
    return (pool == NULL) ? 0u : pool->block_size;
}

/* 查询池容量。 */
uint16_t mos_pool_capacity(const mos_pool_t *pool)
{
    return (pool == NULL) ? 0u : pool->num_blocks;
}
