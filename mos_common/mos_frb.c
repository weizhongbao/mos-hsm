/* SPDX-License-Identifier: MIT */
/*
 * FRB 实现：定长记录环形缓冲，磁盘布局与 kit FRB 兼容。
 * 序号↔槽位 O(1)（seq-oldest_seq 映射物理槽）；坏槽读时显式 CRC 错。
 * 扇区头 erase_count 跨擦除保留。I/O 经 ops；无内部锁。
 */
#include "mos_frb.h"

#if MOS_COMMON_ENABLE_FRB

#include "mos_crc.h"

#include <string.h>

#define MOS_FRB_SECTOR_HDR_SIZE sizeof(mos_frb_sector_hdr_t)
#define MOS_FRB_RECORD_HDR_SIZE sizeof(mos_frb_record_hdr_t)
#define MOS_FRB_CRC_SIZE        sizeof(uint16_t)
#define MOS_FRB_PAD_SIZE        sizeof(uint16_t)

static int frb_ready(const mos_frb_t *frb)
{
    if(frb == NULL) { return MOS_FRB_ERR_ARG; }
    if(!frb->initialized) { return MOS_FRB_ERR_NOT_READY; }
    return MOS_FRB_OK;
}

static int frb_ops_read(mos_frb_t *frb, uint32_t offset, void *buf, size_t len)
{
    if(frb->ops.read_fn == NULL) { return MOS_FRB_ERR_IO; }
    if(frb->ops.read_fn(offset, buf, len, frb->ops.user) != 0)
    {
        return MOS_FRB_ERR_IO;
    }
    return MOS_FRB_OK;
}

static int frb_ops_write(mos_frb_t *frb, uint32_t offset, const void *buf,
                         size_t len)
{
    if(frb->ops.write_fn == NULL) { return MOS_FRB_ERR_IO; }
    if(frb->ops.write_fn(offset, buf, len, frb->ops.user) != 0)
    {
        return MOS_FRB_ERR_IO;
    }
    return MOS_FRB_OK;
}

static int frb_ops_erase(mos_frb_t *frb, uint32_t offset, size_t len)
{
    if(frb->ops.erase_fn == NULL) { return MOS_FRB_ERR_IO; }
    if(frb->ops.erase_fn(offset, len, frb->ops.user) != 0)
    {
        return MOS_FRB_ERR_IO;
    }
    return MOS_FRB_OK;
}

static uint32_t frb_sector_off(const mos_frb_t *frb, uint16_t sector)
{
    return (uint32_t)sector * frb->sector_size;
}

static uint32_t frb_record_off(const mos_frb_t *frb, uint16_t sector,
                               uint16_t index)
{
    return frb_sector_off(frb, sector) + (uint32_t)MOS_FRB_SECTOR_HDR_SIZE +
           (uint32_t)index * frb->record_size;
}

/* 擦除扇区并重写扇区头；erase_count 继承旧值+1，饱和停在 0xFFFF。 */
static int frb_init_sector(mos_frb_t *frb, uint16_t sector)
{
    mos_frb_sector_hdr_t old;
    mos_frb_sector_hdr_t hdr;
    uint16_t erase_count = 0u;
    int status;

    if(frb_ops_read(frb, frb_sector_off(frb, sector), &old, sizeof(old)) ==
           MOS_FRB_OK &&
       old.magic == MOS_FRB_MAGIC)
    {
        erase_count = old.erase_count;
    }
    status = frb_ops_erase(frb, frb_sector_off(frb, sector), frb->sector_size);
    if(status != MOS_FRB_OK) { return status; }

    hdr.magic = MOS_FRB_MAGIC;
    hdr.erase_count =
        (erase_count < 0xFFFFu) ? (uint16_t)(erase_count + 1u) : 0xFFFFu;
    hdr.status = 0u;
    hdr.reserved = 0xFFu;
    return frb_ops_write(frb, frb_sector_off(frb, sector), &hdr, sizeof(hdr));
}

static int frb_read_record_hdr(mos_frb_t *frb, uint16_t sector, uint16_t index,
                               mos_frb_record_hdr_t *hdr)
{
    return frb_ops_read(frb, frb_record_off(frb, sector, index), hdr,
                        sizeof(*hdr));
}

