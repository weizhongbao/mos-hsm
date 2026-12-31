/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖堆分配/合并、边界条件、统计与损坏检测。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I . mos_heap.c mos_heap_selftest.c -o mos_heap_selftest
 */
#include "mos_heap.h"
#include "mos_port.h"

#include <stdio.h>
#include <string.h>

#if !MOS_PORT_HAS_INLINE_CRIT
/* 临界区进入桩函数：单线程测试环境直接返回空令牌。 */
mos_crit_token_t mos_critical_enter_save(void)
{
    return (mos_crit_token_t)0u;
}

/* 临界区退出桩函数：单线程测试环境为空操作。 */
void mos_critical_exit_restore(mos_crit_token_t key)
{
    (void)key;
}
#endif

MOS_HEAP_DEF(g_heap, 256u);
MOS_HEAP_DEF(g_boundary_heap, 65533u);

/* 验证分配对齐、双重/越界释放被拒、相邻空闲块合并以及堆耗尽统计。 */
static int test_alloc_free_and_coalesce(void)
{
    mos_heap_stats_t initial;
    mos_heap_stats_t fragmented;
    mos_heap_stats_t final;
    uint8_t *a;
    uint8_t *b;
    uint8_t *c;
    void *large;

    if(!MOS_HEAP_INIT(g_heap) ||
       !mos_heap_stats_snapshot(&g_heap, &initial) ||
       ((uintptr_t)g_heap.mem & (MOS_HEAP_ALIGN - 1u)) != 0u ||
       sizeof(g_heap_storage.bytes) !=
           MOS_HEAP_STORAGE_BYTES(256u) + (MOS_HEAP_ALIGN - 1u))
    {
        return 1;
    }
    a = (uint8_t *)mos_heap_alloc(&g_heap, 13u);
    b = (uint8_t *)mos_heap_alloc(&g_heap, 29u);
    c = (uint8_t *)mos_heap_alloc(&g_heap, 7u);
    if(a == NULL || b == NULL || c == NULL ||
       ((uintptr_t)a & (MOS_HEAP_ALIGN - 1u)) != 0u ||
       ((uintptr_t)b & (MOS_HEAP_ALIGN - 1u)) != 0u ||
       mos_heap_usable_size(&g_heap, a) < 13u ||
       !mos_heap_owns(&g_heap, b))
    {
        return 2;
    }

    if(!mos_heap_free(&g_heap, b) ||
       mos_heap_free(&g_heap, b) ||
       mos_heap_free(&g_heap, b + MOS_HEAP_ALIGN))
    {
        return 3;
    }
    if(!mos_heap_stats_snapshot(&g_heap, &fragmented) ||
       fragmented.free_block_count < 2u ||
       fragmented.invalid_operations != 2u ||
       mos_heap_free_size(&g_heap) != fragmented.free_size ||
       mos_heap_largest_free(&g_heap) != fragmented.largest_free_block ||
       mos_heap_min_ever_free(&g_heap) != fragmented.min_ever_free)
    {
        return 4;
    }

    if(!mos_heap_free(&g_heap, a) || !mos_heap_free(&g_heap, c) ||
       !mos_heap_stats_snapshot(&g_heap, &final) ||
       final.free_block_count != 1u || final.free_size != initial.free_size ||
       final.largest_free_block != initial.largest_free_block)
    {
        return 5;
    }

    large = mos_heap_alloc(&g_heap, final.largest_free_block);
    if(large == NULL || mos_heap_alloc(&g_heap, 1u) != NULL ||
       mos_heap_min_ever_free(&g_heap) != 0u)
    {
        return 6;
    }
    return 0;
}

/* 验证 calloc 清零与溢出保护、realloc 搬家保数据/原地扩缩/
 * 零尺寸释放、后继合并扩容及空间不足时返回 NULL。 */
