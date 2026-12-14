/* SPDX-License-Identifier: MIT */
/*
 * ============================================================
 * MOS Common — NVS（Zephyr NVS / Laczen 算法移植）
 * ============================================================
 *
 * 布局：扇区头部顺序写数据，尾部倒序追加 ATE；写满后 close + GC。
 * 所有 Flash 访问经 ops；无内部锁（调用方 AO 串行化）。
 * ============================================================
 */
#include "mos_nvs.h"

#if MOS_COMMON_ENABLE_NVS

#include "mos_crc.h"

#include <stddef.h>
#include <string.h>

#ifndef MOS_NVS_MIN
#define MOS_NVS_MIN(a, b) (((a) < (b)) ? (a) : (b))
#endif

/* NVS 内部地址：高 16 位扇区号，低 16 位扇区内偏移。 */
#define ADDR_SECT_MASK 0xFFFF0000u
#define ADDR_SECT_SHIFT 16u
#define ADDR_OFFS_MASK 0x0000FFFFu

#define MOS_NVS_BLOCK_SIZE 32u
#define MOS_NVS_LOOKUP_CACHE_NO_ADDR 0xFFFFFFFFu

#if MOS_NVS_DATA_CRC
#define MOS_NVS_DATA_CRC_SIZE 4u
#else
#define MOS_NVS_DATA_CRC_SIZE 0u
#endif

/* 分配表项：与 Zephyr/生产版磁盘布局完全一致（8 字节，字段天然对齐）。 */
typedef struct {
    uint16_t id;      /* 数据 id；0xFFFF 为 close/gc_done 等特殊项 */
    uint16_t offset;  /* 数据在扇区内的偏移 */
    uint16_t len;     /* 数据长度（含尾随 CRC32，若启用） */
    uint8_t part;     /* 多段数据保留字段，固定 0xFF */
    uint8_t crc8;     /* 前 7 字节的 CRC-8/SMBUS（seed 0xFF） */
} mos_nvs_ate_t;

typedef char mos_nvs_ate_size_check[(sizeof(mos_nvs_ate_t) == 8u) ? 1 : -1];

static int32_t nvs_prev_ate(mos_nvs_t *fs, uint32_t *addr, mos_nvs_ate_t *ate);
#if MOS_NVS_LOOKUP_CACHE
static size_t nvs_lookup_cache_pos(uint16_t id);
static void nvs_lookup_cache_invalidate(mos_nvs_t *fs, uint32_t sector);
static int32_t nvs_lookup_cache_rebuild(mos_nvs_t *fs);
#endif

/* 直接返回 MOS_NVS_ERR_*（已是负数）。 */
static int32_t nvs_err(int status)
{
    return (int32_t)status;
}

/* ============================================================================
 * 底层 flash 访问：NVS 内部地址 → 分区偏移
 * ============================================================================ */

/* nvs 地址转分区内的字节偏移。 */
static uint32_t nvs_addr_to_offset(const mos_nvs_t *fs, uint32_t addr)
{
    return (addr >> ADDR_SECT_SHIFT) * (uint32_t)fs->sector_size +
           (addr & ADDR_OFFS_MASK);
}

/* 对齐到 write_block_size 的写入；尾部不足一个粒度时补擦除值。 */
static int32_t nvs_flash_al_wrt(mos_nvs_t *fs, uint32_t addr, const void *data,
                                size_t len)
{
    const uint8_t *data8 = (const uint8_t *)data;
    uint32_t offset;
    size_t blen;
    uint8_t buf[MOS_NVS_BLOCK_SIZE];
    int st;

    if (len == 0u) {
        return 0;
    }

    offset = nvs_addr_to_offset(fs, addr);
    blen = len & ~(fs->write_block_size - 1u);

    if (blen > 0u) {
        st = fs->ops.write_fn(offset, data8, blen, fs->ops.user);
        if (st != 0) {
            return nvs_err(MOS_NVS_ERR_IO);
        }
        len -= blen;
        offset += (uint32_t)blen;
        data8 += blen;
    }

    if (len) {
        memcpy(buf, data8, len);
        memset(buf + len, fs->erase_value, fs->write_block_size - len);
        st = fs->ops.write_fn(offset, buf, fs->write_block_size, fs->ops.user);
        if (st != 0) {
            return nvs_err(MOS_NVS_ERR_IO);
        }
    }

    return 0;
}

/* nvs 地址读。 */
static int32_t nvs_flash_rd(mos_nvs_t *fs, uint32_t addr, void *data, size_t len)
{
    int st = fs->ops.read_fn(nvs_addr_to_offset(fs, addr), data, len, fs->ops.user);
    return (st == 0) ? 0 : nvs_err(MOS_NVS_ERR_IO);
}

/* 返回按 write_block_size 对齐后的长度。 */
static size_t nvs_al_size(const mos_nvs_t *fs, size_t len)
{
    size_t write_block_size = fs->write_block_size;

    if (write_block_size <= 1u) {
        return len;
    }
    return (len + (write_block_size - 1u)) & ~(write_block_size - 1u);
}

/* 数据区逻辑长度：删除写为 0；否则含尾随 CRC。 */
static uint16_t nvs_data_len_with_crc(size_t len)
{
    return (uint16_t)(len ? (len + MOS_NVS_DATA_CRC_SIZE) : 0u);
}

/* 与 flash 中数据按块比较；0 相同 / 1 不同 / <0 错误。 */
static int32_t nvs_flash_block_cmp(mos_nvs_t *fs, uint32_t addr,
                                   const void *data, size_t len)
{
    const uint8_t *data8 = (const uint8_t *)data;
    uint8_t buf[MOS_NVS_BLOCK_SIZE];
    size_t bytes_to_cmp, block_size;
    int32_t rc;

    block_size = MOS_NVS_BLOCK_SIZE & ~(fs->write_block_size - 1u);

    while (len) {
        bytes_to_cmp = MOS_NVS_MIN(block_size, len);
        rc = nvs_flash_rd(fs, addr, buf, bytes_to_cmp);
        if (rc) {
            return rc;
        }
        if (memcmp(data8, buf, bytes_to_cmp) != 0) {
            return 1;
        }
        len -= bytes_to_cmp;
        addr += (uint32_t)bytes_to_cmp;
        data8 += bytes_to_cmp;
    }
    return 0;
}

/* 与常量比较；0 全等 / 1 不等 / <0 错误。 */
static int32_t nvs_flash_cmp_const(mos_nvs_t *fs, uint32_t addr, uint8_t value,
                                   size_t len)
{
    uint8_t buf[MOS_NVS_BLOCK_SIZE];
    size_t bytes_to_cmp, block_size;
    int32_t rc;

    block_size = MOS_NVS_BLOCK_SIZE & ~(fs->write_block_size - 1u);

    while (len) {
        bytes_to_cmp = MOS_NVS_MIN(block_size, len);
        rc = nvs_flash_rd(fs, addr, buf, bytes_to_cmp);
        if (rc) {
            return rc;
        }
        for (size_t i = 0; i < bytes_to_cmp; i++) {
            if (buf[i] != value) {
                return 1;
            }
        }
        len -= bytes_to_cmp;
        addr += (uint32_t)bytes_to_cmp;
    }
    return 0;
}