static uint16_t frb_record_crc(const uint8_t *record, uint16_t data_size)
{
    uint16_t crc;

    crc = mos_crc16_modbus_update(
        MOS_CRC16_MODBUS_INIT, record,
        offsetof(mos_frb_record_hdr_t, flags));
    return mos_crc16_modbus_update(
        crc, record + offsetof(mos_frb_record_hdr_t, flags) + 1u,
        MOS_FRB_RECORD_HDR_SIZE + data_size -
            offsetof(mos_frb_record_hdr_t, flags) - 1u);
}

/* 整槽回读并做 CRC 校验；data/hdr 可空。 */
static int frb_read_record_full(mos_frb_t *frb, uint16_t sector, uint16_t index,
                                mos_frb_record_hdr_t *hdr, void *data)
{
    uint8_t *buf = frb->work_buf;
    uint16_t stored_crc;
    int status = frb_ops_read(frb, frb_record_off(frb, sector, index), buf,
                              frb->record_size);
    if(status != MOS_FRB_OK) { return status; }

    memcpy(&stored_crc, buf + MOS_FRB_RECORD_HDR_SIZE + frb->data_size,
           sizeof(stored_crc));
    if(frb_record_crc(buf, frb->data_size) != stored_crc)
    {
        return MOS_FRB_ERR_CRC;
    }
    if(hdr != NULL) { memcpy(hdr, buf, MOS_FRB_RECORD_HDR_SIZE); }
    if(data != NULL)
    {
        memcpy(data, buf + MOS_FRB_RECORD_HDR_SIZE, frb->data_size);
    }
    return MOS_FRB_OK;
}

/* O(1) 定位：序号在 [oldest_seq, write_seq) 内直接算物理槽。 */
static int frb_find_location(mos_frb_t *frb, uint32_t seq, uint16_t *sector,
                             uint16_t *index)
{
    uint32_t offset;
    uint32_t total_index;

    /*
     * 序号从 1 开始分配，seq==0 与空态(oldest_seq=0, write_seq=1)
     * 的幻影区间 [0,1) 都不对应有效记录，一律 NOT_FOUND。
     */
    if(seq == 0u || frb->valid_count == 0u || seq < frb->oldest_seq ||
       seq >= frb->write_seq)
    {
        return MOS_FRB_ERR_NOT_FOUND;
    }
    offset = seq - frb->oldest_seq;
    total_index = (uint32_t)frb->oldest_offset + offset;
    *sector = (uint16_t)((frb->oldest_sector +
                          total_index / frb->records_per_sector) %
                         frb->sector_count);
    *index = (uint16_t)(total_index % frb->records_per_sector);
    return MOS_FRB_OK;
}

static int frb_read_record_hdr_by_seq(mos_frb_t *frb, uint32_t seq,
                                      uint16_t *sector, uint16_t *index,
                                      mos_frb_record_hdr_t *hdr)
{
    int status = frb_find_location(frb, seq, sector, index);

    if(status != MOS_FRB_OK) { return status; }
    status = frb_read_record_hdr(frb, *sector, *index, hdr);
    if(status != MOS_FRB_OK) { return status; }
    return (hdr->seq == seq) ? MOS_FRB_OK : MOS_FRB_ERR_NOT_FOUND;
}

/* 启动扫描：沿扇区头+槽头恢复 max/min seq 与写位置；
 * 魔数无效或读失败的扇区现场初始化（视为全新空扇区）。 */
