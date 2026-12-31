/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* Build: gcc -std=c99 -Wall -Wextra -Werror -I . mos_heap_internal_cov_selftest.c -o mos_heap_internal_cov_selftest */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mos_heap.c"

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

#define CHECK(expr_) do { if(!(expr_)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr_); \
    return 1; \
} } while(0)

/* 内部覆盖测试：直接调用 mos_heap.c 静态函数，覆盖未初始化/非法堆的
 * 参数校验、对齐计算、块链检查、损坏检测与统计等内部分支。 */
int main(void)
{
    union {
        uintptr_t align;
        uint8_t bytes[128u + 2u * MOS_HEAP_ALIGN];
    } storage = { 0u };
    mos_heap_t heap;
    mos_heap_t invalid;
    mos_heap_stats_t stats;
    mos_heap_block_t *block;
    mos_heap_block_t *next;
    heap_find_result_t found;
    uint32_t counter = 0u;
    uint16_t aligned;
    uint8_t *a;
    uint8_t *b;

    memset(&heap, 0, sizeof(heap));
    memset(&invalid, 0, sizeof(invalid));
    CHECK(!heap_ready(NULL));
    invalid.initialized = true;
    CHECK(!heap_ready(&invalid));
    invalid.mem = storage.bytes;
    invalid.total_size = (uint16_t)(MOS_HEAP_HEADER_SIZE + MOS_HEAP_ALIGN - 1u);
    CHECK(!heap_ready(&invalid));
    CHECK(!mos_heap_reset(&invalid));
    memset(&stats, 0xA5, sizeof(stats));
    CHECK(!mos_heap_stats_snapshot(&invalid, &stats));
    CHECK(stats.free_size == 0u && stats.block_count == 0u);
    CHECK(!mos_heap_stats_snapshot(&heap, NULL));
    CHECK(!mos_heap_init(NULL, storage.bytes, sizeof(storage.bytes)));
    CHECK(!mos_heap_init(&invalid, NULL, sizeof(storage.bytes)));
    CHECK(mos_heap_alloc(&invalid, 1u) == NULL);
    CHECK(!mos_heap_free(&invalid, storage.bytes));
    CHECK(!mos_heap_free(&invalid, NULL));
    CHECK(!mos_heap_owns(&invalid, storage.bytes));
    CHECK(!mos_heap_owns(&invalid, NULL));
    CHECK(mos_heap_usable_size(&invalid, storage.bytes) == 0u);
    CHECK(mos_heap_usable_size(&invalid, NULL) == 0u);
    CHECK(mos_heap_calloc(&invalid, 0u, 1u) == NULL);
    CHECK(mos_heap_realloc(&invalid, NULL, 1u) == NULL);
    CHECK(mos_heap_free_size(&invalid) == 0u);
    CHECK(mos_heap_largest_free(&invalid) == 0u);
    CHECK(mos_heap_min_ever_free(&invalid) == 0u);

    CHECK(!heap_align_request(0u, &aligned));
    CHECK(!heap_align_request(1u, NULL));
    CHECK(!heap_align_request((uint32_t)UINT16_MAX + 1u, &aligned));
    CHECK(!heap_align_request(UINT16_MAX, &aligned));
    CHECK(heap_align_request(1u, &aligned) && aligned == MOS_HEAP_ALIGN);

    CHECK(mos_heap_init(&heap, storage.bytes + MOS_HEAP_ALIGN, 128u));
    CHECK(!mos_heap_realloc(&invalid, heap.mem, 8u));
    CHECK(!mos_heap_calloc(&heap, 0u, 1u));
    CHECK(!mos_heap_calloc(&heap, 1u, 0u));
    CHECK(!mos_heap_free(&heap, NULL));
    CHECK(!mos_heap_owns(&heap, NULL));
    CHECK(mos_heap_usable_size(&heap, NULL) == 0u);
    CHECK(mos_heap_realloc(&heap, NULL, 0u) == NULL);
    CHECK(!block_next_checked(&heap,
                              (mos_heap_block_t *)(void *)(heap.mem + heap.total_size),
                              &next));
    CHECK(!block_next_checked(&heap,
                              (mos_heap_block_t *)(void *)(heap.mem + heap.total_size - 1u),
                              &next));
    CHECK(!block_next_checked(&heap,
                              (mos_heap_block_t *)(void *)storage.bytes,
                              &next));
    block = (mos_heap_block_t *)(void *)heap.mem;
    block->state = 0u;
    CHECK(!block_next_checked(&heap, block, &next));
    block->state = MOS_HEAP_BLOCK_FREE;
    block->size = (uint16_t)(MOS_HEAP_ALIGN - 1u);
    CHECK(!block_next_checked(&heap, block, &next));
    block->size = (uint16_t)(MOS_HEAP_ALIGN + 1u);
    CHECK(!block_next_checked(&heap, block, &next));
    block->size = (uint16_t)(heap.total_size & ~(MOS_HEAP_ALIGN - 1u));
    CHECK(!block_next_checked(&heap, block, &next));
    CHECK(!heap_measure_unlocked(&invalid, NULL, NULL, NULL, NULL));
    CHECK(!heap_find_unlocked(&invalid, NULL).chain_valid);
    CHECK(mos_heap_reset(&heap));
    CHECK(heap_measure_unlocked(&heap, NULL, NULL, NULL, NULL));

    heap_counter_increment(NULL);
    heap_counter_increment(&counter);
    CHECK(counter == 1u);
    counter = UINT32_MAX;
    heap_counter_increment(&counter);
    CHECK(counter == UINT32_MAX);
    heap_note_corruption(NULL);
    heap.min_ever_free = 0u;
    heap_update_low_water_unlocked(&heap);
    CHECK(heap.min_ever_free == 0u);

    CHECK(mos_heap_reset(&heap));
    heap.min_ever_free = 0u;
    CHECK(!mos_heap_realloc(&heap, heap.mem + MOS_HEAP_HEADER_SIZE, UINT16_MAX));
    a = (uint8_t *)mos_heap_alloc(&heap, 16u);
    CHECK(a != NULL);
    CHECK(!mos_heap_realloc(&heap, a + 1u, 32u));
    CHECK(mos_heap_realloc(&heap, a, UINT16_MAX) == NULL);
    CHECK(mos_heap_owns(&heap, a));
    CHECK(mos_heap_free(&heap, a));
    CHECK(mos_heap_realloc(&heap, a, 32u) == NULL);

    CHECK(mos_heap_reset(&heap));
    a = (uint8_t *)mos_heap_alloc(&heap, 16u);
    b = (uint8_t *)mos_heap_alloc(&heap, 16u);
    CHECK(a != NULL && b != NULL);
    block = (mos_heap_block_t *)(void *)(a - MOS_HEAP_HEADER_SIZE);
    next = (mos_heap_block_t *)(void *)(b - MOS_HEAP_HEADER_SIZE);
    block->state = MOS_HEAP_BLOCK_FREE;
    next->state = MOS_HEAP_BLOCK_FREE;
    found = heap_find_unlocked(&heap, a);
    CHECK(!found.chain_valid);
    CHECK(mos_heap_alloc(&heap, 8u) == NULL);
    CHECK(!mos_heap_free(&heap, a));
    CHECK(mos_heap_realloc(&heap, a, 32u) == NULL);
    CHECK(!mos_heap_owns(&heap, a));
    CHECK(mos_heap_usable_size(&heap, a) == 0u);
    CHECK(!mos_heap_stats_snapshot(&heap, &stats));
    CHECK(heap.corruption_count != 0u);

    CHECK(mos_heap_reset(&heap));
    a = (uint8_t *)mos_heap_alloc(&heap, 16u);
    b = (uint8_t *)mos_heap_alloc(&heap, 16u);
    CHECK(a != NULL && b != NULL);
    CHECK(mos_heap_free(&heap, b));
    CHECK(mos_heap_free(&heap, a));

    puts("mos heap internal coverage selftest ok");
    return 0;
}
