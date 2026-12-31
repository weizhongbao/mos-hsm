/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_frame_parser.h"

#if MOS_COMMON_ENABLE_FRAME_PARSER

#include "mos_crc.h"

#include <string.h>

static uint8_t priv_csum_size(mos_frame_csum_t t)
{
    switch(t)
    {
        case MOS_FRAME_CSUM_NONE:
            return 0u;
        case MOS_FRAME_CSUM_SUM8:
        case MOS_FRAME_CSUM_XOR8:
            return 1u;
        case MOS_FRAME_CSUM_CRC16_MODBUS:
        case MOS_FRAME_CSUM_CRC16_CCITT:
            return 2u;
        case MOS_FRAME_CSUM_CRC32:
            return 4u;
        default:
            return 0xFFu;
    }
}

static uint32_t priv_csum(mos_frame_csum_t t, const uint8_t *data, size_t len)
{
    switch(t)
    {
        case MOS_FRAME_CSUM_NONE:
            return 0u;
        case MOS_FRAME_CSUM_SUM8:
            return mos_checksum_sum8(data, len);
        case MOS_FRAME_CSUM_XOR8:
            return mos_checksum_xor(data, len);
        case MOS_FRAME_CSUM_CRC16_MODBUS:
            return mos_crc16_modbus(data, len);
        case MOS_FRAME_CSUM_CRC16_CCITT:
            return mos_crc16_ccitt_false(data, len);
        case MOS_FRAME_CSUM_CRC32:
            return mos_crc32_ieee(data, len);
        default:
            return 0u;
    }
}

static bool priv_cfg_ok(const mos_frame_cfg_t *c)
{
    uint8_t cs;

    if((c == NULL) || (c->header_len < 1u) || (c->header_len > 4u) ||
       (c->length_off < c->header_len) ||
       ((c->length_size != 1u) && (c->length_size != 2u)) ||
       ((c->length_size == 1u) && (c->max_payload > 255u)))
    {
        return false;
    }
    cs = priv_csum_size(c->csum);
    return cs != 0xFFu;
}

static uint16_t priv_read_len(const mos_frame_cfg_t *c, const uint8_t *f)
{
    if(c->length_size == 1u)
    {
        return f[c->length_off];
    }
    if(c->length_be != 0u)
    {
        return (uint16_t)(((uint16_t)f[c->length_off] << 8) |
                          f[c->length_off + 1u]);
    }
    return (uint16_t)(((uint16_t)f[c->length_off + 1u] << 8) |
                      f[c->length_off]);
}

static void priv_write_len(const mos_frame_cfg_t *c, uint8_t *f, uint16_t len)
{
    if(c->length_size == 1u)
    {
        f[c->length_off] = (uint8_t)len;
    }
    else if(c->length_be != 0u)
    {
        f[c->length_off] = (uint8_t)(len >> 8);
        f[c->length_off + 1u] = (uint8_t)len;
    }
    else
    {
        f[c->length_off] = (uint8_t)len;
        f[c->length_off + 1u] = (uint8_t)(len >> 8);
    }
}

static void priv_write_csum(const mos_frame_cfg_t *c, uint8_t *f,
                            uint16_t frame_len, uint32_t value)
{
    uint8_t n = priv_csum_size(c->csum);
    uint16_t off = (uint16_t)(frame_len - n);
    uint8_t i;

    for(i = 0u; i < n; i++)
    {
        uint8_t shift = (c->csum_be != 0u) ? (uint8_t)((n - 1u - i) * 8u)
                                           : (uint8_t)(i * 8u);
        f[off + i] = (uint8_t)((value >> shift) & 0xFFu);
    }
}

static bool priv_csum_ok(const mos_frame_parser_t *p)
{
    uint8_t n = priv_csum_size(p->cfg.csum);
    uint16_t cover0;
    uint16_t cover_len;
    uint32_t expect;
    uint32_t got = 0u;
    uint8_t i;
    uint16_t off;

    if(n == 0u)
    {
        return true;
    }
    cover0 = (p->cfg.csum_incl_header != 0u) ? 0u : p->cfg.header_len;
    cover_len = (uint16_t)(p->expect - n - cover0);
    expect = priv_csum(p->cfg.csum, &p->buf[cover0], cover_len);
    off = (uint16_t)(p->expect - n);
    for(i = 0u; i < n; i++)
    {
        uint8_t shift = (p->cfg.csum_be != 0u) ? (uint8_t)((n - 1u - i) * 8u)
                                               : (uint8_t)(i * 8u);
        got |= ((uint32_t)p->buf[off + i] << shift);
    }
    return got == expect;
}

bool mos_frame_parser_init(mos_frame_parser_t *p, const mos_frame_cfg_t *cfg,
                           uint8_t *buf, uint16_t capacity)
{
    uint32_t need;

    if((p == NULL) || (buf == NULL) || (capacity == 0u) || !priv_cfg_ok(cfg))
    {
        return false;
    }
    need = (uint32_t)cfg->length_off + (uint32_t)cfg->length_size +
           (uint32_t)cfg->max_payload + (uint32_t)priv_csum_size(cfg->csum);
    if((need > (uint32_t)UINT16_MAX) || ((uint32_t)capacity < need))
    {
        return false;
    }
    p->cfg = *cfg;
    p->buf = buf;
    p->capacity = capacity;
    mos_frame_parser_reset(p);
    return true;
}

