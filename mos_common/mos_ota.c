/* SPDX-License-Identifier: MIT */
#include "mos_ota.h"

#if MOS_COMMON_ENABLE_OTA

#include "mos_crc.h"

#include <stddef.h>
#include <string.h>

uint32_t mos_ota_meta_crc(const mos_ota_meta_t *meta)
{
    if(meta == NULL)
    {
        return 0u;
    }
    return mos_crc32_ieee(meta, offsetof(mos_ota_meta_t, hdr_crc32));
}

bool mos_ota_meta_valid(const mos_ota_meta_t *meta)
{
    if(meta == NULL)
    {
        return false;
    }
    if((meta->magic != MOS_OTA_MAGIC) ||
       (meta->hdr_ver != MOS_OTA_HDR_VERSION) || (meta->image_size == 0u))
    {
        return false;
    }
    return mos_ota_meta_crc(meta) == meta->hdr_crc32;
}

static int priv_store_read(const mos_ota_store_ops_t *ops, uint32_t offset,
                           void *buf, uint32_t len)
{
    if((ops == NULL) || (ops->read_fn == NULL) ||
       ((len > 0u) && (buf == NULL)))
    {
        return MOS_OTA_ERR_ARG;
    }
    if(ops->read_fn(offset, buf, len, ops->user) != 0)
    {
        return MOS_OTA_ERR_IO;
    }
    return MOS_OTA_OK;
}

static int priv_store_write(const mos_ota_store_ops_t *ops, uint32_t offset,
                            const void *buf, uint32_t len)
{
    if((ops == NULL) || (ops->write_fn == NULL) ||
       ((len > 0u) && (buf == NULL)))
    {
        return MOS_OTA_ERR_ARG;
    }
    if(ops->write_fn(offset, buf, len, ops->user) != 0)
    {
        return MOS_OTA_ERR_IO;
    }
    return MOS_OTA_OK;
}

static bool priv_ops_ok(const mos_ota_store_ops_t *ops)
{
    return (ops != NULL) && (ops->read_fn != NULL) && (ops->write_fn != NULL) &&
           (ops->erase_fn != NULL) && (ops->sector_size >= sizeof(mos_ota_meta_t)) &&
           (ops->region_size > ops->sector_size);
}

static uint32_t priv_image_base(const mos_ota_store_ops_t *ops)
{
    return ops->sector_size;
}

static uint32_t priv_image_capacity(const mos_ota_store_ops_t *ops)
{
    return ops->region_size - ops->sector_size;
}

bool mos_ota_init(mos_ota_t *ota, const mos_ota_store_ops_t *ops)
{
    if((ota == NULL) || !priv_ops_ok(ops))
    {
        return false;
    }
    ota->ops = *ops;
    ota->image_size = 0u;
    ota->expect_crc = 0u;
    ota->image_version = 0u;
    ota->written = 0u;
    ota->crc_state = MOS_CRC32_IEEE_INIT;
    ota->state = MOS_OTA_IDLE;
    ota->last_error = MOS_OTA_OK;
    return true;
}

void mos_ota_abort(mos_ota_t *ota, int error)
{
    if(ota == NULL)
    {
        return;
    }
    ota->state = MOS_OTA_FAILED;
    ota->last_error = error;
}

int mos_ota_begin(mos_ota_t *ota, uint32_t image_size, uint32_t expect_crc,
                  uint32_t image_version)
{
    uint32_t need;

    if((ota == NULL) || (image_size == 0u) || !priv_ops_ok(&ota->ops))
    {
        return MOS_OTA_ERR_ARG;
    }
    if((ota->state != MOS_OTA_IDLE) && (ota->state != MOS_OTA_FAILED) &&
       (ota->state != MOS_OTA_COMMITTED))
    {
        return MOS_OTA_ERR_STATE;
    }
    if((ota->ops.region_size % ota->ops.sector_size) != 0u)
    {
        return MOS_OTA_ERR_ARG;
    }
    if(image_size > priv_image_capacity(&ota->ops))
    {
        return MOS_OTA_ERR_SPACE;
    }

    {
        uint32_t rem;
        need = ota->ops.sector_size + image_size;
        rem = need % ota->ops.sector_size;
        if(rem != 0u)
        {
            need += (ota->ops.sector_size - rem);
        }
    }
    if(ota->ops.erase_fn(0u, need, ota->ops.user) != 0)
    {
        mos_ota_abort(ota, MOS_OTA_ERR_IO);
        return MOS_OTA_ERR_IO;
    }

    ota->image_size = image_size;
    ota->expect_crc = expect_crc;
    ota->image_version = image_version;
    ota->written = 0u;
    ota->crc_state = MOS_CRC32_IEEE_INIT;
    ota->state = MOS_OTA_STREAM;
    ota->last_error = MOS_OTA_OK;
    return MOS_OTA_OK;
}

