/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_frame_parser.h"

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

static int frame_prefix_case(const uint8_t *header, uint8_t header_len,
                             const uint8_t *prefix, size_t prefix_len,
                             uint16_t frame_start)
{
    mos_frame_cfg_t cfg;
    mos_frame_parser_t parser;
    uint8_t buffer[16];
    uint8_t frame[16];
    uint8_t payload = 0x5Au;
    uint16_t frame_len;
    uint16_t i;
    uint16_t ready_count = 0u;

    memset(&cfg, 0, sizeof(cfg));
    memcpy(cfg.header, header, header_len);
    cfg.header_len = header_len;
    cfg.length_off = header_len;
    cfg.length_size = 1u;
    cfg.max_payload = 1u;
    cfg.csum = MOS_FRAME_CSUM_NONE;
    frame_len = mos_frame_build(&cfg, NULL, 0u, &payload, 1u, frame,
                                sizeof(frame));
    if((frame_len == 0u) ||
       !mos_frame_parser_init(&parser, &cfg, buffer, sizeof(buffer)))
    {
        return 0;
    }

    for(i = 0u; i < prefix_len; ++i)
    {
        if(mos_frame_parser_feed(&parser, prefix[i]) == MOS_FRAME_READY)
        {
            ++ready_count;
        }
    }
    for(i = frame_start; i < frame_len; ++i)
    {
        if(mos_frame_parser_feed(&parser, frame[i]) == MOS_FRAME_READY)
        {
            const uint8_t *got;
            const uint8_t *got_payload;
            uint16_t got_len;
            uint16_t got_payload_len;

            if(!mos_frame_parser_take(&parser, &got, &got_len, &got_payload,
                                     &got_payload_len) ||
               (got_len != frame_len) || (got_payload_len != 1u) ||
               (got_payload[0] != payload) ||
               (memcmp(got, frame, frame_len) != 0))
            {
                return 0;
            }
            ++ready_count;
        }
    }
    return ready_count == 1u;
}

int main(void)
{
    mos_frame_cfg_t cfg;
    mos_frame_parser_t p;
    uint8_t mem[64];
    uint8_t frame[64];
    uint8_t payload[] = { 0xAAu, 0xBBu };
    uint16_t n;
    uint16_t i;
    const uint8_t *f = NULL;
    const uint8_t *pl = NULL;
    uint16_t fl = 0u;
    uint16_t pll = 0u;
    const uint8_t header3[] = {0xAAu, 0xAAu, 0x55u};
    const uint8_t prefix3a[] = {0xAAu};
    const uint8_t prefix3b[] = {0xAAu, 0xAAu};
    const uint8_t prefix3c[] = {0x12u};
    const uint8_t prefix3d[] = {0xAAu, 0x12u};
    const uint8_t header4[] = {0xAAu, 0x55u, 0xAAu, 0x56u};
    const uint8_t prefix4[] = {0xAAu, 0x55u, 0xAAu, 0x55u};
    int failures = 0;

    memset(&cfg, 0, sizeof(cfg));
    cfg.header[0] = 0xA5u;
    cfg.header_len = 1u;
    cfg.length_off = 1u;
    cfg.length_size = 1u;
    cfg.max_payload = 32u;
    cfg.csum = MOS_FRAME_CSUM_CRC16_MODBUS;
    cfg.csum_incl_header = 1u;

    n = mos_frame_build(&cfg, NULL, 0u, payload, 2u, frame, sizeof(frame));
    CHECK(n == 6u); /* hdr+len+2payload+crc2 */

    CHECK(mos_frame_parser_init(&p, &cfg, mem, sizeof(mem)));
    for(i = 0u; i < n; i++)
    {
        mos_frame_status_t st = mos_frame_parser_feed(&p, frame[i]);
        if(i + 1u < n)
        {
            CHECK(st == MOS_FRAME_MORE);
        }
        else
        {
            CHECK(st == MOS_FRAME_READY);
        }
    }
    CHECK(mos_frame_parser_take(&p, &f, &fl, &pl, &pll));
    CHECK(fl == n && pll == 2u && pl[0] == 0xAAu && pl[1] == 0xBBu);

    if(!frame_prefix_case(header3, sizeof(header3), prefix3a,
                          sizeof(prefix3a), 0u))
    {
        puts("FAIL frame prefix AA");
        ++failures;
    }
    if(!frame_prefix_case(header3, sizeof(header3), prefix3b,
                          sizeof(prefix3b), 0u))
    {
        puts("FAIL frame prefix AA AA");
        ++failures;
    }
    if(!frame_prefix_case(header3, sizeof(header3), prefix3c,
                          sizeof(prefix3c), 0u))
    {
        puts("FAIL frame prefix no overlap");
        ++failures;
    }
    if(!frame_prefix_case(header3, sizeof(header3), prefix3d,
                          sizeof(prefix3d), 0u))
    {
        puts("FAIL frame prefix failed candidate");
        ++failures;
    }
    if(!frame_prefix_case(header4, sizeof(header4), prefix4,
                          sizeof(prefix4), 2u))
    {
        puts("FAIL frame prefix overlap k>1");
        ++failures;
    }
    if(failures != 0)
    {
        return 1;
    }

    printf("PASS mos_frame_parser_selftest\n");
    return 0;
}
