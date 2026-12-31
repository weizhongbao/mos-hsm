/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * SHA-256（FIPS 180-4）：块压缩 + 流式填充。
 * 大端字手工拼装；无查表加速以外的额外 RAM。
 */
#include "mos_sha256.h"

#if MOS_COMMON_ENABLE_SHA256

#include <string.h>

/* 轮常量 K[0..63] */
static const uint32_t k_mos_sha256_round[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static uint32_t mos_sha256_rotr32(uint32_t x, uint8_t n)
{
    return (x >> n) | (x << (32u - n));
}

static uint32_t mos_sha256_load_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void mos_sha256_store_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void mos_sha256_compress(mos_sha256_ctx_t *ctx, const uint8_t *block)
{
    uint32_t w[64];
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
    uint32_t e;
    uint32_t f;
    uint32_t g;
    uint32_t h;
    uint8_t i;

    for(i = 0u; i < 16u; i++)
    {
        w[i] = mos_sha256_load_be32(block + (size_t)i * 4u);
    }
    for(i = 16u; i < 64u; i++)
    {
        uint32_t s0 = mos_sha256_rotr32(w[i - 15u], 7u) ^
                      mos_sha256_rotr32(w[i - 15u], 18u) ^
                      (w[i - 15u] >> 3);
        uint32_t s1 = mos_sha256_rotr32(w[i - 2u], 17u) ^
                      mos_sha256_rotr32(w[i - 2u], 19u) ^
                      (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    a = ctx->state[0];
    b = ctx->state[1];
    c = ctx->state[2];
    d = ctx->state[3];
    e = ctx->state[4];
    f = ctx->state[5];
    g = ctx->state[6];
    h = ctx->state[7];

    for(i = 0u; i < 64u; i++)
    {
        uint32_t s1 = mos_sha256_rotr32(e, 6u) ^ mos_sha256_rotr32(e, 11u) ^
                      mos_sha256_rotr32(e, 25u);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + k_mos_sha256_round[i] + w[i];
        uint32_t s0 = mos_sha256_rotr32(a, 2u) ^ mos_sha256_rotr32(a, 13u) ^
                      mos_sha256_rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

void mos_sha256_init(mos_sha256_ctx_t *ctx)
{
    static const uint32_t iv[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };

    if(ctx == NULL)
    {
        return;
    }
    memcpy(ctx->state, iv, sizeof(iv));
    ctx->total_bytes = 0u;
    ctx->block_len = 0u;
}

void mos_sha256_update(mos_sha256_ctx_t *ctx, const void *data, size_t length)
{
    const uint8_t *p = (const uint8_t *)data;

    if((ctx == NULL) || (length == 0u) || (data == NULL))
    {
        return;
    }

    ctx->total_bytes += length;
    if(ctx->block_len != 0u)
    {
        size_t need = MOS_SHA256_BLOCK_SIZE - ctx->block_len;
        if(need > length)
        {
            need = length;
        }
        memcpy(ctx->block + ctx->block_len, p, need);
        ctx->block_len += need;
        p += need;
        length -= need;
        if(ctx->block_len == MOS_SHA256_BLOCK_SIZE)
        {
            mos_sha256_compress(ctx, ctx->block);
            ctx->block_len = 0u;
        }
    }
    while(length >= MOS_SHA256_BLOCK_SIZE)
    {
        mos_sha256_compress(ctx, p);
        p += MOS_SHA256_BLOCK_SIZE;
        length -= MOS_SHA256_BLOCK_SIZE;
    }
    if(length != 0u)
    {
        memcpy(ctx->block, p, length);
        ctx->block_len = length;
    }
}

void mos_sha256_final(mos_sha256_ctx_t *ctx,
                      uint8_t digest[MOS_SHA256_DIGEST_SIZE])
{
    uint64_t bit_len;
    uint8_t pad = 0x80u;
    uint8_t zero = 0u;
    uint8_t len_be[8];
    uint8_t i;

    if((ctx == NULL) || (digest == NULL))
    {
        return;
    }

    bit_len = ctx->total_bytes * 8u;
    mos_sha256_update(ctx, &pad, 1u);
    ctx->total_bytes -= 1u;
    while(ctx->block_len != 56u)
    {
        mos_sha256_update(ctx, &zero, 1u);
        ctx->total_bytes -= 1u;
    }
    for(i = 0u; i < 8u; i++)
    {
        len_be[i] = (uint8_t)(bit_len >> ((7u - i) * 8u));
    }
    mos_sha256_update(ctx, len_be, 8u);

    for(i = 0u; i < 8u; i++)
    {
        mos_sha256_store_be32(digest + (size_t)i * 4u, ctx->state[i]);
    }
    memset(ctx, 0, sizeof(*ctx));
}

void mos_sha256_oneshot(const void *data, size_t length,
                        uint8_t digest[MOS_SHA256_DIGEST_SIZE])
{
    mos_sha256_ctx_t ctx;
    mos_sha256_init(&ctx);
    mos_sha256_update(&ctx, data, length);
    mos_sha256_final(&ctx, digest);
}

#endif /* MOS_COMMON_ENABLE_SHA256 */
