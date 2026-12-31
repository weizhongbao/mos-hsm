/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖日志等级、TAG 白名单、过滤、格式化和截断边界。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I . mos_fmt.c mos_log.c mos_log_coverage_selftest.c -o mos_log_coverage_selftest
 */
#include "mos_log.h"

#include <stdio.h>
#include <string.h>

static uint8_t s_output[MOS_LOG_BUF_SIZE + 8u];
static uint16_t s_output_len;

/* 日志输出回调：把日志内容追加到内存缓冲，供测试断言比对。 */
static void output(const uint8_t *data, uint16_t len)
{
    uint16_t room = (uint16_t)(sizeof(s_output) - s_output_len - 1u);
    uint16_t copy = (len < room) ? len : room;
    memcpy(s_output + s_output_len, data, copy);
    s_output_len = (uint16_t)(s_output_len + copy);
    s_output[s_output_len] = '\0';
}

/* 清空输出缓冲，开始下一段日志断言。 */
static void reset_output(void)
{
    s_output_len = 0u;
    s_output[0] = '\0';
}

/* 时间戳回调：返回固定值，保证日志输出内容可断言。 */
static uint32_t timestamp(void)
{
    return 12345u;
}

/* 打印失败行号并返回其作为测试退出码。 */
static int fail(int line)
{
    fprintf(stderr, "log coverage selftest failed at %d\n", line);
    return line;
}

#define CHECK(expr) do { if(!(expr)) { return fail(__LINE__); } } while(0)

/* 主测试：覆盖日志等级与 TAG 级联、白名单过滤（前缀/大小写）、
 * 带时间戳与纯文本格式、格式化输出/截断、hex dump 及空指针边界。 */
