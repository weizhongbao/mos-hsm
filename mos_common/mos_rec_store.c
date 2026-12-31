/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_rec_store.h"

#if MOS_COMMON_ENABLE_REC_STORE

#include "mos_crc.h"

#include <stddef.h>

uint32_t mos_rec_store_bytes_needed(uint16_t record_count)
{
    uint32_t body;

    body = (uint32_t)sizeof(mos_rec_store_hdr_t) +
           ((uint32_t)record_count * (uint32_t)sizeof(mos_record_t)) +
           (uint32_t)sizeof(uint32_t);
    /* 粗防护：计数过大导致回绕 */
    if(body < (uint32_t)sizeof(mos_rec_store_hdr_t) + (uint32_t)sizeof(uint32_t))
    {
        return 0u;
    }
    if((record_count > 0u) &&
       (body < ((uint32_t)record_count * (uint32_t)sizeof(mos_record_t))))
    {
        return 0u;
    }
    return body;
}

static int priv_write_all(const mos_rec_store_ops_t *ops, uint32_t offset,
                          const void *buf, uint16_t len)
{
    if((ops == NULL) || (ops->write_fn == NULL) ||
       ((len > 0u) && (buf == NULL)))
    {
        return MOS_REC_STORE_ERR_ARG;
    }
    if(ops->write_fn(offset, buf, len, ops->user) != 0)
    {
        return MOS_REC_STORE_ERR_IO;
    }
    return MOS_REC_STORE_OK;
}

static int priv_read_all(const mos_rec_store_ops_t *ops, uint32_t offset,
                         void *buf, uint16_t len)
{
    if((ops == NULL) || (ops->read_fn == NULL) ||
       ((len > 0u) && (buf == NULL)))
    {
        return MOS_REC_STORE_ERR_ARG;
    }
    if(ops->read_fn(offset, buf, len, ops->user) != 0)
    {
        return MOS_REC_STORE_ERR_IO;
    }
    return MOS_REC_STORE_OK;
}

int mos_rec_store_save(const mos_recorder_t *rec, const mos_rec_store_ops_t *ops)
{
    mos_rec_store_hdr_t hdr;
    mos_record_t rec_item;
    uint32_t need;
    uint32_t crc_state;
    uint32_t crc;
    uint32_t off;
    uint16_t i;
    int rc;

    if((rec == NULL) || (rec->records == NULL) || (ops == NULL) ||
       (ops->write_fn == NULL) || (ops->region_size == 0u))
    {
        return MOS_REC_STORE_ERR_ARG;
    }

    need = mos_rec_store_bytes_needed(rec->count);
    if((need == 0u) || (need > ops->region_size))
    {
        return MOS_REC_STORE_ERR_SPACE;
    }

    if(ops->erase_fn != NULL)
    {
        if(ops->erase_fn(ops->user) != 0)
        {
            return MOS_REC_STORE_ERR_IO;
        }
    }

    hdr.magic = MOS_REC_STORE_MAGIC;
    hdr.version = MOS_REC_STORE_VERSION;
    hdr.count = rec->count;

    crc_state = MOS_CRC32_IEEE_INIT;
    crc_state = mos_crc32_ieee_update(crc_state, &hdr, sizeof(hdr));

    rc = priv_write_all(ops, 0u, &hdr, (uint16_t)sizeof(hdr));
    if(rc != MOS_REC_STORE_OK)
    {
        return rc;
    }
    off = (uint32_t)sizeof(hdr);

    for(i = 0u; i < rec->count; i++)
    {
        if(!mos_recorder_read(rec, i, &rec_item))
        {
            return MOS_REC_STORE_ERR_ARG;
        }
        crc_state = mos_crc32_ieee_update(crc_state, &rec_item, sizeof(rec_item));
        rc = priv_write_all(ops, off, &rec_item, (uint16_t)sizeof(rec_item));
        if(rc != MOS_REC_STORE_OK)
        {
            return rc;
        }
        off += (uint32_t)sizeof(rec_item);
    }

    crc = MOS_CRC32_IEEE_FINAL(crc_state);
    return priv_write_all(ops, off, &crc, (uint16_t)sizeof(crc));
}

