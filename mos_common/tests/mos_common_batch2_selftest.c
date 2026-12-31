/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * 主机侧自测：覆盖 retry / recorder / param。
 * 构建：cd mos_common && gcc -std=c99 -Wall -Wextra -Werror -I . tests/mos_common_batch2_selftest.c mos_param.c mos_recorder.c mos_retry.c -o mos_common_batch2_selftest
 * 仅在主机运行，不要链入目标固件。
 */
#include "mos_retry.h"
#include "mos_recorder.h"
#include "mos_param.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#if MOS_COMMON_ENABLE_PARAM
typedef struct { int32_t gain; uint16_t rate; uint8_t addr; uint8_t enabled; } config_t;
static const mos_param_desc_t fields[] = {
    MOS_PARAM_FIELD(config_t, gain, MOS_PARAM_I32, INT32_MIN, INT32_MAX, 0, false),
    MOS_PARAM_FIELD(config_t, rate, MOS_PARAM_U16, 1, 1000, 100, false),
    MOS_PARAM_FIELD(config_t, addr, MOS_PARAM_U8, 1, 247, 1, false),
    MOS_PARAM_FIELD(config_t, enabled, MOS_PARAM_BOOL, 0, 1, 1, true)
};
typedef struct { config_t disk; int result; } store_t;
/* 模拟整包存储：result>=0 才落盘，返回值原样交给 param。 */
static int save(void *ctx, const void *image, size_t size)
{
    store_t *s = (store_t *)ctx;
    if(s->result >= 0) { memcpy(&s->disk, image, size); }
    return s->result;
}
/* 模拟整包读取：先把 disk 拷进 scratch，返回值由 result 控制故障注入。 */
static int load(void *ctx, void *image, size_t size)
{
    store_t *s = (store_t *)ctx;
    memcpy(image, &s->disk, size); /* 故意先污染 scratch，再返回故障。 */
    return s->result;
}
/* addr==2 且 rate<50 为非法组合，用来验证事务失败时镜像不变。 */
static bool check(const void *image, size_t size)
{
    const config_t *c = (const config_t *)image;
    return size == sizeof(*c) && !(c->addr == 2 && c->rate < 50);
}
/* 表校验、文本解析边界、跨字段拒绝、save 告警清 dirty、load 非 0 不应用。 */
static void test_param(void)
{
    config_t image = { 0, 100, 1, 1 }, scratch;
    store_t store = { { 1, 200, 3, 1 }, 0 };
    mos_param_t p;
    mos_param_desc_t bad[4];
    int32_t value = 123;
    mos_param_t invalid = { 0 };

    assert(mos_param_init(&p, fields, 4, &image, &scratch, sizeof(image), check));
    assert(!mos_param_init(NULL, fields, 4, &image, &scratch, sizeof(image), check));
    assert(!mos_param_init(&p, NULL, 4, &image, &scratch, sizeof(image), check));
    assert(!mos_param_init(&p, fields, 0, &image, &scratch, sizeof(image), check));
    assert(!mos_param_init(&p, fields, 4, NULL, &scratch, sizeof(image), check));
    assert(!mos_param_init(&p, fields, 4, &image, NULL, sizeof(image), check));
    assert(!mos_param_init(&p, fields, 4, &image, &scratch, 0u, check));
    assert(!mos_param_init(&p, fields, 4, &image, &image, sizeof(image), check));
    memcpy(bad, fields, sizeof(bad)); bad[1].offset = bad[0].offset;
    assert(!mos_param_init(&p, bad, 4, &image, &scratch, sizeof(image), check));
    memcpy(bad, fields, sizeof(bad)); bad[1].name = bad[0].name;
    assert(!mos_param_init(&p, bad, 4, &image, &scratch, sizeof(image), check));
    memcpy(bad, fields, sizeof(bad)); bad[0].name = NULL;
    assert(!mos_param_init(&p, bad, 4, &image, &scratch, sizeof(image), check));
    memcpy(bad, fields, sizeof(bad)); bad[0].name = "";
    assert(!mos_param_init(&p, bad, 4, &image, &scratch, sizeof(image), check));
    memcpy(bad, fields, sizeof(bad)); bad[0].type = (mos_param_type_t)99;
    assert(!mos_param_init(&p, bad, 4, &image, &scratch, sizeof(image), check));
    memcpy(bad, fields, sizeof(bad)); bad[0].offset = sizeof(image);
    assert(!mos_param_init(&p, bad, 4, &image, &scratch, sizeof(image), check));
    memcpy(bad, fields, sizeof(bad)); bad[0].minimum = 10; bad[0].maximum = 1;
    assert(!mos_param_init(&p, bad, 4, &image, &scratch, sizeof(image), check));
    memcpy(bad, fields, sizeof(bad)); bad[0].maximum = 0; bad[0].default_value = INT32_MAX;
    assert(!mos_param_init(&p, bad, 4, &image, &scratch, sizeof(image), check));
    memcpy(bad, fields, sizeof(bad)); bad[1].minimum = -1;
    assert(!mos_param_init(&p, bad, 4, &image, &scratch, sizeof(image), check));
    memcpy(bad, fields, sizeof(bad)); bad[1].maximum = 65536;
    assert(!mos_param_init(&p, bad, 4, &image, &scratch, sizeof(image), check));

    assert(mos_param_find(NULL, "gain") == MOS_PARAM_ERR_ARG);
    assert(mos_param_find(&p, NULL) == MOS_PARAM_ERR_ARG);
    assert(mos_param_find(&p, "missing") == MOS_PARAM_ERR_ARG);
    assert(mos_param_get(NULL, 0u, &value) == MOS_PARAM_ERR_ARG);
    assert(mos_param_get(&p, 0u, NULL) == MOS_PARAM_ERR_ARG);
    assert(mos_param_get(&p, 99u, &value) == MOS_PARAM_ERR_ARG && value == 123);
    assert(mos_param_set(NULL, 0u, 1) == MOS_PARAM_ERR_ARG);
    assert(mos_param_set(&p, 99u, 1) == MOS_PARAM_ERR_ARG);
    assert(mos_param_set(&p, 3u, 0) == MOS_PARAM_ERR_READONLY);
    assert(mos_param_set(&p, 1u, 0) == MOS_PARAM_ERR_RANGE);
    p.dirty = false;
    assert(mos_param_set(&p, 1u, image.rate) == MOS_PARAM_OK && !p.dirty);
    assert(mos_param_set_text(NULL, "gain", "1") == MOS_PARAM_ERR_ARG);
    assert(mos_param_set_text(&p, NULL, "1") == MOS_PARAM_ERR_ARG);
    assert(mos_param_set_text(&p, "gain", NULL) == MOS_PARAM_ERR_TEXT);
    assert(mos_param_set_text(&p, "gain", "+") == MOS_PARAM_ERR_TEXT);
    assert(mos_param_set_text(&p, "gain", "+7") == MOS_PARAM_OK && image.gain == 7);
    assert(mos_param_defaults(NULL) == MOS_PARAM_ERR_ARG);
    assert(mos_param_defaults(&invalid) == MOS_PARAM_ERR_ARG);
    mos_param_bind_store(NULL, save, load, &store);
    assert(mos_param_save(NULL) == MOS_PARAM_ERR_ARG);
    assert(mos_param_load(NULL) == MOS_PARAM_ERR_ARG);
    assert(mos_param_save(&p) == MOS_PARAM_ERR_STORE);
    assert(mos_param_load(&p) == MOS_PARAM_ERR_STORE);

    assert(mos_param_set_text(&p, "addr", "248") == MOS_PARAM_ERR_RANGE);
    assert(mos_param_set_text(&p, "addr", "2x") == MOS_PARAM_ERR_TEXT);
    assert(mos_param_set_text(&p, "addr", "") == MOS_PARAM_ERR_TEXT);
    assert(mos_param_set_text(&p, "enabled", "0") == MOS_PARAM_ERR_READONLY);
    assert(mos_param_set_text(&p, "gain", "-2147483648") == 0 && image.gain == INT32_MIN);
    assert(mos_param_set_text(&p, "gain", "2147483647") == 0 && image.gain == INT32_MAX);
    assert(mos_param_set_text(&p, "gain", "2147483648") == MOS_PARAM_ERR_TEXT);
    assert(mos_param_set_text(&p, "gain", "-2147483649") == MOS_PARAM_ERR_TEXT);
    assert(mos_param_set_text(&p, "gain", "99999999999999999999") == MOS_PARAM_ERR_TEXT);
    assert(mos_param_get(&p, 99, &value) == MOS_PARAM_ERR_ARG && value == 123);
    assert(mos_param_set_text(&p, "addr", "2") == 0);
    assert(mos_param_set_text(&p, "rate", "1") == MOS_PARAM_ERR_CHECK && image.rate == 100);
    mos_param_bind_store(&p, save, load, &store);
    store.result = -10;
    assert(mos_param_save(&p) == -10 && p.dirty);
    assert(mos_param_load(&p) == -10 && image.addr == 2 && p.dirty);
    store.result = 0; store.disk.addr = 0;
    assert(mos_param_load(&p) == MOS_PARAM_ERR_CHECK && image.addr == 2);
    store.disk.addr = 3;
    assert(mos_param_load(&p) == 0 && image.addr == 3 && !p.dirty);
    assert(mos_param_defaults(&p) == 0 && image.addr == 1 && p.dirty);
    store.result = 7;
    assert(mos_param_save(&p) == 7 && !p.dirty && store.disk.addr == 1);
    store.disk.addr = 10;
    assert(mos_param_load(&p) == 7 && image.addr == 1 && !p.dirty);
}
#endif