/* ============================================================================
 * ATE 与数据写
 * ============================================================================ */

/* ATE CRC8：poly 0x07 MSB-first、seed 0xFF，等价 Zephyr crc8_ccitt(0xff,...)。 */
static uint8_t nvs_ate_crc8(const mos_nvs_ate_t *entry)
{
    return mos_crc8_smbus_update(0xFFu, entry, offsetof(mos_nvs_ate_t, crc8));
}

static void nvs_ate_crc8_update(mos_nvs_ate_t *entry)
{
    entry->crc8 = nvs_ate_crc8(entry);
}

/* 0 有效 / 1 CRC 失配。 */
static int32_t nvs_ate_crc8_check(const mos_nvs_ate_t *entry)
{
    return (nvs_ate_crc8(entry) == entry->crc8) ? 0 : 1;
}

static int32_t nvs_ate_cmp_const(const mos_nvs_ate_t *entry, uint8_t value)
{
    const uint8_t *data8 = (const uint8_t *)entry;

    for (size_t i = 0; i < sizeof(mos_nvs_ate_t); i++) {
        if (data8[i] != value) {
            return 1;
        }
    }
    return 0;
}

/* ATE 有效：CRC8 正确，且数据区止于本 ATE 偏移之前（写序约束）。 */
static int32_t nvs_ate_valid(mos_nvs_t *fs, uint32_t ate_addr,
                             const mos_nvs_ate_t *entry)
{
    uint32_t position = (uint32_t)entry->offset + entry->len;

    (void)fs;
    if (nvs_ate_crc8_check(entry) ||
        (position > (ate_addr & ADDR_OFFS_MASK))) {
        return 0;
    }
#if MOS_NVS_DATA_CRC
    if ((entry->len != 0u) && (entry->len < MOS_NVS_DATA_CRC_SIZE)) {
        return 0;
    }
#endif
    return 1;
}

/* close ATE 有效：普通 ATE 合法 + id=0xFFFF + len=0 + offset 落在
 * ATE 倍数边界上。 */
static int32_t nvs_close_ate_valid(mos_nvs_t *fs, const mos_nvs_ate_t *entry)
{
    size_t ate_size = nvs_al_size(fs, sizeof(mos_nvs_ate_t));

    if (!nvs_ate_valid(fs, (uint32_t)(fs->sector_size - ate_size), entry) ||
        (entry->len != 0u) || (entry->id != 0xFFFFu)) {
        return 0;
    }
    if (entry->offset >= (uint16_t)(fs->sector_size - ate_size)) {
        return 0;
    }
    if ((fs->sector_size - entry->offset) % ate_size) {
        return 0;
    }
    return 1;
}

static int32_t nvs_flash_ate_rd(mos_nvs_t *fs, uint32_t addr, mos_nvs_ate_t *entry)
{
    return nvs_flash_rd(fs, addr, entry, sizeof(mos_nvs_ate_t));
}

/* 追加 ATE 并回退写指针；顺手更新查找缓存。 */
static int32_t nvs_flash_ate_wrt(mos_nvs_t *fs, const mos_nvs_ate_t *entry)
{
    int32_t rc = nvs_flash_al_wrt(fs, fs->ate_wra, entry, sizeof(mos_nvs_ate_t));

    if (rc != 0) {
        return rc;
    }
#if MOS_NVS_LOOKUP_CACHE
    /* 0xFFFF 为特殊标识，不进缓存。 */
    if (entry->id != 0xFFFFu) {
        fs->lookup_cache[nvs_lookup_cache_pos(entry->id)] = fs->ate_wra;
    }
#endif
    fs->ate_wra -= (uint32_t)nvs_al_size(fs, sizeof(mos_nvs_ate_t));
    return 0;
}

/* 写数据区；非删除写且开启数据 CRC 时尾随附加 CRC32。 */
static int32_t nvs_flash_data_wrt(mos_nvs_t *fs, const void *data, size_t len,
                                  bool compute_crc)
{
    int32_t rc;

#if MOS_NVS_DATA_CRC
    if (compute_crc && (len > 0u)) {
        size_t aligned_len, data_len = len;
        const uint8_t *data8 = (const uint8_t *)data;
        uint8_t buf[MOS_NVS_BLOCK_SIZE + MOS_NVS_DATA_CRC_SIZE];
        uint8_t *pbuf;
        uint32_t data_crc;

        /* 先写对齐主体，CRC 与尾部余量合并成最后一次写。 */
        aligned_len = len & ~(fs->write_block_size - 1u);
        rc = nvs_flash_al_wrt(fs, fs->data_wra, data8, aligned_len);
        fs->data_wra += (uint32_t)aligned_len;
        if (rc) {
            return rc;
        }
        data8 += aligned_len;
        len -= aligned_len;

        pbuf = buf;
        if (len) {
            memcpy(pbuf, data8, len);
            pbuf += len;
        }
        data_crc = mos_crc32_ieee(data, data_len);
        memcpy(pbuf, &data_crc, sizeof(data_crc));
        len += sizeof(data_crc);
        rc = nvs_flash_al_wrt(fs, fs->data_wra, buf, len);
    } else {
        rc = nvs_flash_al_wrt(fs, fs->data_wra, data, len);
    }
#else
    (void)compute_crc;
    rc = nvs_flash_al_wrt(fs, fs->data_wra, data, len);
#endif

    fs->data_wra += (uint32_t)nvs_al_size(fs, len);
    return rc;
}

/* 数据 + ATE 一整条记录；数据先写 ATE 后写，掉电时 ATE 失配即整笔作废。 */
static int32_t nvs_flash_wrt_entry(mos_nvs_t *fs, uint16_t id, const void *data,
                                   size_t len)
{
    int32_t rc;
    mos_nvs_ate_t entry;

    entry.id = id;
    entry.offset = (uint16_t)(fs->data_wra & ADDR_OFFS_MASK);
    entry.len = nvs_data_len_with_crc(len);
    entry.part = 0xFFu;

    rc = nvs_flash_data_wrt(fs, data, len, true);
    if (rc) {
        return rc;
    }
    nvs_ate_crc8_update(&entry);
    return nvs_flash_ate_wrt(fs, &entry);
}

/* ============================================================================
 * 扇区管理
 * ============================================================================ */

/* 擦除一个扇区并回读验证全为擦除值。 */
static int32_t nvs_flash_erase_sector(mos_nvs_t *fs, uint32_t addr)
{
    uint32_t offset;
    int st;

    addr &= ADDR_SECT_MASK;
    offset = nvs_addr_to_offset(fs, addr);

#if MOS_NVS_LOOKUP_CACHE
    nvs_lookup_cache_invalidate(fs, addr >> ADDR_SECT_SHIFT);
#endif
    st = fs->ops.erase_fn(offset, fs->sector_size, fs->ops.user);
    if (st != 0) {
        return nvs_err(MOS_NVS_ERR_IO);
    }

    {
        int32_t cmp = nvs_flash_cmp_const(fs, addr, fs->erase_value, fs->sector_size);
        if (cmp < 0) {
            return cmp;
        }
        if (cmp != 0) {
            return nvs_err(MOS_NVS_ERR_STORAGE);
        }
    }
    return 0;
}

