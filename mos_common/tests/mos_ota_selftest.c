/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_ota.h"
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

#define SECTOR 64u
#define REGION 512u

static uint8_t s_store[REGION];
static uint8_t s_app[256];
static uint8_t s_chunk[32];
static uint8_t s_read_fail;
static uint32_t s_staging_read_count;
static uint32_t s_read_fail_at;
static uint32_t s_read_flip_at;
static uint8_t s_app_erase_fail;
static uint8_t s_tamper_staging_write;
static uint8_t s_corrupt_meta_write;
static uint8_t s_corrupt_meta_size_write;
static uint8_t s_corrupt_meta_crc_write;
static uint32_t s_app_write_fail_at;
static uint32_t s_app_write_calls;
static uint32_t s_app_erase_calls;
static uint32_t s_fail_result;
static uint8_t s_fail_result_write;

#define TEST_OTA_RESULT_APPLYING UINT32_C(0x7FFFFFFF)
#define TEST_OTA_BOOT_APPLYING ((mos_ota_boot_status_t)5)

static int st_read(uint32_t offset, void *buf, uint32_t len, void *user)
{
    (void)user;
    if((offset > REGION) || (len > (REGION - offset)))
    {
        return -1;
    }
    if((s_read_fail != 0u) && (offset >= SECTOR))
    {
        --s_read_fail;
        return -1;
    }
    if(offset >= SECTOR)
    {
        ++s_staging_read_count;
        if(s_read_fail_at == s_staging_read_count)
        {
            return -1;
        }
    }
    memcpy(buf, &s_store[offset], len);
    if((offset >= SECTOR) && (s_read_flip_at == s_staging_read_count) &&
       (len > 0u))
    {
        ((uint8_t *)buf)[0] ^= 0x01u;
    }
    return 0;
}

static int st_write(uint32_t offset, const void *buf, uint32_t len, void *user)
{
    (void)user;
    if((offset > REGION) || (len > (REGION - offset)))
    {
        return -1;
    }
    if((offset == offsetof(mos_ota_meta_t, result)) &&
       (len == sizeof(uint32_t)) && (s_fail_result_write != 0u))
    {
        uint32_t result;
        memcpy(&result, buf, sizeof(result));
        if(result == s_fail_result)
        {
            --s_fail_result_write;
            return -1;
        }
    }
    memcpy(&s_store[offset], buf, len);
    if((offset == 0u) && (len == offsetof(mos_ota_meta_t, result)) &&
       (s_corrupt_meta_write != 0u))
    {
        s_store[offset + offsetof(mos_ota_meta_t, image_version)] ^= 0x01u;
        --s_corrupt_meta_write;
    }
    if((offset == 0u) && (len == offsetof(mos_ota_meta_t, result)) &&
       (s_corrupt_meta_size_write != 0u))
    {
        mos_ota_meta_t meta;
        memcpy(&meta, &s_store[offset], sizeof(meta));
        ++meta.image_size;
        meta.hdr_crc32 = mos_ota_meta_crc(&meta);
        memcpy(&s_store[offset], &meta, sizeof(meta));
        --s_corrupt_meta_size_write;
    }
    if((offset == 0u) && (len == offsetof(mos_ota_meta_t, result)) &&
       (s_corrupt_meta_crc_write != 0u))
    {
        mos_ota_meta_t meta;
        memcpy(&meta, &s_store[offset], sizeof(meta));
        meta.image_crc32 ^= 1u;
        meta.hdr_crc32 = mos_ota_meta_crc(&meta);
        memcpy(&s_store[offset], &meta, sizeof(meta));
        --s_corrupt_meta_crc_write;
    }
    if((s_tamper_staging_write != 0u) && (offset >= SECTOR) && (len > 0u))
    {
        s_store[offset] ^= 0x01u;
        --s_tamper_staging_write;
    }
    return 0;
}

static int st_erase(uint32_t offset, uint32_t len, void *user)
{
    (void)user;
    if((offset + len) > REGION)
    {
        return -1;
    }
    memset(&s_store[offset], 0xFF, len);
    return 0;
}

static int app_erase(uint32_t app_offset, uint32_t len, void *user)
{
    (void)user;
    ++s_app_erase_calls;
    if(s_app_erase_fail != 0u)
    {
        --s_app_erase_fail;
        return -1;
    }
    if((app_offset > sizeof(s_app)) || (len > (sizeof(s_app) - app_offset)))
    {
        return -1;
    }
    memset(&s_app[app_offset], 0xFF, len);
    return 0;
}

