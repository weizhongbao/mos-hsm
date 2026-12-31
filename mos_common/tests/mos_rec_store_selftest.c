/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_rec_store.h"
#include "mos_crc.h"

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

#define REGION_SIZE 512u

static uint8_t s_flash[REGION_SIZE];
static int s_io_fail;

static int fake_read(uint32_t offset, void *buf, uint16_t len, void *user)
{
    (void)user;
    if(s_io_fail)
    {
        return -1;
    }
    if((offset + len) > REGION_SIZE)
    {
        return -1;
    }
    memcpy(buf, &s_flash[offset], len);
    return 0;
}

static int fake_write(uint32_t offset, const void *buf, uint16_t len, void *user)
{
    (void)user;
    if(s_io_fail)
    {
        return -1;
    }
    if((offset + len) > REGION_SIZE)
    {
        return -1;
    }
    memcpy(&s_flash[offset], buf, len);
    return 0;
}

static int fake_erase(void *user)
{
    (void)user;
    if(s_io_fail)
    {
        return -1;
    }
    memset(s_flash, 0xFFu, sizeof(s_flash));
    return 0;
}

int main(void)
{
    mos_recorder_t rec;
    mos_recorder_t rec2;
    mos_record_t storage[8];
    mos_record_t storage2[8];
    mos_record_t item;
    mos_record_t out;
    mos_rec_store_ops_t ops;
    uint16_t i;

    CHECK(mos_recorder_init(&rec, storage, 8u));
    for(i = 0u; i < 3u; i++)
    {
        item.time_ms = 1000u + i;
        item.code = (uint16_t)(10u + i);
        item.source = 1u;
        item.arg0 = 0xA000u + i;
        item.arg1 = 0u;
        CHECK(mos_recorder_put(&rec, &item));
    }

    ops.read_fn = fake_read;
    ops.write_fn = fake_write;
    ops.erase_fn = fake_erase;
    ops.user = NULL;
    ops.region_size = REGION_SIZE;
    s_io_fail = 0;
    memset(s_flash, 0, sizeof(s_flash));

    CHECK(mos_rec_store_save(&rec, &ops) == MOS_REC_STORE_OK);

    CHECK(mos_recorder_init(&rec2, storage2, 8u));
    CHECK(mos_rec_store_load(&rec2, &ops) == MOS_REC_STORE_OK);
    CHECK(rec2.count == 3u);
    CHECK(mos_recorder_read(&rec2, 0u, &out));
    CHECK(out.code == 10u && out.arg0 == 0xA000u);
    CHECK(mos_recorder_read(&rec2, 2u, &out));
    CHECK(out.code == 12u);

    /* CRC 破坏 */
    s_flash[sizeof(mos_rec_store_hdr_t) + 3u * sizeof(mos_record_t)] ^= 0xFFu;
    CHECK(mos_rec_store_load(&rec2, &ops) == MOS_REC_STORE_ERR_CRC);
    CHECK(rec2.count == 3u); /* 失败不改动 */

    /* 空记录 */
    mos_recorder_clear(&rec);
    CHECK(mos_rec_store_save(&rec, &ops) == MOS_REC_STORE_OK);
    CHECK(mos_rec_store_load(&rec2, &ops) == MOS_REC_STORE_OK);
    CHECK(rec2.count == 0u);

    /* 空间不足 */
    ops.region_size = 8u;
    CHECK(mos_recorder_put(&rec, &item));
    CHECK(mos_rec_store_save(&rec, &ops) == MOS_REC_STORE_ERR_SPACE);

    CHECK(mos_rec_store_bytes_needed(0u) ==
          (uint32_t)(sizeof(mos_rec_store_hdr_t) + sizeof(uint32_t)));

    printf("PASS mos_rec_store_selftest\n");
    return 0;
}