static void nvs_sector_advance(const mos_nvs_t *fs, uint32_t *addr)
{
    *addr += (1u << ADDR_SECT_SHIFT);
    if ((*addr >> ADDR_SECT_SHIFT) == fs->sector_count) {
        *addr -= ((uint32_t)fs->sector_count << ADDR_SECT_SHIFT);
    }
}

/* close ATE 写到扇区尾部封区，写指针推进到下一扇区。 */
static int32_t nvs_sector_close(mos_nvs_t *fs)
{
    mos_nvs_ate_t close_ate;
    size_t ate_size = nvs_al_size(fs, sizeof(mos_nvs_ate_t));
    uint32_t saved_ate_wra = fs->ate_wra;
    int32_t rc;

    close_ate.id = 0xFFFFu;
    close_ate.len = 0u;
    close_ate.offset = (uint16_t)((fs->ate_wra + ate_size) & ADDR_OFFS_MASK);
    close_ate.part = 0xFFu;

    fs->ate_wra &= ADDR_SECT_MASK;
    fs->ate_wra += (uint32_t)(fs->sector_size - ate_size);
    nvs_ate_crc8_update(&close_ate);
    rc = nvs_flash_ate_wrt(fs, &close_ate);
    if (rc != 0) {
        fs->ate_wra = saved_ate_wra;
        return rc;
    }
    nvs_sector_advance(fs, &fs->ate_wra);
    fs->data_wra = fs->ate_wra & ADDR_SECT_MASK;
    return 0;
}

/* gc_done 标记：GC 完成证据，供启动时判断"扇区被擦是因为 GC 完成"。 */
static int32_t nvs_add_gc_done_ate(mos_nvs_t *fs)
{
    mos_nvs_ate_t gc_done_ate;
    gc_done_ate.id = 0xFFFFu;
    gc_done_ate.len = 0u;
    gc_done_ate.part = 0xFFu;
    gc_done_ate.offset = (uint16_t)(fs->data_wra & ADDR_OFFS_MASK);
    nvs_ate_crc8_update(&gc_done_ate);
    return nvs_flash_ate_wrt(fs, &gc_done_ate);
}

/* 数据块搬到当前 data_wra；内容原样重写，CRC 无需重算。 */
static int32_t nvs_flash_block_move(mos_nvs_t *fs, uint32_t addr, size_t len)
{
    uint8_t buf[MOS_NVS_BLOCK_SIZE];
    size_t bytes_to_copy, block_size;
    int32_t rc;

    block_size = MOS_NVS_BLOCK_SIZE & ~(fs->write_block_size - 1u);

    while (len) {
        bytes_to_copy = MOS_NVS_MIN(block_size, len);
        rc = nvs_flash_rd(fs, addr, buf, bytes_to_copy);
        if (rc) {
            return rc;
        }
        rc = nvs_flash_data_wrt(fs, buf, bytes_to_copy, false);
        if (rc) {
            return rc;
        }
        len -= bytes_to_copy;
        addr += (uint32_t)bytes_to_copy;
    }
    return 0;
}

/* ============================================================================
 * ATE 链遍历与恢复
 * ============================================================================ */

/* close ATE 无效时回扫整段 ATE 区找最后一条有效 ATE；*addr 更新到该位置。 */
static int32_t nvs_recover_last_ate(mos_nvs_t *fs, uint32_t *addr)
{
    uint32_t data_end_addr, ate_end_addr;
    mos_nvs_ate_t end_ate;
    size_t ate_size;
    int32_t rc;
    ate_size = nvs_al_size(fs, sizeof(mos_nvs_ate_t));
    *addr -= (uint32_t)ate_size;
    ate_end_addr = *addr;
    data_end_addr = *addr & ADDR_SECT_MASK;

    while (ate_end_addr >= data_end_addr) {
        rc = nvs_flash_ate_rd(fs, ate_end_addr, &end_ate);
        if (rc) {
            return rc;
        }
        if (nvs_ate_valid(fs, ate_end_addr, &end_ate)) {
            uint32_t cand = (ate_end_addr & ADDR_SECT_MASK) +
                            (uint32_t)end_ate.offset + end_ate.len;
            if (cand > data_end_addr) {
                data_end_addr = cand;
            }
            *addr = ate_end_addr;
        }
        if ((ate_end_addr & ADDR_OFFS_MASK) < ate_size) {
            break;
        }
        ate_end_addr -= (uint32_t)ate_size;
    }
    return 0;
}

/* 沿 ATE 链从新到旧走一步：读 *addr 处 ATE，*addr 更新为前一条 ATE 地址。 */
static int32_t nvs_prev_ate(mos_nvs_t *fs, uint32_t *addr, mos_nvs_ate_t *ate)
{
    mos_nvs_ate_t close_ate;
    size_t ate_size;
    int32_t rc;

    ate_size = nvs_al_size(fs, sizeof(mos_nvs_ate_t));
    rc = nvs_flash_ate_rd(fs, *addr, ate);
    if (rc) {
        return rc;
    }

    *addr += (uint32_t)ate_size;
    if (((*addr) & ADDR_OFFS_MASK) != (fs->sector_size - ate_size)) {
        return 0;
    }

    /* 已到本扇区 ATE 区底，跳到上一扇区尾继续。 */
    if (((*addr) >> ADDR_SECT_SHIFT) == 0u) {
        *addr += ((uint32_t)(fs->sector_count - 1) << ADDR_SECT_SHIFT);
    } else {
        *addr -= (1u << ADDR_SECT_SHIFT);
    }

    rc = nvs_flash_ate_rd(fs, *addr, &close_ate);
    if (rc) {
        return rc;
    }
    rc = nvs_ate_cmp_const(&close_ate, fs->erase_value);
    if (!rc) {
        /* 上一扇区 ATE 区全空：已到文件系统末尾。 */
        *addr = fs->ate_wra;
        return 0;
    }

    /* close ATE 有效则跳到其指向的最后一条 ATE；无效则回扫恢复。 */
    if (nvs_close_ate_valid(fs, &close_ate)) {
        (*addr) &= ADDR_SECT_MASK;
        (*addr) += close_ate.offset;
        return 0;
    }
    return nvs_recover_last_ate(fs, addr);
}

/* ============================================================================
 * GC：把旧扇区仍有效的条目搬到新扇区，然后擦旧扇区
 * ============================================================================ */

