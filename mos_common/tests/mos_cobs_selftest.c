/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_cobs.h"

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

int main(void)
{
    uint8_t in[] = { 0x11u, 0x00u, 0x22u };
    uint8_t in2[] = { 0x33u, 0x00u, 0x44u };
    uint8_t enc[16];
    uint8_t enc2[16];
    uint8_t dec[16];
    size_t n;
    size_t n2;
    size_t m;
    mos_cobs_decoder_t d;
    uint8_t buf[16];
    size_t flen = 0u;
    int failures = 0;

    mos_cobs_decoder_release(NULL);
    n = mos_cobs_encode(in, sizeof(in), enc, sizeof(enc));
    CHECK(n > 0u);
    m = mos_cobs_decode(enc, n, dec, sizeof(dec));
    CHECK(m == sizeof(in) && memcmp(dec, in, m) == 0);

    mos_cobs_decoder_init(&d, buf, sizeof(buf));
    for(m = 0u; m < n; m++)
    {
        CHECK(mos_cobs_decoder_feed(&d, enc[m]) == MOS_COBS_NEED_MORE);
    }
    CHECK(mos_cobs_decoder_feed(&d, 0u) == MOS_COBS_FRAME_READY);
    CHECK(mos_cobs_decoder_frame(&d, &flen) != NULL);
    CHECK(flen == sizeof(in) && memcmp(buf, in, flen) == 0);

    n2 = mos_cobs_encode(in2, sizeof(in2), enc2, sizeof(enc2));
    CHECK(n2 > 1u);
    if(mos_cobs_decoder_feed(&d, enc2[0]) != MOS_COBS_BUSY)
    {
        puts("FAIL COBS feed while ready is BUSY");
        ++failures;
    }
    if((mos_cobs_decoder_frame(&d, &flen) != buf) ||
       (flen != sizeof(in)) || (memcmp(buf, in, sizeof(in)) != 0))
    {
        puts("FAIL COBS ready frame preserved");
        ++failures;
    }

    mos_cobs_decoder_release(&d);
    if((mos_cobs_decoder_frame(&d, &flen) != NULL) || (flen != 0u))
    {
        puts("FAIL COBS release clears ready frame");
        ++failures;
        mos_cobs_decoder_init(&d, buf, sizeof(buf));
    }
    CHECK(mos_cobs_decoder_feed(&d, enc2[0]) == MOS_COBS_NEED_MORE);
    for(m = 1u; m < n2; m++)
    {
        CHECK(mos_cobs_decoder_feed(&d, enc2[m]) == MOS_COBS_NEED_MORE);
    }
    CHECK(mos_cobs_decoder_feed(&d, 0u) == MOS_COBS_FRAME_READY);
    CHECK(mos_cobs_decoder_frame(&d, &flen) == buf);
    CHECK(flen == sizeof(in2) && memcmp(buf, in2, flen) == 0);

    if(failures != 0)
    {
        return 1;
    }

    printf("PASS mos_cobs_selftest\n");
    return 0;
}