int mos_ota_write(mos_ota_t *ota, const void *data, uint32_t len)
{
    uint32_t off;
    int rc;

    if((ota == NULL) || ((len > 0u) && (data == NULL)))
    {
        return MOS_OTA_ERR_ARG;
    }
    if(ota->state != MOS_OTA_STREAM)
    {
        return MOS_OTA_ERR_STATE;
    }
    if(len == 0u)
    {
        return MOS_OTA_OK;
    }
    if(len > (ota->image_size - ota->written))
    {
        mos_ota_abort(ota, MOS_OTA_ERR_SIZE);
        return MOS_OTA_ERR_SIZE;
    }

    off = priv_image_base(&ota->ops) + ota->written;
    rc = priv_store_write(&ota->ops, off, data, len);
    if(rc != MOS_OTA_OK)
    {
        mos_ota_abort(ota, rc);
        return rc;
    }
    ota->crc_state = mos_crc32_ieee_update(ota->crc_state, data, len);
    ota->written += len;
    return MOS_OTA_OK;
}

int mos_ota_commit(mos_ota_t *ota)
{
    mos_ota_meta_t meta;
    uint32_t crc;
    uint32_t crc_state;
    uint32_t off;
    uint32_t n;
    int rc;

    if(ota == NULL)
    {
        return MOS_OTA_ERR_ARG;
    }
    if(ota->state != MOS_OTA_STREAM)
    {
        return MOS_OTA_ERR_STATE;
    }
    if(ota->written != ota->image_size)
    {
        mos_ota_abort(ota, MOS_OTA_ERR_SIZE);
        return MOS_OTA_ERR_SIZE;
    }
    crc = MOS_CRC32_IEEE_FINAL(ota->crc_state);
    if(crc != ota->expect_crc)
    {
        mos_ota_abort(ota, MOS_OTA_ERR_CRC);
        return MOS_OTA_ERR_CRC;
    }

    crc_state = MOS_CRC32_IEEE_INIT;
    off = 0u;
    while(off < ota->image_size)
    {
        n = ota->image_size - off;
        if(n > sizeof(meta))
        {
            n = (uint32_t)sizeof(meta);
        }
        /* 复用 meta 缓冲回读暂存区，避免增加提交路径栈占用。 */
        rc = priv_store_read(&ota->ops, priv_image_base(&ota->ops) + off,
                             &meta, n);
        if(rc != MOS_OTA_OK)
        {
            mos_ota_abort(ota, rc);
            return rc;
        }
        crc_state = mos_crc32_ieee_update(crc_state, &meta, n);
        off += n;
    }
    if(MOS_CRC32_IEEE_FINAL(crc_state) != ota->expect_crc)
    {
        mos_ota_abort(ota, MOS_OTA_ERR_CRC);
        return MOS_OTA_ERR_CRC;
    }

    memset(&meta, 0, sizeof(meta));
    meta.magic = MOS_OTA_MAGIC;
    meta.hdr_ver = MOS_OTA_HDR_VERSION;
    meta.image_size = ota->image_size;
    meta.image_crc32 = ota->expect_crc;
    meta.image_version = ota->image_version;
    meta.result = MOS_OTA_RESULT_NONE;
    meta.hdr_crc32 = mos_ota_meta_crc(&meta);

    /* 跳过尾部 result 字，保持其擦除态 0xFFFFFFFF，减少一次同字重编程。 */
    rc = priv_store_write(&ota->ops, 0u, &meta,
                          (uint32_t)offsetof(mos_ota_meta_t, result));
    if(rc != MOS_OTA_OK)
    {
        mos_ota_abort(ota, rc);
        return rc;
    }
    if(mos_ota_boot_check(&ota->ops, &meta) != MOS_OTA_BOOT_PENDING ||
       meta.image_size != ota->image_size ||
       meta.image_crc32 != ota->expect_crc)
    {
        mos_ota_abort(ota, MOS_OTA_ERR_IO);
        return MOS_OTA_ERR_IO;
    }
    ota->state = MOS_OTA_COMMITTED;
    ota->last_error = MOS_OTA_OK;
    return MOS_OTA_OK;
}