static int32_t nvs_gc(mos_nvs_t *fs)
{
    int32_t rc;
    mos_nvs_ate_t close_ate, gc_ate, wlk_ate;
    uint32_t sec_addr, gc_addr, gc_prev_addr, wlk_addr, wlk_prev_addr;
    uint32_t data_addr, stop_addr;
    size_t ate_size;

    ate_size = nvs_al_size(fs, sizeof(mos_nvs_ate_t));

    /* GC 源扇区 = 当前写扇区的下一扇区。 */
    sec_addr = (fs->ate_wra & ADDR_SECT_MASK);
    nvs_sector_advance(fs, &sec_addr);
    gc_addr = sec_addr + fs->sector_size - ate_size;

    /* 源扇区未关闭则无事可做。 */
    rc = nvs_flash_ate_rd(fs, gc_addr, &close_ate);
    if (rc < 0) {
        return rc;
    }
    rc = nvs_ate_cmp_const(&close_ate, fs->erase_value);
    if (!rc) {
        goto gc_done;
    }

    stop_addr = gc_addr - ate_size;
    if (nvs_close_ate_valid(fs, &close_ate)) {
        gc_addr &= ADDR_SECT_MASK;
        gc_addr += close_ate.offset;
    } else {
        rc = nvs_recover_last_ate(fs, &gc_addr);
        if (rc) {
            return rc;
        }
    }

    do {
        gc_prev_addr = gc_addr;
        rc = nvs_prev_ate(fs, &gc_addr, &gc_ate);
        if (rc) {
            return rc;
        }
        if (!nvs_ate_valid(fs, gc_prev_addr, &gc_ate)) {
            continue;
        }

        /* 从新扇区反向走链，确认源条目是否仍为最新值。 */
#if MOS_NVS_LOOKUP_CACHE
        wlk_addr = fs->lookup_cache[nvs_lookup_cache_pos(gc_ate.id)];
        if (wlk_addr == MOS_NVS_LOOKUP_CACHE_NO_ADDR) {
            wlk_addr = fs->ate_wra;
        }
#else
        wlk_addr = fs->ate_wra;
#endif
        do {
            wlk_prev_addr = wlk_addr;
            rc = nvs_prev_ate(fs, &wlk_addr, &wlk_ate);
            if (rc) {
                return rc;
            }
            if ((wlk_ate.id == gc_ate.id) &&
                nvs_ate_valid(fs, wlk_prev_addr, &wlk_ate)) {
                break;
            }
        } while (wlk_addr != fs->ate_wra);

        /* 走链回到自身说明它仍是最新值：搬迁（删除条目不搬）。 */
        if ((wlk_prev_addr == gc_prev_addr) && gc_ate.len) {
            size_t need = nvs_al_size(fs, gc_ate.len) + (2u * ate_size);
            if ((fs->ate_wra < fs->data_wra) ||
                ((size_t)(fs->ate_wra - fs->data_wra) < need)) {
                return nvs_err(MOS_NVS_ERR_STORAGE);
            }
            data_addr = (gc_prev_addr & ADDR_SECT_MASK) + gc_ate.offset;
            gc_ate.offset = (uint16_t)(fs->data_wra & ADDR_OFFS_MASK);
            nvs_ate_crc8_update(&gc_ate);
            rc = nvs_flash_block_move(fs, data_addr, gc_ate.len);
            if (rc) {
                return rc;
            }
            rc = nvs_flash_ate_wrt(fs, &gc_ate);
            if (rc) {
                return rc;
            }
        }
    } while (gc_prev_addr != stop_addr);

gc_done:
    /* 写 gc_done 标记供启动识别"GC 已完成的擦除"；空间不足则拒绝擦除源扇区。 */
    if ((fs->ate_wra < fs->data_wra) ||
        ((size_t)(fs->ate_wra - fs->data_wra) < ate_size)) {
        return nvs_err(MOS_NVS_ERR_STORAGE);
    }
    rc = nvs_add_gc_done_ate(fs);
    if (rc) {
        return rc;
    }
    return nvs_flash_erase_sector(fs, sec_addr);
}

/* ============================================================================
 * 启动恢复：定位写指针、恢复中断的 GC、重建缓存
 * ============================================================================ */