static int frb_scan_and_recover(mos_frb_t *frb)
{
    uint32_t max_seq = 0u;
    uint32_t min_seq = 0xFFFFFFFEu;
    uint16_t max_sector = 0u;
    uint16_t max_index = 0u;
    uint16_t min_sector = 0u;
    uint16_t min_index = 0u;
    bool found = false;
    uint16_t s;
    uint16_t i;

    for(s = 0u; s < frb->sector_count; s++)
    {
        mos_frb_sector_hdr_t shdr;

        int sh_status = frb_ops_read(frb, frb_sector_off(frb, s), &shdr,
                                     sizeof(shdr));
        if(sh_status != MOS_FRB_OK)
        {
            return sh_status;
        }
        if(shdr.magic != MOS_FRB_MAGIC)
        {
            if(frb_init_sector(frb, s) != MOS_FRB_OK)
            {
                return MOS_FRB_ERR_STORAGE;
            }
            continue;
        }
        for(i = 0u; i < frb->records_per_sector; i++)
        {
            mos_frb_record_hdr_t rhdr;
            int status;

            if(frb_read_record_hdr(frb, s, i, &rhdr) != MOS_FRB_OK) { break; }
            if(rhdr.seq == MOS_FRB_SEQ_EMPTY) { break; }
            status = frb_read_record_full(frb, s, i, &rhdr, NULL);
            if(status == MOS_FRB_ERR_IO) { break; }
            if(status != MOS_FRB_OK) { continue; }
            found = true;
            if(rhdr.seq > max_seq)
            {
                max_seq = rhdr.seq;
                max_sector = s;
                max_index = i;
            }
            if(rhdr.seq < min_seq)
            {
                min_seq = rhdr.seq;
                min_sector = s;
                min_index = i;
            }
        }
    }

    if(!found)
    {
        frb->write_seq = 1u;
        frb->write_sector = 0u;
        frb->write_offset = 0u;
        frb->oldest_seq = 0u;
        frb->oldest_sector = 0u;
        frb->oldest_offset = 0u;
        frb->valid_count = 0u;
        return MOS_FRB_OK;
    }
    frb->write_seq = max_seq + 1u;
    frb->oldest_seq = min_seq;
    frb->oldest_sector = min_sector;
    frb->oldest_offset = min_index;
    frb->valid_count = frb->write_seq - frb->oldest_seq;
    if((uint16_t)(max_index + 1u) >= frb->records_per_sector)
    {
        frb->write_sector =
            (uint16_t)((max_sector + 1u) % frb->sector_count);
        frb->write_offset = 0u;
    }
    else
    {
        frb->write_sector = max_sector;
        frb->write_offset = (uint16_t)(max_index + 1u);
    }

    {
        uint16_t p_sector;
        uint16_t p_index;
        mos_frb_record_hdr_t p_hdr;
        bool half_written = false;

        if((uint16_t)(max_index + 1u) >= frb->records_per_sector)
        {
            p_sector = (uint16_t)((max_sector + 1u) % frb->sector_count);
            p_index = 0u;
        }
        else
        {
            p_sector = max_sector;
            p_index = (uint16_t)(max_index + 1u);
        }
        if(frb_read_record_hdr(frb, p_sector, p_index, &p_hdr) == MOS_FRB_OK &&
           p_hdr.seq != MOS_FRB_SEQ_EMPTY &&
           frb_read_record_full(frb, p_sector, p_index, NULL, NULL) ==
               MOS_FRB_ERR_CRC)
        {
            if(p_sector == max_sector)
            {
                half_written = true;
            }
            else if((p_index == 0u) && (frb->records_per_sector == 1u))
            {
                half_written = true;
            }
            else if(p_index == 0u)
            {
                mos_frb_record_hdr_t second_hdr;
                if(frb_read_record_hdr(frb, p_sector, 1u, &second_hdr) ==
                       MOS_FRB_OK &&
                   second_hdr.seq == MOS_FRB_SEQ_EMPTY)
                {
                    half_written = true;
                }
            }
        }
        if(half_written)
        {
            frb->write_seq = max_seq + 2u;
            if((uint16_t)(p_index + 1u) >= frb->records_per_sector)
            {
                frb->write_sector =
                    (uint16_t)((p_sector + 1u) % frb->sector_count);
                frb->write_offset = 0u;
            }
            else
            {
                frb->write_sector = p_sector;
                frb->write_offset = (uint16_t)(p_index + 1u);
            }
            frb->valid_count = frb->write_seq - frb->oldest_seq;
        }
    }
    return MOS_FRB_OK;
}

int mos_frb_init(mos_frb_t *frb, const mos_frb_ops_t *ops, uint16_t sector_size,
                 uint16_t sector_count, uint16_t data_size)
{
    uint16_t raw_size;
    uint16_t usable;

    if(frb == NULL || ops == NULL || ops->read_fn == NULL ||
       ops->write_fn == NULL || ops->erase_fn == NULL || data_size == 0u ||
       data_size > MOS_FRB_MAX_DATA_SIZE ||
       sector_size < MOS_FRB_SECTOR_HDR_SIZE ||
       sector_count < 2u)
    {
        return MOS_FRB_ERR_ARG;
    }

    memset(frb, 0, sizeof(*frb));
    frb->ops = *ops;
    frb->sector_size = sector_size;
    frb->sector_count = sector_count;
    frb->data_size = data_size;
    raw_size =
        (uint16_t)(MOS_FRB_RECORD_HDR_SIZE + data_size + MOS_FRB_CRC_SIZE);
    frb->record_size = (uint16_t)((raw_size + 3u) & ~3u);
    usable = (uint16_t)(sector_size - MOS_FRB_SECTOR_HDR_SIZE);
    frb->records_per_sector = (uint16_t)(usable / frb->record_size);
    if(frb->records_per_sector == 0u) { return MOS_FRB_ERR_ARG; }
    frb->total_records =
        (uint32_t)frb->records_per_sector * (uint32_t)frb->sector_count;

    frb->initialized = true;
    if(frb_scan_and_recover(frb) != MOS_FRB_OK)
    {
        frb->initialized = false;
        return MOS_FRB_ERR_STORAGE;
    }
    return MOS_FRB_OK;
}

