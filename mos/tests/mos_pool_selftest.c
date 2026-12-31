/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖定长池初始化、分配/释放、对齐和空闲块统计。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I . mos_pool.c mos_pool_selftest.c -o mos_pool_selftest
 */
#include "mos_pool.h"
#include "mos_port.h"

#include <stdio.h>
#include <assert.h>
MOS_POOL_DEF(odd_pool, 17u, 9u);
MOS_POOL_DEF(zero_pool, 8u, 4u);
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

/* 主测试：覆盖空指针防护、初始化参数校验、非对齐块尺寸分配、
 * 池耗尽、非法/重复释放被拒、reset 复位和 owns 归属边界。 */
int main(void)
{
    void *odd[9];
    unsigned j;

    assert(mos_pool_alloc(NULL) == NULL);
    assert(!mos_pool_owns(NULL, odd));
    assert(mos_pool_free_count(NULL) == 0u);
    assert(mos_pool_block_size(NULL) == 0u);
    assert(mos_pool_capacity(NULL) == 0u);
    mos_pool_reset(NULL);
    mos_pool_free(NULL, NULL);

    assert(mos_pool_free_count(&odd_pool) == 9u);
    assert(mos_pool_alloc(&zero_pool) != NULL);
    assert(mos_pool_free_count(&zero_pool) == 3u);
    mos_pool_reset(&zero_pool);
    assert(mos_pool_free_count(&zero_pool) == 4u);

    for(j = 0; j < 9; j++)
    {
        odd[j] = mos_pool_alloc(&odd_pool);
        assert(odd[j] != NULL);
        assert((uintptr_t)odd[j] % MOS_POOL_ALIGNMENT == 0u);
    }
    assert(mos_pool_alloc(&odd_pool) == NULL);
    mos_pool_free(&odd_pool, (uint8_t *)odd[0] + 1u);
    assert(mos_pool_free_count(&odd_pool) == 0u);
    mos_pool_free(&odd_pool, odd[0]);
    mos_pool_free(&odd_pool, odd[0]);
    assert(mos_pool_free_count(&odd_pool) == 1u);
    mos_pool_reset(&odd_pool);
    assert(mos_pool_free_count(&odd_pool) == 9u);
    enum { BLOCK_SIZE = 16u, BLOCK_COUNT = 8u };
    static uint8_t mem[BLOCK_SIZE * BLOCK_COUNT];
    static uint8_t bitmap[MOS_POOL_BITMAP_BYTES(BLOCK_COUNT)];
    mos_pool_t pool;
    mos_pool_t invalid;
    void *ptrs[BLOCK_COUNT];
    uint16_t i;

    memset(&invalid, 0, sizeof(invalid));
    assert(!mos_pool_init(NULL, mem, bitmap, BLOCK_SIZE, BLOCK_COUNT));
    assert(!mos_pool_init(&invalid, NULL, bitmap, BLOCK_SIZE, BLOCK_COUNT));
    assert(!mos_pool_init(&invalid, mem, NULL, BLOCK_SIZE, BLOCK_COUNT));
    assert(!mos_pool_init(&invalid, mem, bitmap, 0u, BLOCK_COUNT));
    assert(!mos_pool_init(&invalid, mem, bitmap, BLOCK_SIZE, 0u));
    assert(mos_pool_alloc(&invalid) == NULL);
    assert(mos_pool_free_count(&invalid) == 0u);
    mos_pool_reset(&invalid);

    if(!mos_pool_init(&pool, mem, bitmap, BLOCK_SIZE, BLOCK_COUNT))
    {
        return 1;
    }
    if(mos_pool_capacity(&pool) != BLOCK_COUNT || mos_pool_block_size(&pool) != BLOCK_SIZE)
    {
        return 2;
    }
    if(mos_pool_free_count(&pool) != BLOCK_COUNT)
    {
        return 3;
    }

    memset(ptrs, 0, sizeof(ptrs));
    for(i = 0u; i < BLOCK_COUNT; i++)
    {
        ptrs[i] = mos_pool_alloc(&pool);
        if(ptrs[i] == NULL)
        {
            return 4;
        }
        if(ptrs[i] != mem + (uint32_t)i * BLOCK_SIZE)
        {
            return 14;
        }
    }
    if(mos_pool_alloc(&pool) != NULL)
    {
        return 5;
    }
    if(mos_pool_free_count(&pool) != 0u)
    {
        return 6;
    }

    if(!mos_pool_owns(&pool, ptrs[0]))
    {
        return 7;
    }
    if(mos_pool_owns(&pool, NULL) ||
       mos_pool_owns(&pool, (uint8_t *)mem + 1u) ||
       mos_pool_owns(&pool, (void *)(uintptr_t)((uintptr_t)mem - 1u)) ||
       mos_pool_owns(&pool, (uint8_t *)mem + sizeof(mem)))
    {
        return 10;
    }
    mos_pool_free(&pool, NULL);
    mos_pool_free(&pool, (uint8_t *)mem + 1u);
    mos_pool_free(&pool, (void *)(uintptr_t)((uintptr_t)mem - 1u));
    mos_pool_free(&pool, (uint8_t *)mem + sizeof(mem));
    mos_pool_free(&pool, ptrs[0]);
    if(mos_pool_free_count(&pool) != 1u)
    {
        return 8;
    }
    if(mos_pool_alloc(&pool) != ptrs[0])
    {
        return 9;
    }
    mos_pool_free(&pool, ptrs[1]);
    mos_pool_free(&pool, ptrs[2]);
    if(mos_pool_alloc(&pool) != ptrs[2] ||
       mos_pool_alloc(&pool) != ptrs[1])
    {
        return 11;
    }

    mos_pool_reset(&pool);
    for(j = 0u; j < 10000u; j++)
    {
        void *item = mos_pool_alloc(&pool);

        if(item == NULL)
        {
            return 12;
        }
        mos_pool_free(&pool, item);
    }
    if(mos_pool_free_count(&pool) != BLOCK_COUNT)
    {
        return 13;
    }

    puts("mos pool selftest ok");
    return 0;
}