mos_ota_state_t mos_ota_state(const mos_ota_t *ota)
{
    return (ota != NULL) ? ota->state : MOS_OTA_FAILED;
}

uint32_t mos_ota_written(const mos_ota_t *ota)
{
    return (ota != NULL) ? ota->written : 0u;
}

int mos_ota_last_error(const mos_ota_t *ota)
{
    return (ota != NULL) ? ota->last_error : MOS_OTA_ERR_ARG;
}

int mos_ota_read_meta(const mos_ota_store_ops_t *ops, mos_ota_meta_t *out)
{
    int rc;

    if((out == NULL) || !priv_ops_ok(ops))
    {
        return MOS_OTA_ERR_ARG;
    }
    rc = priv_store_read(ops, 0u, out, (uint32_t)sizeof(*out));
    if(rc != MOS_OTA_OK)
    {
        return rc;
    }
    if(!mos_ota_meta_valid(out))
    {
        return MOS_OTA_ERR_META;
    }
    return MOS_OTA_OK;
}

mos_ota_boot_status_t mos_ota_boot_check(const mos_ota_store_ops_t *ops,
                                         mos_ota_meta_t *meta_out)
{
    mos_ota_meta_t meta;
    int rc;

    if(!priv_ops_ok(ops))
    {
        return MOS_OTA_BOOT_BAD_META;
    }
    rc = priv_store_read(ops, 0u, &meta, (uint32_t)sizeof(meta));
    if(rc != MOS_OTA_OK)
    {
        return MOS_OTA_BOOT_BAD_META;
    }
    if(meta_out != NULL)
    {
        *meta_out = meta;
    }
    if(!mos_ota_meta_valid(&meta))
    {
        /* 擦除空扇区常见为全 FF，视为无请求 */
        if(meta.magic == MOS_OTA_RESULT_NONE)
        {
            return MOS_OTA_BOOT_NONE;
        }
        return MOS_OTA_BOOT_BAD_META;
    }
    if(meta.result == MOS_OTA_RESULT_NONE)
    {
        return MOS_OTA_BOOT_PENDING;
    }
    if(meta.result == MOS_OTA_RESULT_APPLYING)
    {
        return MOS_OTA_BOOT_APPLYING;
    }
    if(meta.result == MOS_OTA_RESULT_OK)
    {
        return MOS_OTA_BOOT_DONE_OK;
    }
    return MOS_OTA_BOOT_DONE_FAIL;
}

static int priv_write_result(const mos_ota_store_ops_t *ops, mos_ota_meta_t *meta,
                             uint32_t result)
{
    /*
     * result 在 hdr_crc 之后：只编程这 4 字节。
     * NOR 只能 1→0，故 OK/FAIL/BAD_* 须能由 0xFFFFFFFF 位清零得到。
     */
    uint32_t off = (uint32_t)offsetof(mos_ota_meta_t, result);

    meta->result = result;
    return priv_store_write(ops, off, &meta->result, (uint32_t)sizeof(meta->result));
}

