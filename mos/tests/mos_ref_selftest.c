/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖引用计数、弱句柄、失效与最后释放回调。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I . mos_core.c mos_hsm.c mos_coop.c mos_preempt.c mos_pool.c mos_ref.c tests/mos_ref_selftest.c -o mos_ref_selftest
 */
#include "mos_ref.h"
#include "mos_port.h"

#include <stdio.h>
#include <assert.h>
#include <string.h>

typedef struct {
    uint32_t finalizer_count;
    uint32_t last_value;
} test_ctx_t;

/* 最后释放回调：记录调用次数与释放前 payload 的终值，验证回调时机。 */
static void finalizer(void *owner, void *payload)
{
    test_ctx_t *ctx = (test_ctx_t *)owner;
    uint32_t *value = (uint32_t *)payload;

    if(ctx != NULL)
    {
        ctx->finalizer_count++;
        ctx->last_value = (value != NULL) ? *value : 0u;
    }
}

/* 主测试：覆盖引用计数的分配参数校验、retain/release 配对、
 * 归零后对象失效与 finalizer 回调、池块归还、尺寸回绕保护
 * 和计数到 UINT16_MAX 的上限饱和。 */
int main(void)
{
    enum { BLOCK_SIZE = 64u, BLOCK_COUNT = 4u };
    MOS_POOL_DEF(pool_box, BLOCK_SIZE, BLOCK_COUNT);
    test_ctx_t ctx;
    uint32_t *value;
    uint32_t i;
    {
        uint8_t bitmap[1] = { 0u };
        mos_pool_t no_mem = { NULL, bitmap, BLOCK_SIZE, 1u, 0u, 0u, 0u };
        if(mos_ref_alloc(&no_mem, 1u, NULL, NULL) != NULL ||
           mos_ref_alloc(&pool_box, BLOCK_SIZE, NULL, NULL) != NULL)
        {
            return 17;
        }
    }

    memset(&ctx, 0, sizeof(ctx));
    if(mos_ref_alloc(NULL, 1u, NULL, NULL) != NULL ||
       mos_ref_alloc(&pool_box, 0u, NULL, NULL) != NULL ||
       mos_ref_retain(NULL) != NULL || mos_ref_release(NULL) != 0u ||
       mos_ref_count(NULL) != 0u || mos_ref_size(NULL) != 0u ||
       mos_ref_owner(NULL) != NULL || mos_ref_valid(NULL))
    {
        return 10;
    }
    {
        MOS_POOL_DEF(odd_ref_pool, 65u, 2u);
        mos_pool_t manual;
        uint8_t bits[1];
        void *a, *b;
        assert(mos_pool_init(&manual, odd_ref_pool_storage.bytes + 1u, bits, 64u, 2u));
        assert(mos_ref_alloc(&manual, 4u, NULL, NULL) == NULL);
        assert(mos_pool_free_count(&manual) == 2u);
        assert(mos_pool_init(&manual, odd_ref_pool_storage.bytes, bits, 65u, 2u));
        assert(mos_ref_alloc(&manual, 4u, NULL, NULL) == NULL);
        assert(mos_pool_free_count(&manual) == 2u);
        a = mos_ref_alloc(&odd_ref_pool, 4u, NULL, NULL);
        b = mos_ref_alloc(&odd_ref_pool, 4u, NULL, NULL);
        assert(a != NULL && b != NULL && a != b);
        assert(mos_ref_release(a) == 0u);
        assert(mos_ref_release(b) == 0u);
    }
    if(!mos_pool_init(&pool_box, pool_box_storage.bytes, pool_box_bitmap,
                      BLOCK_SIZE, BLOCK_COUNT))
    {
        return 1;
    }

    /* sizeof(header) + payload_size 不得在 uint16_t 中回绕。 */
    if(mos_ref_alloc(&pool_box, UINT16_MAX, NULL, NULL) != NULL ||
       mos_pool_free_count(&pool_box) != BLOCK_COUNT)
    {
        return 9;
    }

    value = (uint32_t *)mos_ref_alloc(&pool_box, sizeof(uint32_t), &ctx, finalizer);
    if(value == NULL)
    {
        return 2;
    }
    *value = 0x12345678u;
    if(mos_ref_count(value) != 1u || mos_ref_size(value) != sizeof(uint32_t))
    {
        return 3;
    }
    if(mos_ref_owner(value) != &ctx || !mos_ref_valid(value))
    {
        return 11;
    }
    if(mos_ref_retain(value) == NULL || mos_ref_count(value) != 2u)
    {
        return 4;
    }
    if(mos_ref_release(value) != 1u)
    {
        return 5;
    }
    if(mos_ref_release(value) != 0u)
    {
        return 6;
    }
    if(ctx.finalizer_count != 1u || ctx.last_value != 0x12345678u)
    {
        return 7;
    }
    if(mos_ref_count(value) != 0u || mos_ref_size(value) != 0u ||
       mos_ref_owner(value) != NULL || mos_ref_valid(value) ||
       mos_ref_retain(value) != NULL || mos_ref_release(value) != 0u)
    {
        return 12;
    }
    if(mos_pool_free_count(&pool_box) != BLOCK_COUNT)
    {
        return 8;
    }

    value = (uint32_t *)mos_ref_alloc(&pool_box, 1u, NULL, NULL);
    if(value == NULL)
    {
        return 13;
    }
    for(i = 1u; i < UINT16_MAX; ++i)
    {
        if(mos_ref_retain(value) == NULL)
        {
            return 14;
        }
    }
    if(mos_ref_count(value) != UINT16_MAX || mos_ref_retain(value) != NULL)
    {
        return 15;
    }
    for(i = UINT16_MAX; i > 0u; --i)
    {
        uint16_t expected = (uint16_t)(i - 1u);
        if(mos_ref_release(value) != expected)
        {
            return 16;
        }
    }

    puts("mos ref selftest ok");
    return 0;
}