int mos_frb_format(mos_frb_t *frb)
{
    uint16_t s;
    int status;

    status = frb_ready(frb);
    if(status != MOS_FRB_OK) { return status; }

    for(s = 0u; s < frb->sector_count; s++)
    {
        status = frb_init_sector(frb, s);
        if(status != MOS_FRB_OK) { return status; }
    }
    frb->write_seq = 1u;
    frb->write_sector = 0u;
    frb->write_offset = 0u;
    frb->oldest_seq = 0u;
    frb->oldest_sector = 0u;
    frb->oldest_offset = 0u;
    frb->valid_count = 0u;
    return MOS_FRB_OK;
}

int mos_frb_write(mos_frb_t *frb, const void *data, uint32_t timestamp)
{
    return mos_frb_write_with_type(frb, data, timestamp, 0u);
}

int mos_frb_write_with_type(mos_frb_t *frb, const void *data,
                            uint32_t timestamp, uint8_t type)
{
    uint8_t *record_buf;
    mos_frb_record_hdr_t *hdr;
    uint16_t written_sector;
    uint16_t written_offset;
    int status;

    if(data == NULL) { return MOS_FRB_ERR_ARG; }
    status = frb_ready(frb);
    if(status != MOS_FRB_OK) { return status; }

    /* 新扇区首槽：若仍有旧数据则整扇区擦除（循环覆盖语义）。 */
    if(frb->write_offset == 0u)
    {
        mos_frb_record_hdr_t first;

        if(frb_read_record_hdr(frb, frb->write_sector, 0u, &first) ==
               MOS_FRB_OK &&
           first.seq != MOS_FRB_SEQ_EMPTY)
        {
            uint32_t new_oldest;

            if(frb->valid_count == 0u)
            {
                status = frb_init_sector(frb, frb->write_sector);
                if(status != MOS_FRB_OK) { return status; }
            }
            else if(frb->oldest_sector == frb->write_sector)
            {
                new_oldest = frb->oldest_seq - frb->oldest_offset +
                             frb->records_per_sector;
                status = frb_init_sector(frb, frb->write_sector);
                if(status != MOS_FRB_OK) { return status; }
                if(new_oldest >= frb->write_seq)
                {
                    frb->oldest_seq = 0u;
                    frb->valid_count = 0u;
                }
                else
                {
                    frb->oldest_seq = new_oldest;
                    frb->oldest_sector =
                        (uint16_t)((frb->write_sector + 1u) %
                                   frb->sector_count);
                    frb->oldest_offset = 0u;
                    frb->valid_count = frb->write_seq - new_oldest;
                }
            }
            else
            {
                status = frb_init_sector(frb, frb->write_sector);
                if(status != MOS_FRB_OK) { return status; }
            }
        }
    }

    record_buf = frb->work_buf;
    hdr = (mos_frb_record_hdr_t *)(void *)record_buf;
    hdr->seq = frb->write_seq;
    hdr->timestamp = timestamp;
    hdr->flags = 0xFFu;
    hdr->type = type;
    hdr->reserved = 0xFFFFu;
    memcpy(record_buf + MOS_FRB_RECORD_HDR_SIZE, data, frb->data_size);
    {
        uint16_t crc = frb_record_crc(record_buf, frb->data_size);
        size_t pad_off = MOS_FRB_RECORD_HDR_SIZE + frb->data_size +
                         MOS_FRB_CRC_SIZE;
        memcpy(record_buf + MOS_FRB_RECORD_HDR_SIZE + frb->data_size, &crc,
               sizeof(crc));
        if(frb->record_size > pad_off)
        {
            memset(record_buf + pad_off, 0xFF, frb->record_size - pad_off);
        }
    }
    written_sector = frb->write_sector;
    written_offset = frb->write_offset;
    status = frb_ops_write(frb,
                           frb_record_off(frb, written_sector, written_offset),
                           record_buf, frb->record_size);
    if(status != MOS_FRB_OK) { return status; }

    frb->write_seq++;
    frb->write_offset++;
    frb->valid_count++;
    if(frb->write_offset >= frb->records_per_sector)
    {
        frb->write_sector =
            (uint16_t)((frb->write_sector + 1u) % frb->sector_count);
        frb->write_offset = 0u;
    }
    if(frb->oldest_seq == 0u)
    {
        frb->oldest_seq = hdr->seq;
        frb->oldest_sector = written_sector;
        frb->oldest_offset = written_offset;
    }
    return MOS_FRB_OK;
}

