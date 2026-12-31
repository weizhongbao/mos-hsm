/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_frb.h"
#include "mos_crc.h"

#include <stdio.h>
#include <string.h>

#define SECTOR_SIZE  256u
#define SECTOR_COUNT 4u
#define DATA_SIZE    8u
#define MEM_SIZE     (SECTOR_SIZE * SECTOR_COUNT)

static uint8_t g_mem[MEM_SIZE];
static uint32_t g_fail_read_offset;
static uint8_t g_fail_full_read;
static uint8_t g_fail_write;
static uint32_t g_header_read_offset;
static uint32_t g_header_read_calls;
static uint32_t g_header_read_fail_at;

#define CHECK(cond)                                                            \
    do                                                                         \
    {                                                                          \
        if(!(cond))                                                            \
        {                                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            return 1;                                                          \
        }                                                                      \
    } while(0)

static int ram_read(uint32_t offset, void *buf, size_t len, void *user)
{
    (void)user;
    if((offset + len) > MEM_SIZE) { return -1; }
    if((offset == g_header_read_offset) &&
       (len == sizeof(mos_frb_record_hdr_t)))
    {
        ++g_header_read_calls;
        if(g_header_read_fail_at == g_header_read_calls)
        {
            g_header_read_fail_at = 0u;
            return -1;
        }
    }
    if((g_fail_full_read != 0u) && (offset == g_fail_read_offset) &&
       (len > sizeof(mos_frb_record_hdr_t)))
    {
        g_fail_full_read = 0u;
        return -1;
    }
    memcpy(buf, &g_mem[offset], len);
    return 0;
}

/* NOR-style: AND with existing bytes (1→0 only). */
static int ram_write(uint32_t offset, const void *buf, size_t len, void *user)
{
    const uint8_t *src = (const uint8_t *)buf;
    size_t i;
    (void)user;
    if((offset + len) > MEM_SIZE) { return -1; }
    if(g_fail_write != 0u)
    {
        --g_fail_write;
        return -1;
    }
    for(i = 0; i < len; i++)
    {
        g_mem[offset + i] = (uint8_t)(g_mem[offset + i] & src[i]);
    }
    return 0;
}

static int ram_erase(uint32_t offset, size_t len, void *user)
{
    (void)user;
    if((offset + len) > MEM_SIZE) { return -1; }
    memset(&g_mem[offset], 0xFF, len);
    return 0;
}

static const mos_frb_ops_t g_ops = {ram_read, ram_write, ram_erase, NULL};

static void fill_payload(uint8_t *dst, uint8_t seed)
{
    size_t i;
    for(i = 0; i < DATA_SIZE; i++)
    {
        dst[i] = (uint8_t)(seed + (uint8_t)i);
    }
}

static void update_record_crc(uint32_t record_off)
{
    uint16_t crc;
    crc = mos_crc16_modbus_update(
        MOS_CRC16_MODBUS_INIT, &g_mem[record_off],
        offsetof(mos_frb_record_hdr_t, flags));
    crc = mos_crc16_modbus_update(
        crc, &g_mem[record_off + offsetof(mos_frb_record_hdr_t, flags) + 1u],
        sizeof(mos_frb_record_hdr_t) + DATA_SIZE -
            offsetof(mos_frb_record_hdr_t, flags) - 1u);
    memcpy(&g_mem[record_off + sizeof(mos_frb_record_hdr_t) + DATA_SIZE],
           &crc, sizeof(crc));
}