int mos_ota_boot_apply(const mos_ota_boot_ops_t *ops)
{
    mos_ota_meta_t meta;
    mos_ota_boot_status_t st;
    uint32_t off;
    uint32_t crc_state;
    uint32_t crc;
    uint32_t n;
    bool applying;
    int rc;

    if((ops == NULL) || !priv_ops_ok(&ops->store) ||
       (ops->app_erase_fn == NULL) || (ops->app_write_fn == NULL) ||
       (ops->chunk == NULL) || (ops->chunk_size == 0u) ||
       (ops->app_max_size == 0u))
    {
        return MOS_OTA_ERR_ARG;
    }

    st = mos_ota_boot_check(&ops->store, &meta);
    if(st == MOS_OTA_BOOT_NONE || st == MOS_OTA_BOOT_DONE_OK ||
       st == MOS_OTA_BOOT_DONE_FAIL)
    {
        return MOS_OTA_OK; /* 无待办或已写过结果：幂等跳过 */
    }
    if(st != MOS_OTA_BOOT_PENDING && st != MOS_OTA_BOOT_APPLYING)
    {
        return MOS_OTA_ERR_STATE;
    }
    applying = (st == MOS_OTA_BOOT_APPLYING);
    if(meta.image_size > ops->app_max_size)
    {
        if(!applying)
        {
            (void)priv_write_result(&ops->store, &meta, MOS_OTA_RESULT_FAIL);
        }
        return MOS_OTA_ERR_SIZE;
    }
    if(meta.image_size > priv_image_capacity(&ops->store))
    {
        if(!applying)
        {
            (void)priv_write_result(&ops->store, &meta, MOS_OTA_RESULT_FAIL);
        }
        return MOS_OTA_ERR_SPACE;
    }

    crc_state = MOS_CRC32_IEEE_INIT;
    off = 0u;
    while(off < meta.image_size)
    {
        n = meta.image_size - off;
        if(n > ops->chunk_size)
        {
            n = ops->chunk_size;
        }
        rc = priv_store_read(&ops->store, priv_image_base(&ops->store) + off,
                             ops->chunk, n);
        if(rc != MOS_OTA_OK)
        {
            if(!applying)
            {
                (void)priv_write_result(&ops->store, &meta,
                                        MOS_OTA_RESULT_FAIL);
            }
            return rc;
        }
        crc_state = mos_crc32_ieee_update(crc_state, ops->chunk, n);
        off += n;
    }
    if(MOS_CRC32_IEEE_FINAL(crc_state) != meta.image_crc32)
    {
        if(!applying)
        {
            (void)priv_write_result(&ops->store, &meta,
                                    MOS_OTA_RESULT_BAD_CRC);
        }
        return MOS_OTA_ERR_CRC;
    }

    if(!applying)
    {
        rc = priv_write_result(&ops->store, &meta, MOS_OTA_RESULT_APPLYING);
        if(rc != MOS_OTA_OK) { return rc; }
    }
    if(ops->app_erase_fn(0u, meta.image_size, ops->app_user) != 0)
    {
        return MOS_OTA_ERR_IO;
    }

    crc_state = MOS_CRC32_IEEE_INIT;
    off = 0u;
    while(off < meta.image_size)
    {
        n = meta.image_size - off;
        if(n > ops->chunk_size)
        {
            n = ops->chunk_size;
        }
        rc = priv_store_read(&ops->store, priv_image_base(&ops->store) + off,
                             ops->chunk, n);
        if(rc != MOS_OTA_OK)
        {
            return rc;
        }
        if(ops->app_write_fn(off, ops->chunk, n, ops->app_user) != 0)
        {
            return MOS_OTA_ERR_IO;
        }
        crc_state = mos_crc32_ieee_update(crc_state, ops->chunk, n);
        off += n;
    }

    crc = MOS_CRC32_IEEE_FINAL(crc_state);
    if(crc != meta.image_crc32)
    {
        return MOS_OTA_ERR_CRC;
    }

    rc = priv_write_result(&ops->store, &meta, MOS_OTA_RESULT_OK);
    return (rc == MOS_OTA_OK) ? MOS_OTA_OK : rc;
}

#else

typedef int mos_ota_unused_t;

#endif /* MOS_COMMON_ENABLE_OTA */
