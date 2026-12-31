/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_sha256.h"

#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do                                                                         \
    {                                                                          \
        if(!(cond))                                                            \
        {                                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            return 1;                                                          \
        }                                                                      \
    } while(0)

static int hex_nibble(char c)
{
    if((c >= '0') && (c <= '9'))
    {
        return c - '0';
    }
    if((c >= 'a') && (c <= 'f'))
    {
        return c - 'a' + 10;
    }
    if((c >= 'A') && (c <= 'F'))
    {
        return c - 'A' + 10;
    }
    return -1;
}

static int parse_hex32(const char *hex, uint8_t out[32])
{
    size_t i;
    for(i = 0u; i < 32u; i++)
    {
        int hi = hex_nibble(hex[i * 2u]);
        int lo = hex_nibble(hex[i * 2u + 1u]);
        if((hi < 0) || (lo < 0))
        {
            return -1;
        }
        out[i] = (uint8_t)(((unsigned)hi << 4) | (unsigned)lo);
    }
    return 0;
}

int main(void)
{
    static const char *abc_digest_hex =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    uint8_t expect[32];
    uint8_t digest[32];
    mos_sha256_ctx_t ctx;

    CHECK(parse_hex32(abc_digest_hex, expect) == 0);

    mos_sha256_oneshot("abc", 3u, digest);
    CHECK(memcmp(digest, expect, 32) == 0);

    mos_sha256_init(&ctx);
    mos_sha256_update(&ctx, "a", 1u);
    mos_sha256_update(&ctx, "bc", 2u);
    mos_sha256_final(&ctx, digest);
    CHECK(memcmp(digest, expect, 32) == 0);

    printf("PASS mos_sha256_selftest\n");
    return 0;
}