int mos_frb_read_by_seq(mos_frb_t *frb, uint32_t seq, void *data,
                        uint32_t *timestamp)
{
    uint16_t sector;
    uint16_t index;
    mos_frb_record_hdr_t hdr;
    int status;

    status = frb_ready(frb);
    if(status != MOS_FRB_OK) { return status; }
    status = frb_find_location(frb, seq, &sector, &index);
    if(status == MOS_FRB_OK)
    {
        status = frb_read_record_full(frb, sector, index, &hdr, data);
        if(status == MOS_FRB_OK && hdr.seq != seq)
        {
            status = MOS_FRB_ERR_NOT_FOUND;
        }
        if(status == MOS_FRB_OK && timestamp != NULL)
        {
            *timestamp = hdr.timestamp;
        }
    }
    return status;
}

int mos_frb_read_by_index(mos_frb_t *frb, int32_t index, void *data,
                          uint32_t *timestamp)
{
    uint32_t seq;
    int status;

    status = frb_ready(frb);
    if(status != MOS_FRB_OK) { return status; }
    if(frb->valid_count == 0u) { return MOS_FRB_ERR_NOT_FOUND; }
    if(index >= 0)
    {
        seq = frb->oldest_seq + (uint32_t)index;
    }
    else
    {
        seq = (uint32_t)((int32_t)frb->write_seq + index);
    }
    return mos_frb_read_by_seq(frb, seq, data, timestamp);
}

int mos_frb_read_latest(mos_frb_t *frb, void *data, uint32_t *timestamp)
{
    uint32_t seq;
    int status;

    status = frb_ready(frb);
    if(status != MOS_FRB_OK) { return status; }
    if(frb->valid_count == 0u || frb->write_seq <= 1u)
    {
        return MOS_FRB_ERR_NOT_FOUND;
    }
    seq = frb->write_seq - 1u;
    return mos_frb_read_by_seq(frb, seq, data, timestamp);
}

int mos_frb_read_oldest(mos_frb_t *frb, void *data, uint32_t *timestamp)
{
    uint32_t seq;
    int status;

    status = frb_ready(frb);
    if(status != MOS_FRB_OK) { return status; }
    if(frb->valid_count == 0u || frb->oldest_seq == 0u)
    {
        return MOS_FRB_ERR_NOT_FOUND;
    }
    seq = frb->oldest_seq;
    return mos_frb_read_by_seq(frb, seq, data, timestamp);
}

int mos_frb_get_record_info(mos_frb_t *frb, uint32_t seq,
                            mos_frb_record_info_t *info)
{
    uint16_t sector;
    uint16_t index;
    mos_frb_record_hdr_t hdr;
    int status;

    if(info == NULL) { return MOS_FRB_ERR_ARG; }
    status = frb_ready(frb);
    if(status != MOS_FRB_OK) { return status; }
    status = frb_read_record_hdr_by_seq(frb, seq, &sector, &index, &hdr);
    if(status == MOS_FRB_OK)
    {
        info->seq = hdr.seq;
        info->timestamp = hdr.timestamp;
        info->flags = hdr.flags;
        info->type = hdr.type;
        info->sector = sector;
        info->offset = index;
    }
    return status;
}