static int32_t nvs_startup(mos_nvs_t *fs)
{
    int32_t rc;
    mos_nvs_ate_t last_ate;
    size_t ate_size, empty_len;
    uint32_t addr = 0u;
    uint16_t i, closed_sectors = 0;
    uint8_t erase_value = fs->erase_value;
    ate_size = nvs_al_size(fs, sizeof(mos_nvs_ate_t));

    /* 扫描各扇区尾的 close 位，找"已关闭扇区之后的开放扇区"作为写扇区。 */
    for (i = 0; i < fs->sector_count; i++) {
        addr = ((uint32_t)i << ADDR_SECT_SHIFT) +
               (uint32_t)(fs->sector_size - ate_size);
        rc = nvs_flash_cmp_const(fs, addr, erase_value, sizeof(mos_nvs_ate_t));
        if (rc < 0) {
            goto end;
        }
        if (rc) {
            /* close 位非空 → 该扇区已关闭；查下一扇区是否开放。 */
            closed_sectors++;
            nvs_sector_advance(fs, &addr);
            rc = nvs_flash_cmp_const(fs, addr, erase_value,
                                     sizeof(mos_nvs_ate_t));
            if (rc < 0) {
                goto end;
            }
            if (!rc) {
                break; /* 开放扇区 */
            }
        }
    }

    /* 全部扇区关闭 = 非 NVS 数据或不可恢复的损坏。 */
    if (closed_sectors == fs->sector_count) {
#if MOS_NVS_INIT_BAD_REGION
        {
            int st = fs->ops.erase_fn(0u,
                (size_t)fs->sector_size * fs->sector_count, fs->ops.user);
            if (st != 0) {
                rc = nvs_err(MOS_NVS_ERR_IO);
                goto end;
            }
        }
        i = fs->sector_count;
        addr = ((uint32_t)(fs->sector_count - 1) << ADDR_SECT_SHIFT) +
               (uint32_t)(fs->sector_size - ate_size);
#else
        rc = nvs_err(MOS_NVS_ERR_STORAGE);
        goto end;
#endif
    }

    if (i == fs->sector_count) {
        /* 无关闭扇区（全新区域）；仅两扇区时须确认末扇区无 ATE 残留。 */
        rc = nvs_flash_cmp_const(fs, addr - ate_size, erase_value,
                                 sizeof(mos_nvs_ate_t));
        if (rc < 0) {
            goto end;
        }
        if (!rc) {
            nvs_sector_advance(fs, &addr);
        }
    }

    /* addr 指向最近扇区的 close 位；回扫出最后一条有效 ATE。 */
    rc = nvs_recover_last_ate(fs, &addr);
    if (rc) {
        goto end;
    }

    /* 从最旧向前找首个全擦除 ATE 位置 → ate_wra；沿途有效 ATE 推进
     * data_wra 到其 offset+len。 */
    fs->ate_wra = addr;
    fs->data_wra = addr & ADDR_SECT_MASK;

    while (fs->ate_wra >= fs->data_wra) {
        rc = nvs_flash_ate_rd(fs, fs->ate_wra, &last_ate);
        if (rc) {
            goto end;
        }
        rc = nvs_ate_cmp_const(&last_ate, erase_value);
        if (!rc) {
            break; /* 空 ATE 位 = 写指针 */
        }
        if (nvs_ate_valid(fs, fs->ate_wra, &last_ate)) {
            uint32_t cand = (addr & ADDR_SECT_MASK) +
                (uint32_t)nvs_al_size(fs,
                    (size_t)last_ate.offset + last_ate.len);
            if (cand > fs->data_wra) {
                fs->data_wra = cand;
            }
            /* 扇区最末位保留给删除 ATE；此处出现数据 ATE 属异常。 */
            if ((fs->ate_wra == fs->data_wra) && last_ate.len) {
                rc = nvs_err(MOS_NVS_ERR_STORAGE);
                goto end;
            }
        }
        if ((fs->ate_wra & ADDR_OFFS_MASK) < ate_size) {
            rc = nvs_err(MOS_NVS_ERR_STORAGE);
            goto end;
        }
        fs->ate_wra -= (uint32_t)ate_size;
    }

    /* 写扇区的下一扇区非空 → 上次 GC 被中断；有 gc_done 标记则补擦，
     * 否则整段重启 GC。 */
    addr = fs->ate_wra & ADDR_SECT_MASK;
    nvs_sector_advance(fs, &addr);
    rc = nvs_flash_cmp_const(fs, addr, erase_value, fs->sector_size);
    if (rc < 0) {
        goto end;
    }
    if (rc) {
        bool gc_done_marker = false;
        mos_nvs_ate_t gc_done_ate;

        addr = fs->ate_wra + ate_size;
        while ((addr & ADDR_OFFS_MASK) < (fs->sector_size - ate_size)) {
            rc = nvs_flash_ate_rd(fs, addr, &gc_done_ate);
            if (rc) {
                goto end;
            }
            if (nvs_ate_valid(fs, addr, &gc_done_ate) &&
                (gc_done_ate.id == 0xFFFFu) && (gc_done_ate.len == 0u)) {
                gc_done_marker = true;
                break;
            }
            addr += (uint32_t)ate_size;
        }

        if (gc_done_marker) {
            addr = fs->ate_wra & ADDR_SECT_MASK;
            nvs_sector_advance(fs, &addr);
            rc = nvs_flash_erase_sector(fs, addr);
            goto end;
        }
        rc = nvs_flash_erase_sector(fs, fs->ate_wra);
        if (rc) {
            goto end;
        }
        fs->ate_wra &= ADDR_SECT_MASK;
        fs->ate_wra += (uint32_t)(fs->sector_size - 2u * ate_size);
        fs->data_wra = (fs->ate_wra & ADDR_SECT_MASK);
#if MOS_NVS_LOOKUP_CACHE
        /* 缓存尚未建立，临时指向 FS 末尾使 GC 走链正确；
         * 结束后统一 rebuild。 */
        for (i = 0; i < MOS_NVS_LOOKUP_CACHE_SIZE; i++) {
            fs->lookup_cache[i] = fs->ate_wra;
        }
#endif
        rc = nvs_gc(fs);
        goto end;
    }

    /* 最后一条 ATE 之后可能还有已写入的数据，推进 data_wra 过掉。
     * 上游 2026-02 修复：循环跑完时 data_wra 追上 ate_wra——扇区逻辑
     * 写满而非损坏，须 rc=0 否则 mount 失败（掉电写 ATE 的场景）。 */
    while (fs->ate_wra > fs->data_wra) {
        empty_len = fs->ate_wra - fs->data_wra;
        rc = nvs_flash_cmp_const(fs, fs->data_wra, erase_value, empty_len);
        if (rc < 0) {
            goto end;
        }
        if (!rc) {
            break;
        }
        fs->data_wra += fs->write_block_size;
        rc = 0; /* 逻辑写满：下次写将触发 sector_close + GC */
    }

    /* ate_wra 落在扇区首个 ATE 位但数据区非空 → 扇区无有效数据，直接擦。 */
    if ((((fs->ate_wra & ADDR_OFFS_MASK) + 2u * ate_size) == fs->sector_size) &&
        (fs->data_wra != (fs->ate_wra & ADDR_SECT_MASK))) {
        rc = nvs_flash_erase_sector(fs, fs->ate_wra);
        if (rc) {
            goto end;
        }
        fs->data_wra = fs->ate_wra & ADDR_SECT_MASK;
    }

end:
#if MOS_NVS_LOOKUP_CACHE
    if (!rc) {
        rc = nvs_lookup_cache_rebuild(fs);
    }
#endif
    /* 空扇区预写 gc_done 标记，避免届时 GC 写不下标记。 */
    if ((!rc) &&
        ((fs->ate_wra & ADDR_OFFS_MASK) == (fs->sector_size - 2u * ate_size))) {
        rc = nvs_add_gc_done_ate(fs);
    }
    return rc;
}

/* ============================================================================
 * 查找缓存（id → 最新 ATE 地址的哈希直查）
 * ============================================================================ */

#if MOS_NVS_LOOKUP_CACHE

static size_t nvs_lookup_cache_pos(uint16_t id)
{
    uint16_t hash;

    /* 16-bit 整数散列（skeeto/hash-prospector）。 */
    hash = id;
    hash ^= hash >> 8;
    hash *= 0x88b5u;
    hash ^= hash >> 7;
    hash *= 0xdb2du;
    hash ^= hash >> 9;
    return hash % MOS_NVS_LOOKUP_CACHE_SIZE;
}

static int32_t nvs_lookup_cache_rebuild(mos_nvs_t *fs)
{
    int32_t rc;
    uint32_t addr, ate_addr;
    uint32_t *cache_entry;
    mos_nvs_ate_t ate;

    memset(fs->lookup_cache, 0xFF, sizeof(fs->lookup_cache));
    addr = fs->ate_wra;

    while (true) {
        /* 保存当前位置，nvs_prev_ate 会前移 addr。 */
        ate_addr = addr;
        rc = nvs_prev_ate(fs, &addr, &ate);
        if (rc) {
            return rc;
        }

        cache_entry = &fs->lookup_cache[nvs_lookup_cache_pos(ate.id)];
        if ((ate.id != 0xFFFFu) &&
            (*cache_entry == MOS_NVS_LOOKUP_CACHE_NO_ADDR) &&
            nvs_ate_valid(fs, ate_addr, &ate)) {
            *cache_entry = ate_addr;
        }

        if (addr == fs->ate_wra) {
            break;
        }
    }
    return 0;
}

static void nvs_lookup_cache_invalidate(mos_nvs_t *fs, uint32_t sector)
{
    uint32_t *cache_entry = fs->lookup_cache;
    uint32_t *const cache_end = &fs->lookup_cache[MOS_NVS_LOOKUP_CACHE_SIZE];

    for (; cache_entry < cache_end; ++cache_entry) {
        if ((*cache_entry >> ADDR_SECT_SHIFT) == sector) {
            *cache_entry = MOS_NVS_LOOKUP_CACHE_NO_ADDR;
        }
    }
}

#endif /* MOS_NVS_LOOKUP_CACHE */

/* ============================================================================
 * 公开 API
 * ============================================================================ */

