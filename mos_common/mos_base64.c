/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * RFC4648 Base64：3 字节→4 字符；解码校验填充与字母表。
 */
#include "mos_base64.h"

#if MOS_COMMON_ENABLE_BASE64

static const char k_mos_base64_alphabet[65] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* 返回 [0,63]、padding(-2)、非法(-1)。 */
static int mos_base64_value(char c)
{
    if((c >= 'A') && (c <= 'Z'))
    {
        return c - 'A';
    }
    if((c >= 'a') && (c <= 'z'))
    {
        return c - 'a' + 26;
    }
    if((c >= '0') && (c <= '9'))
    {
        return c - '0' + 52;
    }
    if(c == '+')
    {
        return 62;
    }
    if(c == '/')
    {
        return 63;
    }
    if(c == '=')
    {
        return -2;
    }
    return -1;
}

int32_t mos_base64_encode(const void *input, size_t input_length,
                          char *output, size_t output_length)
{
    const uint8_t *p = (const uint8_t *)input;
    size_t out = 0u;
    size_t i;

    if(((input == NULL) && (input_length != 0u)) || (output == NULL) ||
       (input_length > (((size_t)INT32_MAX / 4u) * 3u)) ||
       (output_length <= MOS_BASE64_ENCODE_LEN(input_length)))
    {
        return -1;
    }

    for(i = 0u; (input_length - i) >= 3u; i += 3u)
    {
        uint32_t v = ((uint32_t)p[i] << 16) | ((uint32_t)p[i + 1u] << 8) |
                     (uint32_t)p[i + 2u];
        output[out++] = k_mos_base64_alphabet[(v >> 18) & 63u];
        output[out++] = k_mos_base64_alphabet[(v >> 12) & 63u];
        output[out++] = k_mos_base64_alphabet[(v >> 6) & 63u];
        output[out++] = k_mos_base64_alphabet[v & 63u];
    }

    if((input_length - i) == 1u)
    {
        uint32_t v = (uint32_t)p[i] << 16;
        output[out++] = k_mos_base64_alphabet[(v >> 18) & 63u];
        output[out++] = k_mos_base64_alphabet[(v >> 12) & 63u];
        output[out++] = '=';
        output[out++] = '=';
    }
    else if((input_length - i) == 2u)
    {
        uint32_t v = ((uint32_t)p[i] << 16) | ((uint32_t)p[i + 1u] << 8);
        output[out++] = k_mos_base64_alphabet[(v >> 18) & 63u];
        output[out++] = k_mos_base64_alphabet[(v >> 12) & 63u];
        output[out++] = k_mos_base64_alphabet[(v >> 6) & 63u];
        output[out++] = '=';
    }

    output[out] = '\0';
    return (int32_t)out;
}

int32_t mos_base64_decode(const char *input, size_t input_length,
                          void *output, size_t output_length)
{
    uint8_t *p = (uint8_t *)output;
    size_t out = 0u;
    size_t i;

    if((input == NULL) || (output == NULL) || ((input_length % 4u) != 0u))
    {
        return -1;
    }
    if(input_length == 0u)
    {
        return 0;
    }

    for(i = 0u; i < input_length; i += 4u)
    {
        int v0 = mos_base64_value(input[i]);
        int v1 = mos_base64_value(input[i + 1u]);
        int v2 = mos_base64_value(input[i + 2u]);
        int v3 = mos_base64_value(input[i + 3u]);
        uint32_t v;
        size_t bytes;

        if((v0 < 0) || (v1 < 0))
        {
            return -1;
        }
        if(((v2 == -2) || (v3 == -2)) && ((i + 4u) != input_length))
        {
            return -1;
        }
        v = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12);
        if((v2 < 0) && (v2 != -2))
        {
            return -1;
        }
        if((v3 < 0) && (v3 != -2))
        {
            return -1;
        }
        if((v2 == -2) && (v3 != -2))
        {
            return -1;
        }
        if(v2 == -2)
        {
            if((v1 & 0x0F) != 0)
            {
                return -1;
            }
        }
        else if(v3 == -2)
        {
            if((v2 & 0x03) != 0)
            {
                return -1;
            }
        }
        if(v2 != -2)
        {
            v |= (uint32_t)v2 << 6;
        }
        if(v3 != -2)
        {
            v |= (uint32_t)v3;
        }
        bytes = 3u - ((v2 == -2) ? 2u : ((v3 == -2) ? 1u : 0u));
        if((bytes > ((size_t)INT32_MAX - out)) ||
           (bytes > (output_length - out)))
        {
            return -1;
        }
        p[out++] = (uint8_t)(v >> 16);
        if(bytes > 1u)
        {
            p[out++] = (uint8_t)(v >> 8);
        }
        if(bytes > 2u)
        {
            p[out++] = (uint8_t)v;
        }
    }
    return (int32_t)out;
}

#endif /* MOS_COMMON_ENABLE_BASE64 */