int main(void)
{
    char tag[16];
    char long_text[256];
    uint8_t bytes[17];
    uint8_t i;

    mos_log_init(output);
    CHECK(mos_log_get_level() == MOS_LOG_LEVEL_INFO);
    mos_log_write(NULL);
    mos_log_write("");
    mos_log_printf(NULL);
    CHECK(s_output_len == 0u);

    CHECK(!mos_log_set_tag_level(NULL, MOS_LOG_LEVEL_ERROR));
    CHECK(!mos_log_set_tag_level("", MOS_LOG_LEVEL_ERROR));
    CHECK(!mos_log_set_tag_level("x", 99u));
    CHECK(!mos_log_set_tag_level("x", MOS_LOG_LEVEL_DEBUG));
    mos_log_set_level(99u);
    CHECK(mos_log_get_level() == MOS_LOG_LEVEL_DEBUG);
    CHECK(mos_log_set_tag_level("Module", MOS_LOG_LEVEL_DEBUG));
    CHECK(mos_log_set_tag_level("module", MOS_LOG_LEVEL_WARN));
    CHECK(mos_log_get_tag_level("MODULE") == MOS_LOG_LEVEL_WARN);
    CHECK(mos_log_remove_tag_level("MODULE"));
    CHECK(!mos_log_remove_tag_level("module"));
    CHECK(!mos_log_remove_tag_level(NULL));
    CHECK(!mos_log_remove_tag_level(""));

    for(i = 0u; i < MOS_LOG_MAX_TAG_LEVELS; ++i)
    {
        (void)snprintf(tag, sizeof(tag), "L%u", (unsigned)i);
        CHECK(mos_log_set_tag_level(tag, MOS_LOG_LEVEL_ERROR));
    }
    CHECK(!mos_log_set_tag_level("overflow", MOS_LOG_LEVEL_ERROR));
    CHECK(mos_log_set_tag_level("l0", MOS_LOG_LEVEL_WARN));
    mos_log_set_level(MOS_LOG_LEVEL_ERROR);
    CHECK(mos_log_get_tag_level("l0") == MOS_LOG_LEVEL_ERROR);
    for(i = 0u; i < MOS_LOG_MAX_TAG_LEVELS; ++i)
    {
        (void)snprintf(tag, sizeof(tag), "L%u", (unsigned)i);
        CHECK(mos_log_remove_tag_level(tag));
    }

    CHECK(!mos_log_add_tag_filter(NULL));
    CHECK(!mos_log_add_tag_filter(""));
    for(i = 0u; i < MOS_LOG_MAX_TAG_FILTERS; ++i)
    {
        (void)snprintf(tag, sizeof(tag), "F%u", (unsigned)i);
        CHECK(mos_log_add_tag_filter(tag));
    }
    CHECK(mos_log_get_filter_count() == MOS_LOG_MAX_TAG_FILTERS);
    CHECK(mos_log_add_tag_filter("f0"));
    CHECK(!mos_log_add_tag_filter("overflow"));
    CHECK(mos_log_remove_tag_filter("F0"));
    CHECK(!mos_log_remove_tag_filter("F0"));
    CHECK(!mos_log_remove_tag_filter(NULL));
    CHECK(!mos_log_remove_tag_filter(""));
    mos_log_clear_tag_filters();
    CHECK(mos_log_get_filter_count() == 0u);

    mos_log_set_level(MOS_LOG_LEVEL_DEBUG);
    mos_log_set_timestamp(timestamp);
    mos_log_output(MOS_LOG_LEVEL_INFO, "Tag", "ok");
    CHECK(s_output_len == strlen("[00012.345] INFO  [Tag] ok\r\n"));
    CHECK(memcmp(s_output, "[00012.345] INFO  [Tag] ok\r\n", s_output_len) == 0);
    mos_log_set_timestamp(NULL);
    reset_output();
    mos_log_output(MOS_LOG_LEVEL_INFO, NULL, "plain");
    CHECK(memcmp(s_output, "INFO  plain\r\n", s_output_len) == 0);
    reset_output();
    mos_log_output(MOS_LOG_LEVEL_INFO, "", "empty");
    CHECK(strstr((const char *)s_output, "empty") != NULL);

    reset_output();
    mos_log_output(MOS_LOG_LEVEL_OFF, "Tag", "off");
    mos_log_output(99u, "Tag", "invalid");
    mos_log_output(MOS_LOG_LEVEL_INFO, "Tag", NULL);
    mos_log_set_level(MOS_LOG_LEVEL_ERROR);
    mos_log_output(MOS_LOG_LEVEL_INFO, "Tag", "filtered by level");
    mos_log_set_level(MOS_LOG_LEVEL_DEBUG);
    CHECK(mos_log_set_tag_level("Tag", MOS_LOG_LEVEL_ERROR));
    mos_log_output(MOS_LOG_LEVEL_INFO, "Tag", "filtered by tag level");
    CHECK(s_output_len == 0u);
    CHECK(mos_log_add_tag_filter("only"));
    CHECK(mos_log_get_filter_count() == 1u);
    mos_log_output(MOS_LOG_LEVEL_INFO, NULL, "filtered by whitelist");
    mos_log_output(MOS_LOG_LEVEL_INFO, "other", "filtered by whitelist");
    mos_log_output(MOS_LOG_LEVEL_INFO, "on", "filtered by prefix");
    mos_log_output(MOS_LOG_LEVEL_INFO, "only", "allowed");
    CHECK(mos_log_remove_tag_filter("ONLY"));
    CHECK(mos_log_get_filter_count() == 0u);
    mos_log_output(MOS_LOG_LEVEL_INFO, "other", "allowed after remove");
    mos_log_clear_tag_filters();
    CHECK(strstr((const char *)s_output, "allowed") != NULL);
    CHECK(strstr((const char *)s_output, "allowed after remove") != NULL);
    CHECK(mos_log_add_tag_filter("a"));
    reset_output();
    mos_log_output(MOS_LOG_LEVEL_INFO, "aB", "miss");
    CHECK(s_output_len == 0u);
    mos_log_clear_tag_filters();
    reset_output();

    reset_output();
    mos_log_printf("text %u", 7u);
    CHECK(s_output_len == strlen("text 7"));
    reset_output();
    mos_log_printf("");
    CHECK(s_output_len == 0u);
    reset_output();
    mos_log_printf("%#x", 7u);
    CHECK(s_output_len == strlen("<fmt-error>\r\n"));
    mos_log_init(NULL);
    mos_log_printf("silent");
    mos_log_write("silent");
    mos_log_output(MOS_LOG_LEVEL_INFO, "Tag", "silent");
    CHECK(s_output_len == strlen("<fmt-error>\r\n"));
    mos_log_init(output);
    memset(long_text, 'x', sizeof(long_text));
    long_text[sizeof(long_text) - 1u] = '\0';
    reset_output();
    mos_log_printf("%s", long_text);
    CHECK(s_output_len == MOS_LOG_BUF_SIZE - 1u);

    for(i = 0u; i < sizeof(bytes); ++i)
    {
        bytes[i] = i;
    }
    reset_output();
    mos_log_hex(NULL, sizeof(bytes));
    mos_log_hex(bytes, 0u);
    mos_log_hex(bytes, sizeof(bytes));
    CHECK(strstr((const char *)s_output, "0000: 00") != NULL);
    CHECK(strstr((const char *)s_output, "0010: 10") != NULL);

    reset_output();
    mos_log_output(MOS_LOG_LEVEL_INFO, "Tag", "");
    CHECK(s_output_len == strlen("INFO  [Tag] \r\n"));
    reset_output();
    mos_log_output(MOS_LOG_LEVEL_INFO, "long", "%s", long_text);
    CHECK(s_output_len == MOS_LOG_BUF_SIZE);
    CHECK(s_output[s_output_len - 1u] == '\n');

    puts("mos log coverage selftest ok");
    return 0;
}