static void nvs_fs_reset(mos_nvs_t *fs)
{
    fs->ate_wra = 0u;
    fs->data_wra = 0u;
    fs->ready = false;
#if MOS_NVS_LOOKUP_CACHE
    memset(fs->lookup_cache, 0xFF, sizeof(fs->lookup_cache));
#endif
}

static int nvs_ops_ok(const mos_nvs_ops_t *ops)
{
    return (ops != NULL) && (ops->read_fn != NULL) &&
           (ops->write_fn != NULL) && (ops->erase_fn != NULL);
}

int mos_nvs_init(mos_nvs_t *fs, const mos_nvs_ops_t *ops,
                 uint16_t sector_size, uint16_t sector_count,
                 uint8_t write_block_size, uint8_t erase_value)
{
    int st;
    size_t ate_size;
    int32_t len;
    int32_t wrc;
    uint32_t magic = MOS_NVS_MAGIC_VALUE;

    if (fs == NULL) {
        return MOS_NVS_ERR_ARG;
    }
    fs->ready = false;
    if (!nvs_ops_ok(ops) || (sector_count < 2u) ||
        (sector_size == 0u) || (write_block_size == 0u) ||
        (write_block_size > MOS_NVS_BLOCK_SIZE) ||
        ((write_block_size & (write_block_size - 1u)) != 0u)) {
        return MOS_NVS_ERR_ARG;
    }

    ate_size = (sizeof(mos_nvs_ate_t) + (size_t)write_block_size - 1u) &
               ~((size_t)write_block_size - 1u);
    if ((((size_t)sector_size % ate_size) != 0u) ||
        ((size_t)sector_size <
         (4u * ate_size + (size_t)MOS_NVS_DATA_CRC_SIZE))) {
        return MOS_NVS_ERR_ARG;
    }

    fs->ops = *ops;
    fs->sector_size = sector_size;
    fs->sector_count = sector_count;
    fs->write_block_size = write_block_size;
    fs->erase_value = erase_value;
    fs->ready = false;
    nvs_fs_reset(fs);

    /* 初始化只挂载；格式化由应用显式决定。 */
    st = mos_nvs_mount(fs);
    if (st != MOS_NVS_OK) {
        fs->ready = false;
        return MOS_NVS_ERR_MOUNT;
    }

    len = mos_nvs_read(fs, MOS_NVS_MAGIC_ID, &magic, sizeof(magic));
    if (len == (int32_t)sizeof(magic)) {
        if (magic == MOS_NVS_MAGIC_VALUE) {
            return MOS_NVS_OK;
        }
    } else if (len == MOS_NVS_ERR_NOT_FOUND) {
        wrc = mos_nvs_write(fs, MOS_NVS_MAGIC_ID, &magic, sizeof(magic));
        return (wrc < 0) ? (int)wrc : MOS_NVS_OK;
    }
    /* 魔数异常后保持未就绪，避免应用处置前继续读写存储。 */
    fs->ready = false;
    return MOS_NVS_ERR_MOUNT;
}

static bool nvs_geom_valid(const mos_nvs_t *fs)
{
    size_t ate_size;

    if ((fs->sector_count < 2u) || (fs->sector_size == 0u) ||
        (fs->write_block_size == 0u) ||
        (fs->write_block_size > MOS_NVS_BLOCK_SIZE) ||
        ((fs->write_block_size & (fs->write_block_size - 1u)) != 0u)) {
        return false;
    }
    ate_size = (sizeof(mos_nvs_ate_t) + (size_t)fs->write_block_size - 1u) &
               ~((size_t)fs->write_block_size - 1u);
    return (((size_t)fs->sector_size % ate_size) == 0u) &&
           ((size_t)fs->sector_size >=
            (4u * ate_size + (size_t)MOS_NVS_DATA_CRC_SIZE));
}

int mos_nvs_mount(mos_nvs_t *fs)
{
    int32_t rc;

    if ((fs == NULL) || !nvs_ops_ok(&fs->ops) || !nvs_geom_valid(fs)) {
        return MOS_NVS_ERR_ARG;
    }

    rc = nvs_startup(fs);
    if (rc) {
        return (int)rc;
    }

    fs->ready = true;
    return MOS_NVS_OK;
}

int mos_nvs_format(mos_nvs_t *fs)
{
    int st;
    int32_t wrc;
    uint32_t magic = MOS_NVS_MAGIC_VALUE;
    size_t total;

    if ((fs == NULL) || !nvs_ops_ok(&fs->ops) || !nvs_geom_valid(fs)) {
        return MOS_NVS_ERR_ARG;
    }

    fs->ready = false;
    total = (size_t)fs->sector_size * (size_t)fs->sector_count;
    st = fs->ops.erase_fn(0u, total, fs->ops.user);
    if (st != 0) {
        return MOS_NVS_ERR_IO;
    }

    nvs_fs_reset(fs);
    st = mos_nvs_mount(fs);
    if (st != MOS_NVS_OK) {
        return st;
    }

    wrc = mos_nvs_write(fs, MOS_NVS_MAGIC_ID, &magic, sizeof(magic));
    if (wrc < 0) {
        return (int)wrc;
    }
    return MOS_NVS_OK;
}

int mos_nvs_clear(mos_nvs_t *fs)
{
    int32_t rc;
    uint32_t addr;
    uint16_t i;

    if ((fs == NULL) || !fs->ready) {
        return MOS_NVS_ERR_NOT_READY;
    }

    /* 擦除开始即失效内存态，避免中途 I/O 失败后继续沿用过期指针。 */
    fs->ready = false;
    for (i = 0u; i < fs->sector_count; i++) {
        addr = (uint32_t)i << ADDR_SECT_SHIFT;
        rc = nvs_flash_erase_sector(fs, addr);
        if (rc) {
            return (int)rc;
        }
    }

    /* 清除后须重新 mos_nvs_mount。 */
    fs->ready = false;
    return MOS_NVS_OK;
}