static int test_calloc_and_realloc(void)
{
    uint8_t *a;
    uint8_t *blocker;
    uint8_t *grown;
    uint8_t *shrunk;
    uint8_t *zeroed;
    uint8_t *adjacent;
    uint8_t *fill;
    uint16_t i;

    if(!mos_heap_reset(&g_heap))
    {
        return 10;
    }
    zeroed = (uint8_t *)mos_heap_calloc(&g_heap, 5u, 3u);
    if(zeroed == NULL)
    {
        return 11;
    }
    for(i = 0u; i < 15u; i++)
    {
        if(zeroed[i] != 0u)
        {
            return 12;
        }
    }
    if(mos_heap_calloc(&g_heap, UINT32_MAX, 2u) != NULL)
    {
        return 13;
    }
    if(!mos_heap_free(&g_heap, zeroed))
    {
        return 14;
    }

    a = (uint8_t *)mos_heap_alloc(&g_heap, 24u);
    blocker = (uint8_t *)mos_heap_alloc(&g_heap, 24u);
    if(a == NULL || blocker == NULL)
    {
        return 15;
    }
    for(i = 0u; i < 24u; i++)
    {
        a[i] = (uint8_t)(i + 1u);
    }
    grown = (uint8_t *)mos_heap_realloc(&g_heap, a, 56u);
    if(grown == NULL || grown == a)
    {
        return 16;
    }
    for(i = 0u; i < 24u; i++)
    {
        if(grown[i] != (uint8_t)(i + 1u))
        {
            return 17;
        }
    }
    if(!mos_heap_free(&g_heap, blocker))
    {
        return 18;
    }

    shrunk = (uint8_t *)mos_heap_realloc(&g_heap, grown, 8u);
    if(shrunk != grown || mos_heap_usable_size(&g_heap, shrunk) < 8u)
    {
        return 19;
    }
    for(i = 0u; i < 8u; i++)
    {
        if(shrunk[i] != (uint8_t)(i + 1u))
        {
            return 20;
        }
    }
    if(mos_heap_realloc(&g_heap, shrunk, 0u) != NULL ||
       mos_heap_owns(&g_heap, shrunk))
    {
        return 21;
    }
    if(!mos_heap_reset(&g_heap))
    {
        return 22;
    }
    a = (uint8_t *)mos_heap_alloc(&g_heap, 24u);
    adjacent = (uint8_t *)mos_heap_alloc(&g_heap, 40u);
    if(a == NULL || adjacent == NULL || !mos_heap_free(&g_heap, adjacent) ||
       mos_heap_realloc(&g_heap, a, 48u) != a)
    {
        return 23;
    }

    fill = (uint8_t *)mos_heap_alloc(&g_heap, mos_heap_largest_free(&g_heap));
    if(fill == NULL || mos_heap_realloc(&g_heap, a, 120u) != NULL ||
       !mos_heap_owns(&g_heap, a))
    {
        return 24;
    }
    return 0;
}

/* 验证初始化参数校验：未对齐/过小/超界内存被拒，边界尺寸堆可正常初始化。 */
static int test_init_validation(void)
{
    static union {
        uintptr_t align;
        uint8_t bytes[32];
    } storage;
    mos_heap_t heap;

    memset(&heap, 0, sizeof(heap));
    if(mos_heap_init(&heap, storage.bytes + 1u, sizeof(storage.bytes) - 1u) ||
       mos_heap_init(&heap, storage.bytes, 4u) ||
       mos_heap_init(&heap, storage.bytes, 65536u) ||
       MOS_HEAP_STORAGE_BYTES(65533u) != 65536u ||
       !MOS_HEAP_INIT(g_boundary_heap) ||
       ((uintptr_t)g_boundary_heap.mem & (MOS_HEAP_ALIGN - 1u)) != 0u ||
       g_boundary_heap.total_size !=
           (uint16_t)((uint32_t)UINT16_MAX & ~(MOS_HEAP_ALIGN - 1u)))
    {
        return 30;
    }
    return 0;
}

