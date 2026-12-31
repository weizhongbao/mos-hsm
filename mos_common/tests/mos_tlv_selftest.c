/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_tlv.h"

#include <stdio.h>
#include <stdint.h>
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

typedef struct
{
    int count;
    uint8_t last_tag;
} walk_ctx_t;

static bool walk_count(uint8_t tag, const uint8_t *val, uint8_t len, void *ctx)
{
    walk_ctx_t *c = (walk_ctx_t *)ctx;
    (void)val;
    (void)len;
    c->count++;
    c->last_tag = tag;
    return true;
}

int main(void)
{
    uint8_t mem[64];
    mos_tlv_buf_t b;
    const uint8_t *val = NULL;
    uint8_t len = 0u;
    walk_ctx_t wc;
    uint16_t u16;
    uint32_t u32;

    CHECK(mos_tlv_buf_init(&b, mem, (uint16_t)sizeof(mem)));
    CHECK(mos_tlv_put_u8(&b, 0x01u, 0xABu));
    CHECK(mos_tlv_put_u16_le(&b, 0x02u, 0x1234u));
    CHECK(mos_tlv_put_u32_le(&b, 0x03u, 0x89ABCDEFu));
    CHECK(mos_tlv_put(&b, 0x10u, "hi", 2u));

    CHECK(mos_tlv_find(mem, b.length, 0x01u, &val, &len));
    CHECK(len == 1u && val[0] == 0xABu);

    CHECK(mos_tlv_find(mem, b.length, 0x02u, &val, &len));
    CHECK(len == 2u);
    u16 = (uint16_t)(val[0] | ((uint16_t)val[1] << 8));
    CHECK(u16 == 0x1234u);

    CHECK(mos_tlv_find(mem, b.length, 0x03u, &val, &len));
    CHECK(len == 4u);
    u32 = (uint32_t)val[0] | ((uint32_t)val[1] << 8) |
          ((uint32_t)val[2] << 16) | ((uint32_t)val[3] << 24);
    CHECK(u32 == 0x89ABCDEFu);

    CHECK(mos_tlv_find(mem, b.length, 0x10u, &val, &len));
    CHECK(len == 2u && val[0] == 'h' && val[1] == 'i');
    CHECK(!mos_tlv_find(mem, b.length, 0xFFu, &val, &len));

    wc.count = 0;
    wc.last_tag = 0u;
    CHECK(mos_tlv_foreach(mem, b.length, walk_count, &wc));
    CHECK(wc.count == 4);
    CHECK(wc.last_tag == 0x10u);

    /* truncated: first TLV is 3 bytes, length=4 leaves orphan tag byte */
    CHECK(!mos_tlv_foreach(mem, 4u, walk_count, &wc));

    mos_tlv_buf_reset(&b);
    CHECK(b.length == 0u);
    /* capacity too small */
    {
        uint8_t tiny[3];
        mos_tlv_buf_t t;
        CHECK(mos_tlv_buf_init(&t, tiny, 3u));
        CHECK(!mos_tlv_put_u16_le(&t, 1u, 1u)); /* needs 4 */
        CHECK(mos_tlv_put_u8(&t, 1u, 9u));      /* needs 3 */
    }

    printf("PASS mos_tlv_selftest\n");
    return 0;
}