int32_t mos_nvs_write(mos_nvs_t *fs, uint16_t id, const void *data, size_t len)
{
    int32_t rc, gc_count;
    size_t ate_size, data_size;
    mos_nvs_ate_t wlk_ate;
    uint32_t wlk_addr, rd_addr;
    uint16_t required_space = 0u; /* 删除写不占数据空间 */
    bool prev_found = false;

    if ((fs == NULL) || !fs->ready) {
        return nvs_err(MOS_NVS_ERR_NOT_READY);
    }
    if ((id == 0xFFFFu) || ((len > 0u) && (data == NULL)) ||
        (len > (size_t)(UINT16_MAX - MOS_NVS_DATA_CRC_SIZE))) {
        return nvs_err(MOS_NVS_ERR_ARG);
    }

    ate_size = nvs_al_size(fs, sizeof(mos_nvs_ate_t));
    data_size = nvs_al_size(fs, nvs_data_len_with_crc(len));

    /* 数据上限 = 扇区大小 - 4 ATE（数据/封区/gc_done/预留删除位）。
     * data_size 已含可选数据 CRC 并对齐到 write_block_size。 */
    if (data_size > (fs->sector_size - 4u * ate_size)) {
        return nvs_err(MOS_NVS_ERR_ARG);
    }

    /* 查找同 id 最新条目。 */
#if MOS_NVS_LOOKUP_CACHE
    wlk_addr = fs->lookup_cache[nvs_lookup_cache_pos(id)];
    if (wlk_addr == MOS_NVS_LOOKUP_CACHE_NO_ADDR) {
        goto no_cached_entry;
    }
#else
    wlk_addr = fs->ate_wra;
#endif
    rd_addr = wlk_addr;

    while (1) {
        rd_addr = wlk_addr;
        rc = nvs_prev_ate(fs, &wlk_addr, &wlk_ate);
        if (rc) {
            return rc;
        }
        if ((wlk_ate.id == id) && nvs_ate_valid(fs, rd_addr, &wlk_ate)) {
            prev_found = true;
            break;
        }
        if (wlk_addr == fs->ate_wra) {
            break;
        }
    }

#if MOS_NVS_LOOKUP_CACHE
no_cached_entry:
#endif
    if (prev_found) {
        rd_addr &= ADDR_SECT_MASK;
        rd_addr += wlk_ate.offset;

        if (len == 0u) {
            if (wlk_ate.len == 0u) {
                return 0; /* 已是删除态 */
            }
        } else if (len + MOS_NVS_DATA_CRC_SIZE == wlk_ate.len) {
            /* 与现存数据逐块比较（不含 CRC 段），相同则跳过写入。 */
            rc = nvs_flash_block_cmp(fs, rd_addr, data, len);
            if (rc <= 0) {
                return rc;
            }
        }
    } else {
        if (len == 0u) {
            return 0; /* 不存在的条目无需删除 */
        }
    }

    if (data_size) {
        /* data_size 已含 CRC 并对齐到 write_block_size。 */
        required_space = (uint16_t)(data_size + ate_size);
    }
    gc_count = 0;

    while (1) {
        if (gc_count == fs->sector_count) {
            /* 全扇区 GC 过仍不够：真满了。 */
            rc = nvs_err(MOS_NVS_ERR_FULL);
            goto end;
        }

        /* 禁止在扇区 offset=0 写 ATE，避免纯删除场景写穿上一扇区。 */
        if ((fs->ate_wra >= (fs->data_wra + required_space)) &&
            ((fs->ate_wra & ADDR_OFFS_MASK) != 0u)) {
            rc = nvs_flash_wrt_entry(fs, id, data, len);
            if (rc) {
                goto end;
            }
            break;
        }

        rc = nvs_sector_close(fs);
        if (rc) {
            goto end;
        }
        rc = nvs_gc(fs);
        if (rc) {
            goto end;
        }
        gc_count++;
    }

    rc = (int32_t)len;
end:
    return rc;
}

int32_t mos_nvs_delete(mos_nvs_t *fs, uint16_t id)
{
    return mos_nvs_write(fs, id, NULL, 0u);
}

int32_t mos_nvs_read_hist(mos_nvs_t *fs, uint16_t id, void *data, size_t len,
                      uint16_t cnt)
{
    int32_t rc;
    uint32_t wlk_addr, rd_addr;
    uint32_t cnt_his;
    mos_nvs_ate_t wlk_ate;
    size_t ate_size;
#if MOS_NVS_DATA_CRC
    uint32_t read_data_crc, computed_data_crc;
#endif

    if ((fs == NULL) || !fs->ready) {
        return nvs_err(MOS_NVS_ERR_NOT_READY);
    }
    if ((id == 0xFFFFu) || ((len > 0u) && (data == NULL))) {
        return nvs_err(MOS_NVS_ERR_ARG);
    }

    ate_size = nvs_al_size(fs, sizeof(mos_nvs_ate_t));
    if (len > (fs->sector_size - 2u * ate_size)) {
        rc = nvs_err(MOS_NVS_ERR_ARG);
        goto out;
    }

    cnt_his = 0u;
#if MOS_NVS_LOOKUP_CACHE
    wlk_addr = fs->lookup_cache[nvs_lookup_cache_pos(id)];
    if (wlk_addr == MOS_NVS_LOOKUP_CACHE_NO_ADDR) {
        rc = nvs_err(MOS_NVS_ERR_NOT_FOUND);
        goto out;
    }
#else
    wlk_addr = fs->ate_wra;
#endif
    rd_addr = wlk_addr;

    while (cnt_his <= cnt) {
        rd_addr = wlk_addr;
        rc = nvs_prev_ate(fs, &wlk_addr, &wlk_ate);
        if (rc) {
            goto out;
        }
        if ((wlk_ate.id == id) && nvs_ate_valid(fs, rd_addr, &wlk_ate)) {
            cnt_his++;
        }
        if (wlk_addr == fs->ate_wra) {
            break;
        }
    }

    if (((wlk_addr == fs->ate_wra) && (wlk_ate.id != id)) ||
        (wlk_ate.len == 0u) || (cnt_his <= (uint32_t)cnt)) {
        rc = nvs_err(MOS_NVS_ERR_NOT_FOUND);
        goto out;
    }

#if MOS_NVS_DATA_CRC
    if (wlk_ate.len < MOS_NVS_DATA_CRC_SIZE) {
        rc = nvs_err(MOS_NVS_ERR_NOT_FOUND);
        goto out;
    }
#endif
    rd_addr &= ADDR_SECT_MASK;
    rd_addr += wlk_ate.offset;
    rc = nvs_flash_rd(fs, rd_addr, data,
                      MOS_NVS_MIN(len, wlk_ate.len - MOS_NVS_DATA_CRC_SIZE));
    if (rc) {
        goto out;
    }

#if MOS_NVS_DATA_CRC
    /* 完整读回时校验数据 CRC。 */
    if (len >= (wlk_ate.len - MOS_NVS_DATA_CRC_SIZE)) {
        rd_addr += wlk_ate.len - MOS_NVS_DATA_CRC_SIZE;
        rc = nvs_flash_rd(fs, rd_addr, &read_data_crc,
                          sizeof(read_data_crc));
        if (rc) {
            goto out;
        }
        computed_data_crc = mos_crc32_ieee(data, wlk_ate.len - MOS_NVS_DATA_CRC_SIZE);
        if (read_data_crc != computed_data_crc) {
            rc = nvs_err(MOS_NVS_ERR_CRC);
            goto out;
        }
    }
#endif
    rc = (int32_t)(wlk_ate.len - MOS_NVS_DATA_CRC_SIZE);

out:
    return rc;
}