int mos_frb_mark(mos_frb_t *frb, uint32_t seq, uint8_t mark)
{
    uint16_t sector;
    uint16_t index;
    uint32_t flags_off;
    uint8_t current;
    uint8_t next;
    mos_frb_record_hdr_t hdr;
    int status;

    if(mark == 0u) { return MOS_FRB_ERR_ARG; }
    status = frb_ready(frb);
    if(status != MOS_FRB_OK) { return status; }
    status = frb_read_record_hdr_by_seq(frb, seq, &sector, &index, &hdr);
    if(status != MOS_FRB_OK) { return status; }

    flags_off = frb_record_off(frb, sector, index) +
                (uint32_t)offsetof(mos_frb_record_hdr_t, flags);
    current = hdr.flags;
    next = (uint8_t)(current & (uint8_t)~mark);
    if(next != current)
    {
        status = frb_ops_write(frb, flags_off, &next, 1u);
    }
    return status;
}

int mos_frb_get_flags(mos_frb_t *frb, uint32_t seq, uint8_t *flags)
{
    mos_frb_record_info_t info;
    int status;

    if(flags == NULL) { return MOS_FRB_ERR_ARG; }
    status = mos_frb_get_record_info(frb, seq, &info);
    if(status != MOS_FRB_OK) { return status; }
    *flags = info.flags;
    return MOS_FRB_OK;
}

int mos_frb_is_marked(mos_frb_t *frb, uint32_t seq, uint8_t mark, bool *result)
{
    uint8_t flags;
    int status;

    if(result == NULL || mark == 0u) { return MOS_FRB_ERR_ARG; }
    status = mos_frb_get_flags(frb, seq, &flags);
    if(status != MOS_FRB_OK) { return status; }
    *result = ((flags & mark) == 0u);
    return MOS_FRB_OK;
}

uint32_t mos_frb_count(mos_frb_t *frb)
{
    if(frb == NULL || !frb->initialized) { return 0u; }
    return frb->valid_count;
}

uint32_t mos_frb_capacity(mos_frb_t *frb)
{
    if(frb == NULL || !frb->initialized) { return 0u; }
    return frb->total_records;
}

uint32_t mos_frb_get_latest_seq(mos_frb_t *frb)
{
    if(frb == NULL || !frb->initialized) { return 0u; }
    return (frb->write_seq > 1u) ? (frb->write_seq - 1u) : 0u;
}

uint32_t mos_frb_get_oldest_seq(mos_frb_t *frb)
{
    if(frb == NULL || !frb->initialized) { return 0u; }
    return frb->oldest_seq;
}

bool mos_frb_is_empty(mos_frb_t *frb)
{
    if(frb == NULL || !frb->initialized) { return true; }
    return (frb->valid_count == 0u);
}

bool mos_frb_is_full(mos_frb_t *frb)
{
    if(frb == NULL || !frb->initialized) { return false; }
    return (frb->valid_count >= frb->total_records);
}

static int32_t frb_collect(mos_frb_t *frb, uint32_t *seq_list,
                           uint16_t max_count,
                           bool (*match)(const mos_frb_record_hdr_t *h,
                                         void *c),
                           void *ctx)
{
    uint16_t count = 0u;
    uint32_t seq;

    for(seq = frb->oldest_seq; seq < frb->write_seq && count < max_count;
        seq++)
    {
        uint16_t sector;
        uint16_t index;
        mos_frb_record_hdr_t rhdr;

        if(frb_read_record_hdr_by_seq(frb, seq, &sector, &index, &rhdr) !=
           MOS_FRB_OK)
        {
            continue;
        }
        if(match(&rhdr, ctx)) { seq_list[count++] = rhdr.seq; }
    }
    return (int32_t)count;
}

typedef struct
{
    uint8_t mark;
    bool    unmarked;
} frb_mark_ctx_t;

static bool frb_mark_match(const mos_frb_record_hdr_t *h, void *ctx)
{
    const frb_mark_ctx_t *c = (const frb_mark_ctx_t *)ctx;
    bool is_marked = ((h->flags & c->mark) == 0u);
    return c->unmarked ? !is_marked : is_marked;
}

int32_t mos_frb_find_by_mark(mos_frb_t *frb, uint8_t mark, bool unmarked,
                             uint32_t *seq_list, uint16_t max_count)
{
    frb_mark_ctx_t ctx;

    if(frb == NULL || !frb->initialized || seq_list == NULL ||
       max_count == 0u || mark == 0u)
    {
        return 0;
    }
    ctx.mark = mark;
    ctx.unmarked = unmarked;
    return frb_collect(frb, seq_list, max_count, frb_mark_match, &ctx);
}

typedef struct
{
    uint32_t start_time;
    uint32_t end_time;
} frb_time_ctx_t;

