/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* Build: gcc -std=c99 -Wall -Wextra -Werror -I . mos_pool_internal_cov_selftest.c -o mos_pool_internal_cov_selftest */
#include <stdio.h>
#include <string.h>

#include "mos_pool.c"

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

/* 内部覆盖测试：直接调用 mos_pool.c 静态位图函数与公开 API，
 * 覆盖空指针/非法配置/越界索引等防护分支和分配归属判定。 */
int main(void)
{
    uint8_t mem[4] = { 0u, 0u, 0u, 0u };
    uint8_t bits[1] = { 0u };
    mos_pool_t valid = { mem, bits, 2u, 2u, 0u, 0u, 0u };
    mos_pool_t bad;

    memset(&bad, 0, sizeof(bad));
    CHECK(!pool_bit_free(NULL, 0u));
    CHECK(!pool_bit_free(&bad, 0u));
    CHECK(!pool_bit_free(&valid, 2u));
    pool_bit_mark_free(NULL, 0u);
    pool_bit_mark_free(&bad, 0u);
    pool_bit_mark_free(&valid, 2u);
    pool_bit_mark_used(NULL, 0u);
    pool_bit_mark_used(&bad, 0u);
    pool_bit_mark_used(&valid, 2u);
    CHECK(pool_bit_free(&valid, 0u));
    pool_bit_mark_used(&valid, 0u);
    CHECK(!pool_bit_free(&valid, 0u));
    pool_bit_mark_free(&valid, 0u);
    CHECK(pool_bit_free(&valid, 0u));

    CHECK(mos_pool_alloc(NULL) == NULL);
    bad.mem = NULL;
    bad.bitmap = bits;
    bad.block_size = 1u;
    bad.num_blocks = 1u;
    CHECK(mos_pool_alloc(&bad) == NULL);
    bad.mem = mem;
    bad.bitmap = NULL;
    CHECK(mos_pool_alloc(&bad) == NULL);
    bad.bitmap = bits;
    bad.block_size = 0u;
    CHECK(mos_pool_alloc(&bad) == NULL);
    bad.block_size = 1u;
    bad.num_blocks = 0u;
    CHECK(mos_pool_alloc(&bad) == NULL);
    CHECK(mos_pool_alloc(&valid) == mem);

    CHECK(!mos_pool_owns(NULL, mem));
    bad = valid;
    bad.mem = NULL;
    CHECK(!mos_pool_owns(&bad, mem));
    bad = valid;
    bad.block_size = 0u;
    CHECK(!mos_pool_owns(&bad, mem));
    bad.block_size = 1u;
    bad.num_blocks = 0u;
    CHECK(!mos_pool_owns(&bad, mem));
    CHECK(mos_pool_owns(&valid, mem));
    puts("mos pool internal coverage selftest ok");
    return 0;
}