int32_t mos_nvs_read_hist_len(mos_nvs_t *fs, uint16_t id, uint16_t cnt)
{
    int32_t rc;
    uint32_t wlk_addr;
    uint32_t cnt_his;
    mos_nvs_ate_t wlk_ate;

    if ((fs == NULL) || !fs->ready) {
        return nvs_err(MOS_NVS_ERR_NOT_READY);
    }
    if (id == 0xFFFFu) {
        return nvs_err(MOS_NVS_ERR_ARG);
    }

    cnt_his = 0u;
#if MOS_NVS_LOOKUP_CACHE
    wlk_addr = fs->lookup_cache[nvs_lookup_cache_pos(id)];
    if (wlk_addr == MOS_NVS_LOOKUP_CACHE_NO_ADDR) {
        rc = nvs_err(MOS_NVS_ERR_NOT_FOUND);
        goto out;
    }
#else
    wlk_addr = fs->ate_wra;
#endif

    while (cnt_his <= cnt) {
        uint32_t ate_addr = wlk_addr;

        rc = nvs_prev_ate(fs, &wlk_addr, &wlk_ate);
        if (rc) {
            goto out;
        }
        if ((wlk_ate.id == id) && nvs_ate_valid(fs, ate_addr, &wlk_ate)) {
            cnt_his++;
        }
        if (wlk_addr == fs->ate_wra) {
            break;
        }
    }

    if (((wlk_addr == fs->ate_wra) && (wlk_ate.id != id)) ||
        (wlk_ate.len == 0u) || (cnt_his <= (uint32_t)cnt)) {
        rc = nvs_err(MOS_NVS_ERR_NOT_FOUND);
        goto out;
    }

#if MOS_NVS_DATA_CRC
    if (wlk_ate.len < MOS_NVS_DATA_CRC_SIZE) {
        rc = nvs_err(MOS_NVS_ERR_NOT_FOUND);
        goto out;
    }
#endif
    rc = (int32_t)(wlk_ate.len - MOS_NVS_DATA_CRC_SIZE);

out:
    return rc;
}

int32_t mos_nvs_read(mos_nvs_t *fs, uint16_t id, void *data, size_t len)
{
    return mos_nvs_read_hist(fs, id, data, len, 0u);
}

int32_t mos_nvs_calc_free_space(mos_nvs_t *fs)
{
    int32_t rc;
    mos_nvs_ate_t step_ate, wlk_ate;
    uint32_t step_addr, wlk_addr;
    size_t ate_size, free_space;

    if ((fs == NULL) || !fs->ready) {
        return nvs_err(MOS_NVS_ERR_NOT_READY);
    }

    ate_size = nvs_al_size(fs, sizeof(mos_nvs_ate_t));
    /* 每扇区预留 close ATE + 删除 ATE；另留一整扇区作 GC 中转。 */
    free_space = ((size_t)fs->sector_count - 1u) *
                 (fs->sector_size - (2u * ate_size));
    step_addr = fs->ate_wra;

    while (1) {
        uint32_t step_prev_addr = step_addr;
        uint32_t wlk_prev_addr = fs->ate_wra;

        rc = nvs_prev_ate(fs, &step_addr, &step_ate);
        if (rc) {
            return rc;
        }

        if (nvs_ate_valid(fs, step_prev_addr, &step_ate)) {
            size_t used = 0u;
            wlk_addr = fs->ate_wra;
            while (1) {
                wlk_prev_addr = wlk_addr;
                rc = nvs_prev_ate(fs, &wlk_addr, &wlk_ate);
                if (rc) {
                    return rc;
                }
                if (((wlk_ate.id == step_ate.id) &&
                     nvs_ate_valid(fs, wlk_prev_addr, &wlk_ate)) ||
                    (wlk_addr == fs->ate_wra)) {
                    break;
                }
            }
            if (step_ate.len == 0u) {
                /* gc_done (id=0xFFFF) 始终占位；用户删除墓碑仅在仍是最新时占位。 */
                if ((step_ate.id == 0xFFFFu) || (wlk_prev_addr == step_prev_addr)) {
                    used = ate_size;
                }
            } else if (wlk_prev_addr == step_prev_addr) {
                /* 有效数据条目占 data + ATE。 */
                used = nvs_al_size(fs, step_ate.len) + ate_size;
            }
            free_space = (free_space > used) ? (free_space - used) : 0u;
        }

        if (step_addr == fs->ate_wra) {
            break;
        }
    }
    if (free_space > (size_t)INT32_MAX) {
        return INT32_MAX;
    }
    return (int32_t)free_space;
}

size_t mos_nvs_sector_max_data_size(mos_nvs_t *fs)
{
    size_t ate_size;
    size_t overhead;

    if ((fs == NULL) || !fs->ready || (fs->ate_wra <= fs->data_wra)) {
        return 0u;
    }
    ate_size = nvs_al_size(fs, sizeof(mos_nvs_ate_t));
    overhead = ate_size + (size_t)MOS_NVS_DATA_CRC_SIZE;
    if ((size_t)(fs->ate_wra - fs->data_wra) <= overhead) {
        return 0u;
    }
    return (size_t)(fs->ate_wra - fs->data_wra) - overhead;
}

int mos_nvs_sector_use_next(mos_nvs_t *fs)
{
    int32_t rc;

    if ((fs == NULL) || !fs->ready) {
        return MOS_NVS_ERR_NOT_READY;
    }
    rc = nvs_sector_close(fs);
    if (rc) {
        return (int)rc;
    }
    rc = nvs_gc(fs);
    return rc ? (int)rc : MOS_NVS_OK;
}

int32_t mos_nvs_init_param(mos_nvs_t *fs, uint16_t id, const void *default_data,
                       size_t default_len)
{
    int32_t rc;

    if ((fs == NULL) || (default_data == NULL)) {
        return nvs_err(MOS_NVS_ERR_ARG);
    }

    rc = mos_nvs_is_exist(fs, id);
    if (rc == 0) {
        rc = mos_nvs_write(fs, id, default_data, default_len);
        if (rc >= 0) {
            rc = 0;
        }
    }
    return rc;
}

int32_t mos_nvs_is_exist(mos_nvs_t *fs, uint16_t id)
{
    int32_t rc;
    uint32_t wlk_addr;
    mos_nvs_ate_t wlk_ate;

    if ((fs == NULL) || !fs->ready) {
        return nvs_err(MOS_NVS_ERR_NOT_READY);
    }

#if MOS_NVS_LOOKUP_CACHE
    wlk_addr = fs->lookup_cache[nvs_lookup_cache_pos(id)];
    if (wlk_addr == MOS_NVS_LOOKUP_CACHE_NO_ADDR) {
        rc = 0;
        goto out;
    }
#else
    wlk_addr = fs->ate_wra;
#endif

    while (1) {
        uint32_t ate_addr = wlk_addr;

        rc = nvs_prev_ate(fs, &wlk_addr, &wlk_ate);
        if (rc) {
            goto out;
        }
        /* 最新有效且带数据才算存在；删除墓碑 (len==0) 视为不存在。 */
        if ((wlk_ate.id == id) && nvs_ate_valid(fs, ate_addr, &wlk_ate)) {
            rc = (wlk_ate.len > MOS_NVS_DATA_CRC_SIZE) ? 1 : 0;
            goto out;
        }
        if (wlk_addr == fs->ate_wra) {
            break;
        }
    }
    rc = 0;

out:
    return rc;
}

#endif /* MOS_COMMON_ENABLE_NVS */