/* 验证 realloc 缩块时释放的尾部与后继空闲块合并，最终释放全部恢复单块。 */
static int test_shrink_coalesces_successor(void)
{
    mos_heap_stats_t stats;
    uint8_t *a;
    uint8_t *b;
    uint8_t *c;

    if(!mos_heap_reset(&g_heap))
    {
        return 50;
    }
    a = (uint8_t *)mos_heap_alloc(&g_heap, 32u);
    b = (uint8_t *)mos_heap_alloc(&g_heap, 32u);
    c = (uint8_t *)mos_heap_alloc(&g_heap, 32u);
    if(a == NULL || b == NULL || c == NULL || !mos_heap_free(&g_heap, c) ||
       mos_heap_realloc(&g_heap, b, 8u) != b ||
       !mos_heap_stats_snapshot(&g_heap, &stats) ||
       stats.block_count != 3u || stats.free_block_count != 1u)
    {
        return 51;
    }
    if(!mos_heap_free(&g_heap, b) || !mos_heap_free(&g_heap, a) ||
       !mos_heap_stats_snapshot(&g_heap, &stats) ||
       stats.block_count != 1u || stats.free_block_count != 1u)
    {
        return 52;
    }
    return 0;
}

/* 验证堆损坏检测与统计：块头被篡改后快照/分配/释放均失败，
 * corruption 计数递增并在 UINT32_MAX 处饱和不回绕。 */
static int test_corruption_statistics(void)
{
    mos_heap_stats_t stats;
    uint8_t *a;
    uint8_t *b;
    uint8_t *c;
    uint16_t free_state;
    uint16_t header_size;

    if(!mos_heap_reset(&g_heap))
    {
        return 60;
    }
    memset(&stats, 0xAB, sizeof(stats));
    ((uint16_t *)(void *)g_heap.mem)[0] = 0u;
    if(mos_heap_stats_snapshot(&g_heap, &stats) ||
       stats.free_size != 0u || stats.largest_free_block != 0u ||
       stats.block_count != 0u || stats.free_block_count != 0u ||
       stats.total_size != g_heap.total_size || stats.corruption_count != 1u ||
       stats.allocation_failures != 0u ||
       mos_heap_alloc(&g_heap, 8u) != NULL ||
       g_heap.corruption_count != 2u || g_heap.allocation_failures != 0u ||
       mos_heap_owns(&g_heap, g_heap.mem) ||
       mos_heap_usable_size(&g_heap, g_heap.mem) != 0u ||
       g_heap.corruption_count != 4u)
    {
        return 61;
    }
    g_heap.corruption_count = UINT32_MAX;
    memset(&stats, 0xAB, sizeof(stats));
    if(mos_heap_stats_snapshot(&g_heap, &stats) ||
       stats.free_size != 0u || stats.corruption_count != UINT32_MAX ||
       g_heap.corruption_count != UINT32_MAX)
    {
        return 62;
    }

    if(!mos_heap_reset(&g_heap))
    {
        return 63;
    }
    free_state = ((uint16_t *)(void *)g_heap.mem)[1];
    a = (uint8_t *)mos_heap_alloc(&g_heap, 16u);
    b = (uint8_t *)mos_heap_alloc(&g_heap, 16u);
    c = (uint8_t *)mos_heap_alloc(&g_heap, 16u);
    if(a == NULL || b == NULL || c == NULL)
    {
        return 64;
    }
    header_size = (uint16_t)(a - g_heap.mem);
    ((uint16_t *)(void *)(c - header_size))[1] = free_state;
    memset(&stats, 0xAB, sizeof(stats));
    if(mos_heap_stats_snapshot(&g_heap, &stats) ||
       stats.free_size != 0u || stats.largest_free_block != 0u ||
       stats.block_count != 0u || stats.free_block_count != 0u ||
       stats.corruption_count != 1u)
    {
        return 65;
    }
    if(!mos_heap_reset(&g_heap))
    {
        return 66;
    }
    g_heap.allocation_failures = UINT32_MAX;
    g_heap.invalid_operations = UINT32_MAX;
    if(mos_heap_alloc(&g_heap, 0u) != NULL ||
       mos_heap_free(&g_heap, g_heap.mem) ||
       g_heap.allocation_failures != UINT32_MAX ||
       g_heap.invalid_operations != UINT32_MAX)
    {
        return 67;
    }
    return 0;
}

/* 线性同余伪随机数发生器，为压力测试提供确定性随机序列。 */
static uint32_t next_random(uint32_t *state)
{
    *state = (*state * 1664525u) + 1013904223u;
    return *state;
}