static int recycle_case(uint8_t branch)
{
    mos_frb_t frb;
    uint8_t payload[DATA_SIZE];

    memset(g_mem, 0xFF, sizeof(g_mem));
    if(mos_frb_init(&frb, &g_ops, (uint16_t)SECTOR_SIZE,
                    (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) != MOS_FRB_OK ||
       mos_frb_format(&frb) != MOS_FRB_OK)
    {
        return 1;
    }
    fill_payload(payload, 1u);
    if(mos_frb_write(&frb, payload, 1u) != MOS_FRB_OK) { return 1; }
    frb.write_sector = 0u;
    frb.write_offset = 0u;
    frb.write_seq = 2u;
    frb.oldest_seq = 1u;
    frb.oldest_sector = (branch == 2u || branch == 7u) ? 1u : 0u;
    frb.oldest_offset = 0u;
    frb.valid_count = (branch == 1u || branch == 5u) ? 0u : 1u;
    if(branch >= 5u) { g_fail_write = 1u; }
    if(branch == 4u) { frb.write_seq = 12u; }
    fill_payload(payload, 2u);
    if(branch >= 5u)
    {
        return (mos_frb_write(&frb, payload, 2u) == MOS_FRB_ERR_IO &&
                g_fail_write == 0u) ? 0 : 1;
    }
    if(mos_frb_write(&frb, payload, 2u) != MOS_FRB_OK) { return 1; }
    if(branch == 3u)
    {
        return (frb.oldest_seq == 2u && frb.valid_count == 1u) ? 0 : 1;
    }
    if(branch == 4u)
    {
        return (frb.oldest_seq == 11u && frb.valid_count == 2u) ? 0 : 1;
    }
    return 0;
}

static int walk_check(const mos_frb_record_info_t *info, const void *data,
                      void *arg)
{
    uint32_t *count = (uint32_t *)arg;

    if(info == NULL || data == NULL) { return -1; }
    (*count)++;
    return 0;
}

int main(void)
{
    mos_frb_t frb;
    uint8_t payload[DATA_SIZE];
    uint8_t out[DATA_SIZE];
    uint32_t ts = 0u;
    uint32_t seq;
    uint32_t cap;
    uint32_t i;
    bool marked;
    uint32_t found[16];
    int32_t n;
    uint32_t oldest_before;
    uint32_t latest_before;
    uint32_t walked;

    memset(g_mem, 0xA5, sizeof(g_mem));

    CHECK(mos_frb_init(&frb, &g_ops, (uint16_t)SECTOR_SIZE,
                       (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
          MOS_FRB_OK);
    CHECK(frb.initialized);
    CHECK(mos_frb_format(&frb) == MOS_FRB_OK);
    CHECK(mos_frb_is_empty(&frb));
    CHECK(mos_frb_count(&frb) == 0u);
    cap = mos_frb_capacity(&frb);
    CHECK(cap > 0u);

    for(i = 0u; i < 5u; i++)
    {
        fill_payload(payload, (uint8_t)(0x10u + i));
        CHECK(mos_frb_write(&frb, payload, 1000u + i) == MOS_FRB_OK);
    }
    CHECK(mos_frb_count(&frb) == 5u);
    CHECK(mos_frb_get_oldest_seq(&frb) == 1u);
    CHECK(mos_frb_get_latest_seq(&frb) == 5u);

    memset(out, 0, sizeof(out));
    CHECK(mos_frb_read_by_seq(&frb, 3u, out, &ts) == MOS_FRB_OK);
    fill_payload(payload, 0x12u);
    CHECK(memcmp(out, payload, DATA_SIZE) == 0);
    CHECK(ts == 1002u);
    {
        mos_frb_record_info_t info;
        CHECK(mos_frb_get_record_info(&frb, 3u, &info) == MOS_FRB_OK);
        CHECK(info.seq == 3u && info.timestamp == 1002u);
    }
    walked = 0u;
    CHECK(mos_frb_walk(&frb, walk_check, &walked, true) == 5);
    CHECK(walked == 5u);

    memset(out, 0, sizeof(out));
    CHECK(mos_frb_read_by_index(&frb, 0, out, &ts) == MOS_FRB_OK);
    fill_payload(payload, 0x10u);
    CHECK(memcmp(out, payload, DATA_SIZE) == 0);
    CHECK(ts == 1000u);

    memset(out, 0, sizeof(out));
    CHECK(mos_frb_read_by_index(&frb, -1, out, &ts) == MOS_FRB_OK);
    fill_payload(payload, 0x14u);
    CHECK(memcmp(out, payload, DATA_SIZE) == 0);
    CHECK(ts == 1004u);

    memset(out, 0, sizeof(out));
    CHECK(mos_frb_read_latest(&frb, out, &ts) == MOS_FRB_OK);
    CHECK(ts == 1004u);
    CHECK(mos_frb_read_oldest(&frb, out, &ts) == MOS_FRB_OK);
    CHECK(ts == 1000u);

    /* 标记只清除 flags 位，不应影响记录 CRC 或负载。 */
    CHECK(mos_frb_verify(&frb) == MOS_FRB_OK);

    seq = 2u;
    CHECK(mos_frb_mark(&frb, seq, MOS_FRB_MARK_UPLOADED) == MOS_FRB_OK);
    CHECK(mos_frb_mark(&frb, seq, MOS_FRB_MARK_UPLOADED) == MOS_FRB_OK);
    CHECK(mos_frb_is_marked(&frb, seq, MOS_FRB_MARK_UPLOADED, &marked) ==
          MOS_FRB_OK);
    CHECK(marked);
    CHECK(mos_frb_is_marked(&frb, 1u, MOS_FRB_MARK_UPLOADED, &marked) ==
          MOS_FRB_OK);
    CHECK(!marked);
    fill_payload(payload, 0x11u);
    CHECK(mos_frb_read_by_seq(&frb, seq, out, &ts) == MOS_FRB_OK);
    CHECK(memcmp(out, payload, DATA_SIZE) == 0);

    n = mos_frb_find_by_mark(&frb, MOS_FRB_MARK_UPLOADED, true, found,
                             (uint16_t)(sizeof(found) / sizeof(found[0])));
    CHECK(n == 4);
    CHECK(mos_frb_count_unmarked(&frb, MOS_FRB_MARK_UPLOADED) == 4u);

    /* Wrap: write past capacity so oldest advances. */
    oldest_before = mos_frb_get_oldest_seq(&frb);
    latest_before = mos_frb_get_latest_seq(&frb);
    for(i = 0u; i < cap + 2u; i++)
    {
        fill_payload(payload, (uint8_t)(0x40u + (i & 0x1Fu)));
        CHECK(mos_frb_write(&frb, payload, 2000u + i) == MOS_FRB_OK);
    }
    CHECK(mos_frb_get_oldest_seq(&frb) > oldest_before);
    CHECK(mos_frb_get_latest_seq(&frb) > latest_before);
    CHECK(mos_frb_count(&frb) <= cap);
    CHECK(mos_frb_read_by_seq(&frb, oldest_before, out, &ts) ==
          MOS_FRB_ERR_NOT_FOUND);
    CHECK(mos_frb_verify(&frb) == MOS_FRB_OK);

    /* Remount: fresh object, same flash image — scan recovers seq. */
    {
        mos_frb_t frb2;
        uint32_t old_seq = mos_frb_get_oldest_seq(&frb);
        uint32_t new_seq = mos_frb_get_latest_seq(&frb);
        uint32_t cnt = mos_frb_count(&frb);

        CHECK(mos_frb_init(&frb2, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(mos_frb_get_oldest_seq(&frb2) == old_seq);
        CHECK(mos_frb_get_latest_seq(&frb2) == new_seq);
        CHECK(mos_frb_count(&frb2) == cnt);
        CHECK(mos_frb_verify(&frb2) == MOS_FRB_OK);
        CHECK(mos_frb_read_latest(&frb2, out, &ts) == MOS_FRB_OK);
    }

    /* 非空尾槽是掉电遗留，必须占用一个序号。 */
    {
        mos_frb_t frb2;
        uint32_t torn_seq = UINT32_C(0xFFFFFF01);
        uint32_t slot_off;
        memset(g_mem, 0xFF, sizeof(g_mem));
        CHECK(mos_frb_init(&frb2, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(mos_frb_format(&frb2) == MOS_FRB_OK);
        fill_payload(payload, 0x21u);
        CHECK(mos_frb_write(&frb2, payload, 3000u) == MOS_FRB_OK);
        slot_off = (uint32_t)sizeof(mos_frb_sector_hdr_t) + frb2.record_size;
        memcpy(&g_mem[slot_off], &torn_seq, sizeof(torn_seq));
        memset(&g_mem[slot_off + offsetof(mos_frb_record_hdr_t, flags)],
               0xFF, frb2.record_size - offsetof(mos_frb_record_hdr_t, flags));
        g_mem[slot_off + sizeof(mos_frb_record_hdr_t) + DATA_SIZE] = 0u;
        g_mem[slot_off + sizeof(mos_frb_record_hdr_t) + DATA_SIZE + 1u] = 0u;
        CHECK(mos_frb_init(&frb, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(mos_frb_get_latest_seq(&frb) < UINT32_C(0xFFFFFF00));
        fill_payload(payload, 0x22u);
        CHECK(mos_frb_write(&frb, payload, 3001u) == MOS_FRB_OK);
        CHECK(mos_frb_read_latest(&frb, out, &ts) == MOS_FRB_OK);
        CHECK(memcmp(out, payload, DATA_SIZE) == 0);
    }

    /* 跨扇区 slot 0 半写入仅在 slot 1 空白时占用序号。 */
    {
        mos_frb_t scanned;
        uint32_t i;
        uint32_t slot0;
        uint32_t torn_seq = UINT32_C(0xFFFFFF01);
        memset(g_mem, 0xFF, sizeof(g_mem));
        CHECK(mos_frb_init(&frb, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(mos_frb_format(&frb) == MOS_FRB_OK);
        for(i = 0u; i < frb.records_per_sector; ++i)
        {
            fill_payload(payload, (uint8_t)i);
            CHECK(mos_frb_write(&frb, payload, i) == MOS_FRB_OK);
        }
        slot0 = SECTOR_SIZE + sizeof(mos_frb_sector_hdr_t);
        memcpy(&g_mem[slot0], &torn_seq, sizeof(torn_seq));
        memset(&g_mem[slot0 + sizeof(mos_frb_record_hdr_t) + DATA_SIZE], 0,
               sizeof(uint16_t));
        CHECK(mos_frb_init(&scanned, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(mos_frb_get_latest_seq(&scanned) ==
              frb.records_per_sector + 1u);
        CHECK(scanned.write_sector == 1u && scanned.write_offset == 1u);
    }

    /* 单槽扇区的跨扇区半写入同样推进写指针。 */
    {
        mos_frb_t scanned;
        uint32_t slot0 = 32u + sizeof(mos_frb_sector_hdr_t);
        uint32_t torn_seq = UINT32_C(0xFFFFFF01);
        memset(g_mem, 0xFF, sizeof(g_mem));
        CHECK(mos_frb_init(&frb, &g_ops, 32u, 2u, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(frb.records_per_sector == 1u);
        CHECK(mos_frb_format(&frb) == MOS_FRB_OK);
        fill_payload(payload, 1u);
        CHECK(mos_frb_write(&frb, payload, 1u) == MOS_FRB_OK);
        memcpy(&g_mem[slot0], &torn_seq, sizeof(torn_seq));
        memset(&g_mem[slot0 + sizeof(mos_frb_record_hdr_t) + DATA_SIZE], 0,
               sizeof(uint16_t));
        CHECK(mos_frb_init(&scanned, &g_ops, 32u, 2u,
                           (uint16_t)DATA_SIZE) == MOS_FRB_OK);
        CHECK(mos_frb_get_latest_seq(&scanned) == 2u);
        CHECK(scanned.write_sector == 0u && scanned.write_offset == 0u);
    }

    /* slot 1 非空时，不把 next-sector slot 0 当作半写尾部。 */
    {
        mos_frb_t scanned;
        uint32_t i;
        uint32_t slot0;
        uint32_t slot1;
        uint32_t torn_seq = UINT32_C(0xFFFFFF01);
        mos_frb_record_hdr_t hdr;
        memset(g_mem, 0xFF, sizeof(g_mem));
        CHECK(mos_frb_init(&frb, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(mos_frb_format(&frb) == MOS_FRB_OK);
        for(i = 0u; i < frb.records_per_sector + 2u; ++i)
        {
            fill_payload(payload, (uint8_t)i);
            CHECK(mos_frb_write(&frb, payload, i) == MOS_FRB_OK);
        }
        slot0 = SECTOR_SIZE + sizeof(mos_frb_sector_hdr_t);
        slot1 = slot0 + frb.record_size;
        memcpy(&g_mem[slot0], &torn_seq, sizeof(torn_seq));
        memset(&g_mem[slot0 + sizeof(mos_frb_record_hdr_t) + DATA_SIZE], 0,
               sizeof(uint16_t));
        memcpy(&hdr, &g_mem[slot1], sizeof(hdr));
        hdr.seq = 5u;
        memcpy(&g_mem[slot1], &hdr, sizeof(hdr));
        update_record_crc(slot1);
        CHECK(mos_frb_init(&scanned, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(scanned.write_seq == frb.records_per_sector + 1u);
        CHECK(scanned.write_sector == 1u && scanned.write_offset == 0u);
    }

    /* 扫描槽数据遇到 IO 错误时必须中止挂载并返回 MOS_FRB_ERR_IO。 */
    {
        mos_frb_t scanned;
        memset(g_mem, 0xFF, sizeof(g_mem));
        CHECK(mos_frb_init(&frb, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(mos_frb_format(&frb) == MOS_FRB_OK);
        fill_payload(payload, 0x61u);
        CHECK(mos_frb_write(&frb, payload, 1u) == MOS_FRB_OK);
        g_fail_read_offset = sizeof(mos_frb_sector_hdr_t);
        g_fail_full_read = 1u;
        CHECK(mos_frb_init(&scanned, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_ERR_IO);
        CHECK(g_fail_full_read == 0u);
        CHECK(!scanned.initialized);
    }

    /* 有效候选槽不应被识别为半写记录。 */
    {
        mos_frb_t scanned;
        mos_frb_record_hdr_t hdr;
        uint32_t i;
        uint32_t candidate;
        memset(g_mem, 0xFF, sizeof(g_mem));
        CHECK(mos_frb_init(&frb, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(mos_frb_format(&frb) == MOS_FRB_OK);
        for(i = 0u; i < frb.records_per_sector + 3u; ++i)
        {
            fill_payload(payload, (uint8_t)i);
            CHECK(mos_frb_write(&frb, payload, i) == MOS_FRB_OK);
        }
        candidate = SECTOR_SIZE + sizeof(mos_frb_sector_hdr_t) +
                    2u * frb.record_size;
        memcpy(&hdr, &g_mem[candidate], sizeof(hdr));
        hdr.seq = 1u;
        memcpy(&g_mem[candidate], &hdr, sizeof(hdr));
        update_record_crc(candidate);
        CHECK(mos_frb_init(&scanned, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(scanned.write_seq == frb.records_per_sector + 3u);
    }

    /* 候选槽头读取失败必须中止挂载并返回 MOS_FRB_ERR_IO。 */
    {
        mos_frb_t scanned;
        uint32_t candidate = sizeof(mos_frb_sector_hdr_t) + frb.record_size;
        memset(g_mem, 0xFF, sizeof(g_mem));
        CHECK(mos_frb_init(&frb, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(mos_frb_format(&frb) == MOS_FRB_OK);
        fill_payload(payload, 0x62u);
        CHECK(mos_frb_write(&frb, payload, 1u) == MOS_FRB_OK);
        g_header_read_offset = candidate;
        g_header_read_calls = 0u;
        g_header_read_fail_at = 2u;
        CHECK(mos_frb_init(&scanned, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_ERR_IO);
        CHECK(g_header_read_fail_at == 0u);
        CHECK(!scanned.initialized);
    }

    /* slot 1 头读取失败时必须中止挂载并返回 MOS_FRB_ERR_IO。 */
    {
        mos_frb_t scanned;
        uint32_t i;
        uint32_t slot0;
        uint32_t slot1;
        uint32_t torn_seq = UINT32_C(0xFFFFFF01);
        memset(g_mem, 0xFF, sizeof(g_mem));
        CHECK(mos_frb_init(&frb, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(mos_frb_format(&frb) == MOS_FRB_OK);
        for(i = 0u; i < frb.records_per_sector; ++i)
        {
            fill_payload(payload, (uint8_t)i);
            CHECK(mos_frb_write(&frb, payload, i) == MOS_FRB_OK);
        }
        slot0 = SECTOR_SIZE + sizeof(mos_frb_sector_hdr_t);
        slot1 = slot0 + frb.record_size;
        memcpy(&g_mem[slot0], &torn_seq, sizeof(torn_seq));
        memset(&g_mem[slot0 + sizeof(mos_frb_record_hdr_t) + DATA_SIZE], 0,
               sizeof(uint16_t));
        g_header_read_offset = slot1;
        g_header_read_calls = 0u;
        g_header_read_fail_at = 2u;
        CHECK(mos_frb_init(&scanned, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_ERR_IO);
        CHECK(g_header_read_fail_at == 0u);
        CHECK(!scanned.initialized);
    }

    CHECK(recycle_case(1u) == 0);
    CHECK(recycle_case(2u) == 0);
    CHECK(recycle_case(3u) == 0);
    CHECK(recycle_case(4u) == 0);
    CHECK(recycle_case(5u) == 0);
    CHECK(recycle_case(6u) == 0);
    CHECK(recycle_case(7u) == 0);

    /* CRC 有效但序号不符时，不得返回映射到的记录。 */
    {
        mos_frb_record_hdr_t hdr;
        uint32_t record_off = (uint32_t)sizeof(mos_frb_sector_hdr_t);
        memset(g_mem, 0xFF, sizeof(g_mem));
        CHECK(mos_frb_init(&frb, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, (uint16_t)DATA_SIZE) ==
              MOS_FRB_OK);
        CHECK(mos_frb_format(&frb) == MOS_FRB_OK);
        fill_payload(payload, 0x31u);
        CHECK(mos_frb_write(&frb, payload, 4000u) == MOS_FRB_OK);
        CHECK(mos_frb_get_record_info(&frb, 0u,
                                      &(mos_frb_record_info_t){0}) ==
              MOS_FRB_ERR_NOT_FOUND);
        g_fail_read_offset = record_off;
        g_fail_full_read = 1u;
        CHECK(mos_frb_read_by_seq(&frb, 1u, out, &ts) == MOS_FRB_ERR_IO);
        g_header_read_offset = record_off;
        g_header_read_calls = 0u;
        g_header_read_fail_at = 1u;
        CHECK(mos_frb_get_record_info(&frb, 1u,
                                      &(mos_frb_record_info_t){0}) ==
              MOS_FRB_ERR_IO);
        memcpy(&hdr, &g_mem[record_off], sizeof(hdr));
        ++hdr.seq;
        memcpy(&g_mem[record_off], &hdr, sizeof(hdr));
        update_record_crc(record_off);
        CHECK(mos_frb_read_by_seq(&frb, 1u, out, &ts) == MOS_FRB_ERR_NOT_FOUND);
        CHECK(mos_frb_get_record_info(&frb, 1u, &(mos_frb_record_info_t){0}) ==
              MOS_FRB_ERR_NOT_FOUND);
        CHECK(mos_frb_mark(&frb, 1u, MOS_FRB_MARK_UPLOADED) ==
              MOS_FRB_ERR_NOT_FOUND);
        CHECK(mos_frb_find_by_mark(&frb, MOS_FRB_MARK_UPLOADED, true, found,
                                   (uint16_t)(sizeof(found) /
                                              sizeof(found[0]))) == 0);
        CHECK(mos_frb_count_unmarked(&frb, MOS_FRB_MARK_UPLOADED) == 0u);
        walked = 0u;
        CHECK(mos_frb_walk(&frb, walk_check, &walked, true) == 0);
        CHECK(walked == 0u);
        CHECK(mos_frb_verify(&frb) == MOS_FRB_ERR_CRC);
    }

    CHECK(mos_frb_init(&frb, &g_ops, 7u, (uint16_t)SECTOR_COUNT,
                       (uint16_t)DATA_SIZE) == MOS_FRB_ERR_ARG);

    printf("PASS mos_frb_selftest\n");
    return 0;
}