#if MOS_COMMON_ENABLE_RETRY
/* 指数封顶、耗尽后不改 delay、乘法上限保护、limit=0 立即失败。 */
static void test_retry(void)
{
    mos_retry_t r;
    uint32_t delay = 123;

    assert(!mos_retry_init(NULL, 1, 1u, 1u, 1u));
    assert(!mos_retry_init(&r, 1, 1u, 1u, 0u));
    assert(!mos_retry_init(&r, 1, 2u, 1u, 1u));
    assert(!mos_retry_init(&r, 1, 1u, UINT32_C(0x80000000), 1u));
    assert(!mos_retry_fail(NULL, &delay) && delay == 123u);
    mos_retry_reset(NULL);

    assert(mos_retry_init(&r, 4, 20, 50, 2));
    assert(!mos_retry_fail(&r, NULL));
    assert(mos_retry_fail(&r, &delay) && delay == 20);
    assert(mos_retry_fail(&r, &delay) && delay == 40);
    assert(mos_retry_fail(&r, &delay) && delay == 50);
    assert(mos_retry_fail(&r, &delay) && delay == 50);
    assert(!mos_retry_fail(&r, &delay) && delay == 50);
    mos_retry_reset(&r);
    assert(mos_retry_fail(&r, &delay) && delay == 20);
    assert(mos_retry_init(&r, UINT16_MAX, 1000000000, INT32_MAX, 255));
    assert(mos_retry_fail(&r, &delay));
    assert(mos_retry_fail(&r, &delay) && delay == INT32_MAX);
    assert(mos_retry_init(&r, 0, 0, 0, 1) && !mos_retry_fail(&r, &delay));
    assert(mos_retry_init(&r, 1, 0, 0, 2) &&
           mos_retry_fail(&r, &delay) && delay == 0u &&
           !mos_retry_fail(&r, &delay) && delay == 0u);
    assert(mos_retry_init(&r, 2, 8, 64, 1) &&
           mos_retry_fail(&r, &delay) && delay == 8u &&
           mos_retry_fail(&r, &delay) && delay == 8u);
    r.multiplier = 0u;
    delay = 77u;
    assert(!mos_retry_fail(&r, &delay) && delay == 77u);
    assert(!mos_retry_init(&r, 1, 20, 10, 2));
    assert(!mos_retry_init(&r, 1, 0, 1, 0));
}
#endif

