/* SPDX-License-Identifier: MIT */
#include "mos_nvs.h"

#include <stdio.h>
#include <string.h>

#define SECTOR_SIZE  256u
#define SECTOR_COUNT 2u
#define MEM_SIZE     (SECTOR_SIZE * SECTOR_COUNT)

static uint8_t g_mem[MEM_SIZE];
static uint8_t g_fail_next_read;
static uint32_t g_read_calls;
static uint32_t g_fail_read_call;
static uint32_t g_magic_read_call_seen;
static uint8_t g_fail_write_offset_enabled;
static uint32_t g_fail_write_offset;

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
    ++g_read_calls;
    if(offset == 0u && len == sizeof(uint32_t))
    {
        g_magic_read_call_seen = g_read_calls;
    }
    if(g_fail_read_call != 0u && g_read_calls == g_fail_read_call)
    {
        g_fail_read_call = 0u;
        return -1;
    }
    if(g_fail_next_read != 0u)
    {
        --g_fail_next_read;
        return -1;
    }
    memcpy(buf, &g_mem[offset], len);
    return 0;
}

static int ram_write(uint32_t offset, const void *buf, size_t len, void *user)
{
    (void)user;
    if((offset + len) > MEM_SIZE) { return -1; }
    if(g_fail_write_offset_enabled != 0u && offset == g_fail_write_offset)
    {
        g_fail_write_offset_enabled = 0u;
        return -1;
    }
    memcpy(&g_mem[offset], buf, len);
    return 0;
}

static int ram_erase(uint32_t offset, size_t len, void *user)
{
    (void)user;
    if((offset + len) > MEM_SIZE) { return -1; }
    memset(&g_mem[offset], 0xFF, len);
    return 0;
}

static const mos_nvs_ops_t g_ops = {
    ram_read,
    ram_write,
    ram_erase,
    NULL
};

