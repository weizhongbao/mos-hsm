/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_tlv.h"

#if MOS_COMMON_ENABLE_TLV

#include <string.h>

bool mos_tlv_buf_init(mos_tlv_buf_t *b, uint8_t *mem, uint16_t capacity)
{
    if((b == NULL) || (mem == NULL) || (capacity == 0u))
    {
        return false;
    }
    b->buf = mem;
    b->capacity = capacity;
    b->length = 0u;
    return true;
}

void mos_tlv_buf_reset(mos_tlv_buf_t *b)
{
    if(b != NULL)
    {
        b->length = 0u;
    }
}

bool mos_tlv_put(mos_tlv_buf_t *b, uint8_t tag, const void *val, uint8_t len)
{
    uint16_t need;

    if((b == NULL) || (b->buf == NULL) || ((len > 0u) && (val == NULL)))
    {
        return false;
    }
    need = (uint16_t)(2u + len);
    if((uint16_t)(b->capacity - b->length) < need)
    {
        return false;
    }
    b->buf[b->length++] = tag;
    b->buf[b->length++] = len;
    if(len > 0u)
    {
        memcpy(&b->buf[b->length], val, len);
        b->length = (uint16_t)(b->length + len);
    }
    return true;
}

bool mos_tlv_put_u8(mos_tlv_buf_t *b, uint8_t tag, uint8_t v)
{
    return mos_tlv_put(b, tag, &v, 1u);
}

bool mos_tlv_put_u16_le(mos_tlv_buf_t *b, uint8_t tag, uint16_t v)
{
    uint8_t raw[2];
    raw[0] = (uint8_t)(v & 0xFFu);
    raw[1] = (uint8_t)((v >> 8) & 0xFFu);
    return mos_tlv_put(b, tag, raw, 2u);
}

bool mos_tlv_put_u32_le(mos_tlv_buf_t *b, uint8_t tag, uint32_t v)
{
    uint8_t raw[4];
    raw[0] = (uint8_t)(v & 0xFFu);
    raw[1] = (uint8_t)((v >> 8) & 0xFFu);
    raw[2] = (uint8_t)((v >> 16) & 0xFFu);
    raw[3] = (uint8_t)((v >> 24) & 0xFFu);
    return mos_tlv_put(b, tag, raw, 4u);
}

bool mos_tlv_view_init(mos_tlv_view_t *v, const uint8_t *buf, uint16_t length)
{
    if((v == NULL) || ((length > 0u) && (buf == NULL)))
    {
        return false;
    }
    v->buf = buf;
    v->length = length;
    v->offset = 0u;
    return true;
}

bool mos_tlv_find(const uint8_t *buf, uint16_t length, uint8_t tag,
                  const uint8_t **val_out, uint8_t *len_out)
{
    uint16_t off = 0u;

    if((val_out == NULL) || (len_out == NULL) ||
       ((length > 0u) && (buf == NULL)))
    {
        return false;
    }
    while((uint16_t)(length - off) >= 2u)
    {
        uint8_t t = buf[off];
        uint8_t l = buf[off + 1u];
        uint16_t rem = (uint16_t)(length - off - 2u);
        if((uint16_t)l > rem)
        {
            return false;
        }
        if(t == tag)
        {
            *val_out = &buf[off + 2u];
            *len_out = l;
            return true;
        }
        off = (uint16_t)(off + 2u + (uint16_t)l);
    }
    return false;
}

bool mos_tlv_foreach(const uint8_t *buf, uint16_t length,
                     mos_tlv_walk_fn_t fn, void *ctx)
{
    uint16_t off = 0u;

    if((fn == NULL) || ((length > 0u) && (buf == NULL)))
    {
        return false;
    }
    while(off < length)
    {
        uint8_t t;
        uint8_t l;
        if((uint16_t)(length - off) < 2u)
        {
            return false;
        }
        t = buf[off];
        l = buf[off + 1u];
        if((uint16_t)l > (uint16_t)(length - off - 2u))
        {
            return false;
        }
        if(!fn(t, &buf[off + 2u], l, ctx))
        {
            return true;
        }
        off = (uint16_t)(off + 2u + (uint16_t)l);
    }
    return true;
}

#else

typedef int mos_tlv_unused_t;

#endif /* MOS_COMMON_ENABLE_TLV */