int mos_rec_store_load(mos_recorder_t *rec, const mos_rec_store_ops_t *ops)
{
    mos_rec_store_hdr_t hdr;
    mos_record_t rec_item;
    uint32_t need;
    uint32_t crc_state;
    uint32_t crc_stored;
    uint32_t crc_calc;
    uint32_t off;
    uint16_t i;
    int rc;

    if((rec == NULL) || (rec->records == NULL) || (rec->capacity == 0u) ||
       (ops == NULL) || (ops->read_fn == NULL) || (ops->region_size == 0u))
    {
        return MOS_REC_STORE_ERR_ARG;
    }
    if(ops->region_size < mos_rec_store_bytes_needed(0u))
    {
        return MOS_REC_STORE_ERR_SPACE;
    }

    rc = priv_read_all(ops, 0u, &hdr, (uint16_t)sizeof(hdr));
    if(rc != MOS_REC_STORE_OK)
    {
        return rc;
    }
    if(hdr.magic != MOS_REC_STORE_MAGIC)
    {
        return MOS_REC_STORE_ERR_MAGIC;
    }
    if(hdr.version != MOS_REC_STORE_VERSION)
    {
        return MOS_REC_STORE_ERR_VERSION;
    }
    if(hdr.count > rec->capacity)
    {
        return MOS_REC_STORE_ERR_CAP;
    }

    need = mos_rec_store_bytes_needed(hdr.count);
    if((need == 0u) || (need > ops->region_size))
    {
        return MOS_REC_STORE_ERR_SPACE;
    }

    crc_state = MOS_CRC32_IEEE_INIT;
    crc_state = mos_crc32_ieee_update(crc_state, &hdr, sizeof(hdr));
    off = (uint32_t)sizeof(hdr);

    /* 先校验整包 CRC，通过后再 clear+put，避免半加载污染 */
    {
        /* 临时读入记录累加 CRC；容量可能较大，逐条读 */
        for(i = 0u; i < hdr.count; i++)
        {
            rc = priv_read_all(ops, off, &rec_item, (uint16_t)sizeof(rec_item));
            if(rc != MOS_REC_STORE_OK)
            {
                return rc;
            }
            crc_state =
                mos_crc32_ieee_update(crc_state, &rec_item, sizeof(rec_item));
            off += (uint32_t)sizeof(rec_item);
        }
        rc = priv_read_all(ops, off, &crc_stored, (uint16_t)sizeof(crc_stored));
        if(rc != MOS_REC_STORE_OK)
        {
            return rc;
        }
        crc_calc = MOS_CRC32_IEEE_FINAL(crc_state);
        if(crc_calc != crc_stored)
        {
            return MOS_REC_STORE_ERR_CRC;
        }
    }

    mos_recorder_clear(rec);
    crc_state = MOS_CRC32_IEEE_INIT;
    crc_state = mos_crc32_ieee_update(crc_state, &hdr, sizeof(hdr));
    off = (uint32_t)sizeof(hdr);
    for(i = 0u; i < hdr.count; i++)
    {
        rc = priv_read_all(ops, off, &rec_item, (uint16_t)sizeof(rec_item));
        if(rc != MOS_REC_STORE_OK)
        {
            mos_recorder_clear(rec);
            return rc;
        }
        crc_state =
            mos_crc32_ieee_update(crc_state, &rec_item, sizeof(rec_item));
        if(!mos_recorder_put(rec, &rec_item))
        {
            mos_recorder_clear(rec);
            return MOS_REC_STORE_ERR_ARG;
        }
        off += (uint32_t)sizeof(rec_item);
    }
    if(MOS_CRC32_IEEE_FINAL(crc_state) != crc_stored)
    {
        mos_recorder_clear(rec);
        return MOS_REC_STORE_ERR_CRC;
    }
    return MOS_REC_STORE_OK;
}

#else

typedef int mos_rec_store_unused_t;

#endif /* MOS_COMMON_ENABLE_REC_STORE */