int main(void)
{
    mos_nvs_t fs;
    uint8_t buf[128];
    int32_t n;
    int i;
    uint8_t blob[100];
    uint8_t defv = 0x5Au;

    memset(g_mem, 0xFF, sizeof(g_mem));

    CHECK(mos_nvs_init(&fs, &g_ops, (uint16_t)SECTOR_SIZE, (uint16_t)SECTOR_COUNT,
                       1u, 0xFFu) == MOS_NVS_OK);
    CHECK(fs.ready);
    {
        uint32_t magic = 0u;
        CHECK(mos_nvs_read(&fs, MOS_NVS_MAGIC_ID, &magic, sizeof(magic)) ==
              (int32_t)sizeof(magic));
        CHECK(magic == MOS_NVS_MAGIC_VALUE);
    }
    {
        mos_nvs_t probe_fs;
        mos_nvs_t failed_fs;
        uint8_t before[MEM_SIZE];
        uint32_t fail_call;
        memset(&probe_fs, 0, sizeof(probe_fs));
        g_read_calls = 0u;
        g_magic_read_call_seen = 0u;
        CHECK(mos_nvs_init(&probe_fs, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) == MOS_NVS_OK);
        fail_call = g_magic_read_call_seen;
        CHECK(fail_call != 0u);
        memcpy(before, g_mem, sizeof(before));
        memset(&failed_fs, 0, sizeof(failed_fs));
        g_read_calls = 0u;
        g_fail_read_call = fail_call;
        CHECK(mos_nvs_init(&failed_fs, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) ==
              MOS_NVS_ERR_MOUNT);
        CHECK(!failed_fs.ready);
        CHECK(g_fail_read_call == 0u);
        CHECK(memcmp(before, g_mem, sizeof(before)) == 0);
        CHECK(mos_nvs_format(&failed_fs) == MOS_NVS_OK);
        CHECK(failed_fs.ready);
        CHECK(mos_nvs_init(&fs, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) == MOS_NVS_OK);
    }
    {
        mos_nvs_t bad_fs;
        uint8_t before[MEM_SIZE];
        uint32_t magic = MOS_NVS_MAGIC_VALUE ^ 1u;
        CHECK(mos_nvs_write(&fs, MOS_NVS_MAGIC_ID, &magic, sizeof(magic)) ==
              (int32_t)sizeof(magic));
        memcpy(before, g_mem, sizeof(before));
        memset(&bad_fs, 0, sizeof(bad_fs));
        CHECK(mos_nvs_init(&bad_fs, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) ==
              MOS_NVS_ERR_MOUNT);
        CHECK(!bad_fs.ready);
        CHECK(memcmp(before, g_mem, sizeof(before)) == 0);
        CHECK(mos_nvs_format(&bad_fs) == MOS_NVS_OK);
        CHECK(bad_fs.ready);
        CHECK(mos_nvs_init(&fs, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) == MOS_NVS_OK);
    }

    n = mos_nvs_write(&fs, 1u, "hi", 2u);
    CHECK(n == 2);
    memset(buf, 0, sizeof(buf));
    n = mos_nvs_read(&fs, 1u, buf, sizeof(buf));
    CHECK(n == 2);
    CHECK(memcmp(buf, "hi", 2u) == 0);

    n = mos_nvs_write(&fs, 1u, "hello", 5u);
    CHECK(n == 5);
    n = mos_nvs_read(&fs, 1u, buf, sizeof(buf));
    CHECK(n == 5);
    CHECK(memcmp(buf, "hello", 5u) == 0);

    /* same data → skip write, return 0 */
    n = mos_nvs_write(&fs, 1u, "hello", 5u);
    CHECK(n == 0);

    CHECK(mos_nvs_is_exist(&fs, 1u) == 1);
    CHECK(mos_nvs_is_exist(&fs, 9u) == 0);

    n = mos_nvs_delete(&fs, 1u);
    CHECK(n == 0);
    CHECK(mos_nvs_read(&fs, 1u, buf, sizeof(buf)) == MOS_NVS_ERR_NOT_FOUND);
    CHECK(mos_nvs_is_exist(&fs, 1u) == 0);

    n = mos_nvs_init_param(&fs, 2u, &defv, 1u);
    CHECK(n == 0);
    n = mos_nvs_init_param(&fs, 2u, &defv, 1u);
    CHECK(n == 1);
    n = mos_nvs_read(&fs, 2u, buf, 1u);
    CHECK(n == 1 && buf[0] == 0x5Au);

    /* remount with fresh fs object, same mem */
    {
        mos_nvs_t fs2;
        memset(&fs2, 0, sizeof(fs2));
        fs2.ops = g_ops;
        fs2.sector_size = (uint16_t)SECTOR_SIZE;
        fs2.sector_count = (uint16_t)SECTOR_COUNT;
        fs2.write_block_size = 1u;
        fs2.erase_value = 0xFFu;
        CHECK(mos_nvs_mount(&fs2) == MOS_NVS_OK);
        n = mos_nvs_read(&fs2, 2u, buf, 1u);
        CHECK(n == 1 && buf[0] == 0x5Au);
    }

    /* force GC: many small entries */
    for(i = 0; i < 40; i++)
    {
        uint8_t b = (uint8_t)i;
        n = mos_nvs_write(&fs, 10u, &b, 1u);
        CHECK(n == 1);
    }
    n = mos_nvs_read(&fs, 10u, buf, 1u);
    CHECK(n == 1 && buf[0] == 39u);

    /* large blob ~100B */
    for(i = 0; i < 100; i++) { blob[i] = (uint8_t)(i ^ 0xA5); }
    n = mos_nvs_write(&fs, 20u, blob, sizeof(blob));
    CHECK(n == 100);
    memset(buf, 0, sizeof(buf));
    n = mos_nvs_read(&fs, 20u, buf, sizeof(blob));
    CHECK(n == 100);
    CHECK(memcmp(buf, blob, 100u) == 0);

    CHECK(mos_nvs_calc_free_space(&fs) >= 0);

    /* 已有记录的重复 init 必须挂载而不是擦除用户数据。 */
    {
        mos_nvs_t fs3;
        memset(&fs3, 0, sizeof(fs3));
        CHECK(mos_nvs_init(&fs3, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) == MOS_NVS_OK);
        CHECK(mos_nvs_read(&fs3, 20u, buf, sizeof(blob)) == 100);
        CHECK(memcmp(buf, blob, sizeof(blob)) == 0);
    }

    /* mount/read 失败不得触发 format 或任何 Flash 写擦。 */
    {
        mos_nvs_t failed_fs;
        uint8_t before[MEM_SIZE];
        memcpy(before, g_mem, sizeof(before));
        memset(&failed_fs, 0, sizeof(failed_fs));
        g_fail_next_read = 1u;
        CHECK(mos_nvs_init(&failed_fs, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) ==
              MOS_NVS_ERR_MOUNT);
        CHECK(!failed_fs.ready);
        CHECK(memcmp(before, g_mem, sizeof(before)) == 0);
        CHECK(mos_nvs_format(&failed_fs) == MOS_NVS_OK);
        CHECK(failed_fs.ready);
    }

    /* 第二扇区开放时应正常越过已关闭的第一扇区。 */
    {
        mos_nvs_t open_fs;
        memset(g_mem, 0xFF, sizeof(g_mem));
        g_mem[SECTOR_SIZE - 1u] = 0u;
        memset(&open_fs, 0, sizeof(open_fs));
        CHECK(mos_nvs_init(&open_fs, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) == MOS_NVS_OK);
    }

    /* 第二次 close-marker 读取失败也必须中止挂载且不改 Flash。 */
    {
        mos_nvs_t failed_fs;
        uint8_t before[MEM_SIZE];
        memset(g_mem, 0xFF, sizeof(g_mem));
        g_mem[SECTOR_SIZE - 1u] = 0u;
        memcpy(before, g_mem, sizeof(before));
        memset(&failed_fs, 0, sizeof(failed_fs));
        g_read_calls = 0u;
        g_fail_read_call = 2u;
        CHECK(mos_nvs_init(&failed_fs, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) ==
              MOS_NVS_ERR_MOUNT);
        CHECK(!failed_fs.ready);
        CHECK(g_fail_read_call == 0u);
        CHECK(memcmp(before, g_mem, sizeof(before)) == 0);
        CHECK(mos_nvs_format(&failed_fs) == MOS_NVS_OK);
        CHECK(failed_fs.ready);
    }

    /* 空白 Flash 上魔数写入失败必须作为初始化错误返回。 */
    {
        mos_nvs_t failed_fs;
        memset(g_mem, 0xFF, sizeof(g_mem));
        memset(&failed_fs, 0, sizeof(failed_fs));
        g_fail_write_offset = 0u;
        g_fail_write_offset_enabled = 1u;
        CHECK(mos_nvs_init(&failed_fs, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) ==
              MOS_NVS_ERR_IO);
        CHECK(failed_fs.ready);
        CHECK(g_fail_write_offset_enabled == 0u);
    }

    /* 几何不足以容纳四个 ATE 和数据 CRC 时拒绝初始化。 */
    {
        mos_nvs_t small_fs;
        memset(&small_fs, 0, sizeof(small_fs));
        CHECK(mos_nvs_init(&small_fs, &g_ops, 35u, (uint16_t)SECTOR_COUNT,
                           1u, 0xFFu) == MOS_NVS_ERR_ARG);
        CHECK(!small_fs.ready);
        memset(&small_fs, 0, sizeof(small_fs));
        CHECK(mos_nvs_init(&small_fs, &g_ops, 35u, (uint16_t)SECTOR_COUNT,
                           8u, 0xFFu) == MOS_NVS_ERR_ARG);
        CHECK(!small_fs.ready);
    }

    /* 长度异常的魔数记录必须作为挂载错误拒绝。 */
    {
        mos_nvs_t short_fs;
        mos_nvs_t failed_fs;
        uint8_t short_magic = 0u;
        uint8_t before[MEM_SIZE];
        memset(g_mem, 0xFF, sizeof(g_mem));
        memset(&short_fs, 0, sizeof(short_fs));
        CHECK(mos_nvs_init(&short_fs, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) == MOS_NVS_OK);
        CHECK(mos_nvs_delete(&short_fs, MOS_NVS_MAGIC_ID) == 0);
        CHECK(mos_nvs_write(&short_fs, MOS_NVS_MAGIC_ID, &short_magic,
                            sizeof(short_magic)) == 1);
        memcpy(before, g_mem, sizeof(before));
        memset(&failed_fs, 0, sizeof(failed_fs));
        CHECK(mos_nvs_init(&failed_fs, &g_ops, (uint16_t)SECTOR_SIZE,
                           (uint16_t)SECTOR_COUNT, 1u, 0xFFu) ==
              MOS_NVS_ERR_MOUNT);
        CHECK(!failed_fs.ready);
        CHECK(memcmp(before, g_mem, sizeof(before)) == 0);
        CHECK(mos_nvs_format(&failed_fs) == MOS_NVS_OK);
        CHECK(failed_fs.ready);
    }

    printf("PASS mos_nvs_selftest\n");
    return 0;
}
