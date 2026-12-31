/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_base64.h"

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
    char enc[64];
    uint8_t dec[32];
    int32_t n;
    int failures = 0;

    /* RFC4648 vectors */
    n = mos_base64_encode("", 0u, enc, sizeof(enc));
    CHECK(n == 0);
    CHECK(enc[0] == '\0');

    n = mos_base64_encode("f", 1u, enc, sizeof(enc));
    CHECK(n == 4);
    CHECK(strcmp(enc, "Zg==") == 0);

    n = mos_base64_encode("fo", 2u, enc, sizeof(enc));
    CHECK(n == 4);
    CHECK(strcmp(enc, "Zm8=") == 0);

    n = mos_base64_encode("foo", 3u, enc, sizeof(enc));
    CHECK(n == 4);
    CHECK(strcmp(enc, "Zm9v") == 0);

    n = mos_base64_encode("foobar", 6u, enc, sizeof(enc));
    CHECK(n == 8);
    CHECK(strcmp(enc, "Zm9vYmFy") == 0);

    n = mos_base64_decode("Zm9vYmFy", 8u, dec, sizeof(dec));
    CHECK(n == 6);
    CHECK(memcmp(dec, "foobar", 6u) == 0);

    n = mos_base64_decode("Zg==", 4u, dec, sizeof(dec));
    CHECK(n == 1);
    CHECK(dec[0] == 'f');

    n = mos_base64_decode("QQ=B", 4u, dec, sizeof(dec));
    if(n != -1)
    {
        puts("FAIL reject QQ=B");
        ++failures;
    }
    n = mos_base64_decode("QR==", 4u, dec, sizeof(dec));
    if(n != -1)
    {
        puts("FAIL reject QR==");
        ++failures;
    }
    n = mos_base64_decode("QUJ=", 4u, dec, sizeof(dec));
    if(n != -1)
    {
        puts("FAIL reject QUJ=");
        ++failures;
    }

    n = mos_base64_decode("QQ==", 4u, dec, sizeof(dec));
    CHECK(n == 1 && dec[0] == 'A');
    n = mos_base64_decode("QUI=", 4u, dec, sizeof(dec));
    CHECK(n == 2 && dec[0] == 'A' && dec[1] == 'B');

    CHECK(MOS_BASE64_ENCODE_LEN(3u) == 4u);
    CHECK(MOS_BASE64_DECODE_MAX(4u) == 3u);
    CHECK(mos_base64_encode("x", 1u, enc, 4u) < 0); /* 需 ENCODE_LEN+1 */

    if(failures != 0)
    {
        return 1;
    }

    printf("PASS mos_base64_selftest\n");
    return 0;
}