void mos_frame_parser_reset(mos_frame_parser_t *p)
{
    if(p == NULL)
    {
        return;
    }
    p->length = 0u;
    p->expect = 0u;
    p->payload_len = 0u;
    p->synced = 0u;
    p->ready = 0u;
}

mos_frame_status_t mos_frame_parser_feed(mos_frame_parser_t *p, uint8_t byte)
{
    uint16_t need_hdr;

    if((p == NULL) || (p->buf == NULL) || (p->ready != 0u))
    {
        return MOS_FRAME_OVERFLOW;
    }

    if(p->synced == 0u)
    {
        if(byte != p->cfg.header[p->length])
        {
            uint16_t k = p->length;

            while(k > 0u)
            {
                if((memcmp(&p->cfg.header[p->length - k + 1u],
                           p->cfg.header, k - 1u) == 0) &&
                   (byte == p->cfg.header[k - 1u]))
                {
                    memcpy(p->buf, p->cfg.header, k);
                    p->length = k;
                    return MOS_FRAME_MORE;
                }
                --k;
            }
            p->length = 0u;
            return MOS_FRAME_MORE;
        }
        p->buf[p->length++] = byte;
        if(p->length < p->cfg.header_len)
        {
            return MOS_FRAME_MORE;
        }
        p->synced = 1u;
    }
    else
    {
        if(p->length >= p->capacity)
        {
            mos_frame_parser_reset(p);
            return MOS_FRAME_OVERFLOW;
        }
        p->buf[p->length++] = byte;
    }

    need_hdr = (uint16_t)(p->cfg.length_off + p->cfg.length_size);
    if((p->expect == 0u) && (p->length >= need_hdr))
    {
        p->payload_len = priv_read_len(&p->cfg, p->buf);
        if(p->payload_len > p->cfg.max_payload)
        {
            mos_frame_parser_reset(p);
            return MOS_FRAME_BAD;
        }
        {
            uint32_t expect32 = (uint32_t)need_hdr + (uint32_t)p->payload_len +
                                (uint32_t)priv_csum_size(p->cfg.csum);
            if((expect32 > (uint32_t)UINT16_MAX) ||
               (expect32 > (uint32_t)p->capacity))
            {
                mos_frame_parser_reset(p);
                return MOS_FRAME_OVERFLOW;
            }
            p->expect = (uint16_t)expect32;
        }
    }

    if((p->expect != 0u) && (p->length >= p->expect))
    {
        if(!priv_csum_ok(p))
        {
            mos_frame_parser_reset(p);
            return MOS_FRAME_BAD;
        }
        p->ready = 1u;
        return MOS_FRAME_READY;
    }
    return MOS_FRAME_MORE;
}

bool mos_frame_parser_take(mos_frame_parser_t *p, const uint8_t **frame,
                           uint16_t *frame_len, const uint8_t **payload,
                           uint16_t *payload_len)
{
    uint16_t need_hdr;

    if((p == NULL) || (p->ready == 0u))
    {
        return false;
    }
    need_hdr = (uint16_t)(p->cfg.length_off + p->cfg.length_size);
    if(frame != NULL)
    {
        *frame = p->buf;
    }
    if(frame_len != NULL)
    {
        *frame_len = p->expect;
    }
    if(payload != NULL)
    {
        *payload = &p->buf[need_hdr];
    }
    if(payload_len != NULL)
    {
        *payload_len = p->payload_len;
    }
    mos_frame_parser_reset(p);
    return true;
}

uint16_t mos_frame_build(const mos_frame_cfg_t *cfg, const uint8_t *fields,
                         uint16_t fields_len, const uint8_t *payload,
                         uint16_t payload_len, uint8_t *out, uint16_t out_cap)
{
    uint16_t need_hdr;
    uint32_t total32;
    uint16_t total;
    uint8_t cs;
    uint16_t cover0;
    uint32_t sum;

    if(!priv_cfg_ok(cfg) || (out == NULL) ||
       ((fields_len > 0u) && (fields == NULL)) ||
       ((payload_len > 0u) && (payload == NULL)) ||
       (payload_len > cfg->max_payload))
    {
        return 0u;
    }
    if(((uint32_t)cfg->header_len + (uint32_t)fields_len) !=
       (uint32_t)cfg->length_off)
    {
        return 0u;
    }
    cs = priv_csum_size(cfg->csum);
    need_hdr = (uint16_t)(cfg->length_off + cfg->length_size);
    total32 = (uint32_t)need_hdr + (uint32_t)payload_len + (uint32_t)cs;
    if((total32 > (uint32_t)UINT16_MAX) || (total32 > (uint32_t)out_cap))
    {
        return 0u;
    }
    total = (uint16_t)total32;
    memcpy(out, cfg->header, cfg->header_len);
    if(fields_len > 0u)
    {
        memcpy(&out[cfg->header_len], fields, fields_len);
    }
    priv_write_len(cfg, out, payload_len);
    if(payload_len > 0u)
    {
        memcpy(&out[need_hdr], payload, payload_len);
    }
    cover0 = (cfg->csum_incl_header != 0u) ? 0u : cfg->header_len;
    sum = priv_csum(cfg->csum, &out[cover0], (size_t)(total - cs - cover0));
    priv_write_csum(cfg, out, total, sum);
    return total;
}

#else

typedef int mos_frame_parser_unused_t;

#endif /* MOS_COMMON_ENABLE_FRAME_PARSER */