#if MOS_COMMON_ENABLE_RECORDER
/* 大量覆盖后按最旧到最新读、冻结拒写、overwritten 饱和。 */
static void test_recorder(void)
{
    mos_recorder_t r;
    mos_recorder_t invalid = { 0 };
    mos_record_t storage[3], record = { 0 }, out;
    uint32_t i;

    assert(!mos_recorder_init(NULL, storage, 3));
    assert(!mos_recorder_init(&r, NULL, 3));
    assert(!mos_recorder_init(&r, storage, 0));
    assert(!mos_recorder_put(NULL, &record));
    assert(!mos_recorder_put(&invalid, &record));
    assert(!mos_recorder_put(&invalid, NULL));
    assert(!mos_recorder_read(NULL, 0, &out));
    assert(!mos_recorder_read(&invalid, 0, &out));
    assert(!mos_recorder_read(&invalid, 0, NULL));
    mos_recorder_freeze(NULL, true);
    mos_recorder_clear(NULL);

    assert(mos_recorder_init(&r, storage, 3));
    record.arg0 = 111u;
    assert(mos_recorder_put(&r, &record));
    assert(mos_recorder_read(&r, 0, &out) && out.arg0 == 111u);
    assert(!mos_recorder_read(&r, 1, &out));
    mos_recorder_clear(&r);
    for(i = 0; i < 70000u; i++) {
        record.arg0 = i;
        assert(mos_recorder_put(&r, &record));
    }
    assert(r.count == 3 && r.overwritten == 69997);
    assert(mos_recorder_read(&r, 0, &out) && out.arg0 == 69997);
    assert(mos_recorder_read(&r, 2, &out) && out.arg0 == 69999);
    assert(!mos_recorder_read(&r, 3, &out));
    mos_recorder_freeze(&r, true);
    assert(!mos_recorder_put(&r, &record));
    mos_recorder_freeze(&r, false);
    r.overwritten = UINT32_MAX;
    assert(mos_recorder_put(&r, &record) && r.overwritten == UINT32_MAX);
    mos_recorder_clear(&r);
    assert(r.count == 0 && r.overwritten == 0 && !r.frozen);
}
#endif

/* 依次执行 retry / recorder / param 自测；assert 任一失败即中止。 */
int main(void)
{
#if MOS_COMMON_ENABLE_RETRY
    test_retry();
#endif
#if MOS_COMMON_ENABLE_RECORDER
    test_recorder();
#endif
#if MOS_COMMON_ENABLE_PARAM
    test_param();
#endif
    puts("mos common batch2 selftest ok");
    return 0;
}