/* 确定性随机压力测试：反复随机分配/释放/realloc，逐步校验数据
 * 完整性与统计快照，最终验证全部释放后堆恢复单个空闲块。 */
static int test_deterministic_stress(void)
{
    enum { SLOT_COUNT = 12u, STEP_COUNT = 4000u };
    typedef struct test_slot_s {
        uint8_t *ptr;
        uint16_t requested;
        uint8_t pattern;
    } test_slot_t;
    test_slot_t slots[SLOT_COUNT];
    mos_heap_stats_t stats;
    uint32_t random_state = 0x12345678u;
    uint16_t step;
    uint16_t i;

    memset(slots, 0, sizeof(slots));
    if(!mos_heap_reset(&g_heap))
    {
        return 40;
    }

    for(step = 0u; step < STEP_COUNT; step++)
    {
        uint16_t idx = (uint16_t)(next_random(&random_state) % SLOT_COUNT);
        test_slot_t *slot = &slots[idx];

        if(slot->ptr == NULL)
        {
            uint16_t requested = (uint16_t)((next_random(&random_state) % 48u) + 1u);
            slot->ptr = (uint8_t *)mos_heap_alloc(&g_heap, requested);
            if(slot->ptr != NULL)
            {
                slot->requested = requested;
                slot->pattern = (uint8_t)(idx + 0x31u);
                memset(slot->ptr, slot->pattern, requested);
            }
        }
        else if((next_random(&random_state) & 1u) == 0u)
        {
            if(!mos_heap_free(&g_heap, slot->ptr))
            {
                return 41;
            }
            memset(slot, 0, sizeof(*slot));
        }
        else
        {
            uint16_t requested = (uint16_t)((next_random(&random_state) % 64u) + 1u);
            uint16_t preserved = (requested < slot->requested) ? requested : slot->requested;
            uint8_t *replacement =
                (uint8_t *)mos_heap_realloc(&g_heap, slot->ptr, requested);

            if(replacement != NULL)
            {
                for(i = 0u; i < preserved; i++)
                {
                    if(replacement[i] != slot->pattern)
                    {
                        return 42;
                    }
                }
                slot->ptr = replacement;
                slot->requested = requested;
                memset(slot->ptr, slot->pattern, requested);
            }
        }

        for(i = 0u; i < SLOT_COUNT; i++)
        {
            uint16_t byte_idx;
            if(slots[i].ptr == NULL)
            {
                continue;
            }
            if(!mos_heap_owns(&g_heap, slots[i].ptr) ||
               mos_heap_usable_size(&g_heap, slots[i].ptr) < slots[i].requested)
            {
                return 43;
            }
            for(byte_idx = 0u; byte_idx < slots[i].requested; byte_idx++)
            {
                if(slots[i].ptr[byte_idx] != slots[i].pattern)
                {
                    return 44;
                }
            }
        }
        if(!mos_heap_stats_snapshot(&g_heap, &stats))
        {
            return 45;
        }
    }

    for(i = 0u; i < SLOT_COUNT; i++)
    {
        if(slots[i].ptr != NULL && !mos_heap_free(&g_heap, slots[i].ptr))
        {
            return 46;
        }
    }
    if(!mos_heap_stats_snapshot(&g_heap, &stats) ||
       stats.free_block_count != 1u || stats.largest_free_block != stats.free_size)
    {
        return 47;
    }
    return 0;
}

/* 主测试：依次运行初始化校验、分配/合并、calloc/realloc、
 * 缩块合并、损坏统计和确定性压力六组用例。 */
int main(void)
{
    int rc;

    rc = test_init_validation();
    if(rc != 0)
    {
        return rc;
    }
    rc = test_alloc_free_and_coalesce();
    if(rc != 0)
    {
        return rc;
    }
    rc = test_calloc_and_realloc();
    if(rc != 0)
    {
        return rc;
    }
    rc = test_shrink_coalesces_successor();
    if(rc != 0)
    {
        return rc;
    }
    rc = test_corruption_statistics();
    if(rc != 0)
    {
        return rc;
    }
    rc = test_deterministic_stress();
    if(rc != 0)
    {
        return rc;
    }

    puts("mos heap selftest ok");
    return 0;
}