static bool frb_time_match(const mos_frb_record_hdr_t *h, void *ctx)
{
    const frb_time_ctx_t *c = (const frb_time_ctx_t *)ctx;
    return h->timestamp >= c->start_time && h->timestamp <= c->end_time;
}

int32_t mos_frb_find_by_time(mos_frb_t *frb, uint32_t start_time,
                             uint32_t end_time, uint32_t *seq_list,
                             uint16_t max_count)
{
    frb_time_ctx_t ctx;

    if(frb == NULL || !frb->initialized || seq_list == NULL || max_count == 0u)
    {
        return 0;
    }
    ctx.start_time = start_time;
    ctx.end_time = end_time;
    return frb_collect(frb, seq_list, max_count, frb_time_match, &ctx);
}

uint32_t mos_frb_count_unmarked(mos_frb_t *frb, uint8_t mark)
{
    uint32_t count = 0u;
    uint32_t seq;

    if(frb == NULL || !frb->initialized || mark == 0u) { return 0u; }
    for(seq = frb->oldest_seq; seq < frb->write_seq; seq++)
    {
        uint16_t sector;
        uint16_t index;
        mos_frb_record_hdr_t rhdr;

        if(frb_read_record_hdr_by_seq(frb, seq, &sector, &index, &rhdr) !=
           MOS_FRB_OK)
        {
            continue;
        }
        if((rhdr.flags & mark) != 0u) { count++; }
    }
    return count;
}

static int32_t frb_walk_impl(mos_frb_t *frb, mos_frb_walk_cb_t callback,
                             void *arg, bool read_data, bool forward)
{
    int32_t walked = 0;
    uint32_t start_seq = frb->oldest_seq;
    uint32_t end_seq = frb->write_seq;
    uint32_t seq;

    for(seq = forward ? start_seq : (end_seq - 1u);
        seq < end_seq && seq >= start_seq;
        seq += forward ? 1u : (uint32_t)-1)
    {
        uint16_t sector;
        uint16_t index;
        mos_frb_record_hdr_t hdr;
        mos_frb_record_info_t info;
        void *data_ptr = NULL;
        int rc;

        if(frb_read_record_hdr_by_seq(frb, seq, &sector, &index, &hdr) !=
           MOS_FRB_OK)
        {
            continue;
        }
        info.seq = hdr.seq;
        info.timestamp = hdr.timestamp;
        info.flags = hdr.flags;
        info.type = hdr.type;
        info.sector = sector;
        info.offset = index;
        if(read_data)
        {
            if(frb_read_record_full(frb, sector, index, NULL, NULL) ==
               MOS_FRB_OK)
            {
                data_ptr = frb->work_buf + MOS_FRB_RECORD_HDR_SIZE;
            }
        }
        rc = callback(&info, data_ptr, arg);
        walked++;
        if(rc != 0) { break; }
        if(!forward && seq == start_seq) { break; }
    }
    return walked;
}

int32_t mos_frb_walk(mos_frb_t *frb, mos_frb_walk_cb_t callback, void *arg,
                     bool read_data)
{
    if(frb == NULL || !frb->initialized || callback == NULL) { return 0; }
    return frb_walk_impl(frb, callback, arg, read_data, true);
}

int32_t mos_frb_walk_reverse(mos_frb_t *frb, mos_frb_walk_cb_t callback,
                             void *arg, bool read_data)
{
    if(frb == NULL || !frb->initialized || callback == NULL) { return 0; }
    return frb_walk_impl(frb, callback, arg, read_data, false);
}

int mos_frb_verify(mos_frb_t *frb)
{
    uint32_t errors = 0u;
    uint32_t seq;
    int status;

    status = frb_ready(frb);
    if(status != MOS_FRB_OK) { return status; }
    if(frb->valid_count == 0u) { return MOS_FRB_OK; }
    for(seq = frb->oldest_seq; seq < frb->write_seq; seq++)
    {
        uint16_t sector;
        uint16_t index;

        mos_frb_record_hdr_t hdr;
        if(frb_find_location(frb, seq, &sector, &index) != MOS_FRB_OK ||
           frb_read_record_full(frb, sector, index, &hdr, NULL) != MOS_FRB_OK ||
           hdr.seq != seq)
        {
            errors++;
        }
    }
    return (errors == 0u) ? MOS_FRB_OK : MOS_FRB_ERR_CRC;
}

#endif /* MOS_COMMON_ENABLE_FRB */