static int app_write(uint32_t app_offset, const void *buf, uint32_t len,
                     void *user)
{
    (void)user;
    ++s_app_write_calls;
    if((s_app_write_fail_at != 0u) &&
       (s_app_write_calls == s_app_write_fail_at))
    {
        return -1;
    }
    if((app_offset > sizeof(s_app)) || (len > (sizeof(s_app) - app_offset)))
    {
        return -1;
    }
    memcpy(&s_app[app_offset], buf, len);
    return 0;
}

static int app_read(uint32_t app_offset, void *buf, uint32_t len, void *user)
{
    (void)user;
    if((app_offset > sizeof(s_app)) || (len > (sizeof(s_app) - app_offset)))
    {
        return -1;
    }
    memcpy(buf, &s_app[app_offset], len);
    return 0;
}

static int prepare_image(mos_ota_t *ota, const uint8_t *img, uint32_t len,
                         uint32_t crc)
{
    int rc = mos_ota_begin(ota, len, crc, 43u);
    if(rc != MOS_OTA_OK) { return rc; }
    rc = mos_ota_write(ota, img, len);
    if(rc != MOS_OTA_OK) { return rc; }
    return mos_ota_commit(ota);
}

int main(void)
{
    mos_ota_t ota;
    mos_ota_store_ops_t store;
    mos_ota_boot_ops_t boot;
    mos_ota_meta_t meta;
    const uint8_t img[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
    uint8_t long_img[40];
    uint32_t crc;
    uint32_t long_crc;
    uint32_t i;

    store.read_fn = st_read;
    store.write_fn = st_write;
    store.erase_fn = st_erase;
    store.user = NULL;
    store.region_size = REGION;
    store.sector_size = SECTOR;

    memset(s_store, 0xFF, sizeof(s_store));
    memset(s_app, 0x00, sizeof(s_app));
    crc = mos_crc32_ieee(img, sizeof(img));
    for(i = 0u; i < sizeof(long_img); ++i)
    {
        long_img[i] = (uint8_t)(i + 3u);
    }
    long_crc = mos_crc32_ieee(long_img, sizeof(long_img));

    CHECK(mos_ota_init(&ota, &store));
    CHECK(mos_ota_boot_check(&store, NULL) == MOS_OTA_BOOT_NONE);

    CHECK(mos_ota_begin(&ota, (uint32_t)sizeof(img), crc, 42u) == MOS_OTA_OK);
    CHECK(mos_ota_write(&ota, img, 4u) == MOS_OTA_OK);
    CHECK(mos_ota_write(&ota, img + 4, 6u) == MOS_OTA_OK);
    CHECK(mos_ota_commit(&ota) == MOS_OTA_OK);
    CHECK(mos_ota_state(&ota) == MOS_OTA_COMMITTED);

    CHECK(mos_ota_boot_check(&store, &meta) == MOS_OTA_BOOT_PENDING);
    CHECK(meta.result == MOS_OTA_RESULT_NONE);
    CHECK(meta.image_version == 42u);
    CHECK(memcmp(&s_store[SECTOR], img, sizeof(img)) == 0);

    boot.store = store;
    boot.app_erase_fn = app_erase;
    boot.app_write_fn = app_write;
    boot.app_read_fn = app_read;
    boot.app_user = NULL;
    boot.app_max_size = (uint32_t)sizeof(s_app);
    boot.chunk = s_chunk;
    boot.chunk_size = 4u;

    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_OK);
    CHECK(memcmp(s_app, img, sizeof(img)) == 0);
    CHECK(mos_ota_boot_check(&store, &meta) == MOS_OTA_BOOT_DONE_OK);
    CHECK(meta.result == MOS_OTA_RESULT_OK);

    /* 再次 apply：已非 PENDING */
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_OK);

    /* 回读分块路径需覆盖大于 meta 缓冲区的镜像。 */
    CHECK(mos_ota_begin(&ota, (uint32_t)sizeof(long_img), long_crc, 48u) ==
          MOS_OTA_OK);
    CHECK(mos_ota_write(&ota, long_img, (uint32_t)sizeof(long_img)) ==
          MOS_OTA_OK);
    CHECK(mos_ota_commit(&ota) == MOS_OTA_OK);

    /* 长度加法不能回绕成一次合法写入。 */
    CHECK(mos_ota_begin(&ota, (uint32_t)sizeof(img), crc, 44u) == MOS_OTA_OK);
    CHECK(mos_ota_write(&ota, img, 4u) == MOS_OTA_OK);
    CHECK(mos_ota_write(&ota, img, UINT32_C(0xFFFFFFFF)) == MOS_OTA_ERR_SIZE);

    /* CRC 错误提交失败 */
    CHECK(mos_ota_begin(&ota, (uint32_t)sizeof(img), crc ^ 1u, 1u) ==
          MOS_OTA_OK);
    CHECK(mos_ota_write(&ota, img, (uint32_t)sizeof(img)) == MOS_OTA_OK);
    CHECK(mos_ota_commit(&ota) == MOS_OTA_ERR_CRC);

    /* 镜像落盘后静默损坏必须在提交前回读发现。 */
    s_tamper_staging_write = 1u;
    CHECK(mos_ota_begin(&ota, (uint32_t)sizeof(img), crc, 45u) == MOS_OTA_OK);
    CHECK(mos_ota_write(&ota, img, (uint32_t)sizeof(img)) == MOS_OTA_OK);
    CHECK(mos_ota_commit(&ota) == MOS_OTA_ERR_CRC);
    CHECK(mos_ota_boot_check(&store, &meta) != MOS_OTA_BOOT_PENDING);

    /* CRC 预校验失败时不能擦写运行中的 App。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    s_store[SECTOR + 2u] ^= 0x01u;
    memset(s_app, 0x5Au, sizeof(s_app));
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_CRC);
    CHECK(s_app[0] == 0x5Au);
    CHECK(mos_ota_boot_check(&store, &meta) == MOS_OTA_BOOT_DONE_FAIL);
    CHECK(meta.result == MOS_OTA_RESULT_BAD_CRC);

    /* APPLYING 的预校验 CRC 失败不能写入终态结果。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    meta.result = TEST_OTA_RESULT_APPLYING;
    CHECK(st_write((uint32_t)offsetof(mos_ota_meta_t, result), &meta.result,
                   sizeof(meta.result), NULL) == 0);
    s_store[SECTOR + 2u] ^= 0x01u;
    s_app_erase_calls = 0u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_CRC);
    CHECK(s_app_erase_calls == 0u);
    CHECK(mos_ota_boot_check(&store, &meta) == TEST_OTA_BOOT_APPLYING);
    CHECK(meta.result == TEST_OTA_RESULT_APPLYING);

    /* 写 App 中途失败后保留 APPLYING，后续启动可重新完整拷贝。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    s_app_write_calls = 0u;
    s_app_write_fail_at = 2u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_IO);
    s_app_write_fail_at = 0u;
    CHECK(mos_ota_boot_check(&store, &meta) == TEST_OTA_BOOT_APPLYING);
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_OK);
    CHECK(memcmp(s_app, img, sizeof(img)) == 0);
    CHECK(mos_ota_boot_check(&store, &meta) == MOS_OTA_BOOT_DONE_OK);

    /* 擦 App 失败也必须留下可恢复的 APPLYING 状态。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    s_app_erase_fail = 1u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_IO);
    CHECK(mos_ota_boot_check(&store, &meta) == TEST_OTA_BOOT_APPLYING);

    /* 恢复态暂存区读取失败不能写入终态结果。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    meta.result = TEST_OTA_RESULT_APPLYING;
    CHECK(st_write((uint32_t)offsetof(mos_ota_meta_t, result), &meta.result,
                   sizeof(meta.result), NULL) == 0);
    s_read_fail = 1u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_IO);
    CHECK(mos_ota_boot_check(&store, &meta) == TEST_OTA_BOOT_APPLYING);
    CHECK(meta.result == TEST_OTA_RESULT_APPLYING);

    /* 提交回读暂存区失败时事务失败。 */
    CHECK(mos_ota_begin(&ota, (uint32_t)sizeof(img), crc, 46u) == MOS_OTA_OK);
    CHECK(mos_ota_write(&ota, img, (uint32_t)sizeof(img)) == MOS_OTA_OK);
    s_read_fail = 1u;
    CHECK(mos_ota_commit(&ota) == MOS_OTA_ERR_IO);
    CHECK(mos_ota_state(&ota) == MOS_OTA_FAILED);
    s_read_fail = 0u;

    /* 元数据写后读回无效时提交失败。 */
    CHECK(mos_ota_begin(&ota, (uint32_t)sizeof(img), crc, 47u) == MOS_OTA_OK);
    CHECK(mos_ota_write(&ota, img, (uint32_t)sizeof(img)) == MOS_OTA_OK);
    s_corrupt_meta_write = 1u;
    CHECK(mos_ota_commit(&ota) == MOS_OTA_ERR_IO);
    CHECK(mos_ota_state(&ota) == MOS_OTA_FAILED);
    CHECK(mos_ota_begin(&ota, (uint32_t)sizeof(img), crc, 49u) == MOS_OTA_OK);
    CHECK(mos_ota_write(&ota, img, (uint32_t)sizeof(img)) == MOS_OTA_OK);
    s_corrupt_meta_size_write = 1u;
    CHECK(mos_ota_commit(&ota) == MOS_OTA_ERR_IO);
    CHECK(mos_ota_state(&ota) == MOS_OTA_FAILED);
    CHECK(mos_ota_begin(&ota, (uint32_t)sizeof(img), crc, 50u) == MOS_OTA_OK);
    CHECK(mos_ota_write(&ota, img, (uint32_t)sizeof(img)) == MOS_OTA_OK);
    s_corrupt_meta_crc_write = 1u;
    CHECK(mos_ota_commit(&ota) == MOS_OTA_ERR_IO);
    CHECK(mos_ota_state(&ota) == MOS_OTA_FAILED);

    /* PENDING 预校验读取失败写入 FAIL，且不擦 App。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    s_staging_read_count = 0u;
    s_read_fail = 1u;
    s_app_erase_calls = 0u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_IO);
    CHECK(s_app_erase_calls == 0u);
    CHECK(mos_ota_boot_check(&store, &meta) == MOS_OTA_BOOT_DONE_FAIL);
    CHECK(meta.result == MOS_OTA_RESULT_FAIL);

    /* 写 APPLYING 失败不能擦除 App 或改变 PENDING 元数据。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    s_staging_read_count = 0u;
    s_fail_result = TEST_OTA_RESULT_APPLYING;
    s_fail_result_write = 1u;
    s_app_erase_calls = 0u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_IO);
    CHECK(s_app_erase_calls == 0u);
    CHECK(mos_ota_boot_check(&store, &meta) == MOS_OTA_BOOT_PENDING);

    /* APPLYING 状态的尺寸/容量拒绝不能写入终态结果。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    CHECK(mos_ota_boot_check(&store, &meta) == MOS_OTA_BOOT_PENDING);
    meta.result = TEST_OTA_RESULT_APPLYING;
    CHECK(st_write((uint32_t)offsetof(mos_ota_meta_t, result), &meta.result,
                   sizeof(meta.result), NULL) == 0);
    boot.app_max_size = (uint32_t)sizeof(img) - 1u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_SIZE);
    CHECK(mos_ota_boot_check(&store, &meta) == TEST_OTA_BOOT_APPLYING);
    boot.app_max_size = (uint32_t)sizeof(s_app);
    boot.store.region_size = SECTOR + (uint32_t)sizeof(img) - 1u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_SPACE);
    CHECK(mos_ota_boot_check(&store, &meta) == TEST_OTA_BOOT_APPLYING);
    boot.store.region_size = REGION;

    /* PENDING 尺寸/容量拒绝写入 FAIL。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    boot.app_max_size = (uint32_t)sizeof(img) - 1u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_SIZE);
    CHECK(mos_ota_boot_check(&store, &meta) == MOS_OTA_BOOT_DONE_FAIL);
    CHECK(meta.result == MOS_OTA_RESULT_FAIL);
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    boot.app_max_size = (uint32_t)sizeof(s_app);
    boot.store.region_size = SECTOR + (uint32_t)sizeof(img) - 1u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_SPACE);
    CHECK(mos_ota_boot_check(&store, &meta) == MOS_OTA_BOOT_DONE_FAIL);
    CHECK(meta.result == MOS_OTA_RESULT_FAIL);
    boot.store.region_size = REGION;

    /* 非法元数据状态必须拒绝 apply。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    s_store[offsetof(mos_ota_meta_t, hdr_crc32)] ^= 0x01u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_STATE);

    /* 拷贝阶段读错或数据变化都保留 APPLYING，允许重新完整复制。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    s_staging_read_count = 0u;
    s_read_fail_at = 4u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_IO);
    CHECK(mos_ota_boot_check(&store, &meta) == TEST_OTA_BOOT_APPLYING);
    s_read_fail_at = 0u;
    s_staging_read_count = 0u;
    s_read_flip_at = 4u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_CRC);
    CHECK(mos_ota_boot_check(&store, &meta) == TEST_OTA_BOOT_APPLYING);
    s_read_flip_at = 0u;
    s_staging_read_count = 0u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_OK);

    /* 写入 OK 结果失败后，下次启动重新擦写并成功。 */
    CHECK(prepare_image(&ota, img, (uint32_t)sizeof(img), crc) == MOS_OTA_OK);
    s_staging_read_count = 0u;
    s_fail_result = MOS_OTA_RESULT_OK;
    s_fail_result_write = 1u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_ERR_IO);
    CHECK(mos_ota_boot_check(&store, &meta) == TEST_OTA_BOOT_APPLYING);
    s_staging_read_count = 0u;
    CHECK(mos_ota_boot_apply(&boot) == MOS_OTA_OK);

    printf("PASS mos_ota_selftest\n");
    return 0;
}
