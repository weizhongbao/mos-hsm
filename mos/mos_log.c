/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_log.h"
#include "mos_fmt.h"
#include "mos_port.h"

#include <string.h>

/*
 * 日志模块实现
 *
 * 判定链（每次输出都走一遍）：
 * 1. 编译期：宏等级低于 COMPILE_LEVEL → 直接裁掉
 * 2. 运行期：消息 level > 全局 level → 丢弃
 * 3. 运行期：消息 level > 该 TAG 独立 level → 丢弃
 *    （全局是上限，TAG 只能夹得更紧）
 * 4. 过滤器：若白名单非空且该 TAG 未命中 → 丢弃
 *
 * 内存：单份格式化缓冲（MOS_LOG_BUF_SIZE）+ TAG 等级/过滤表，栈式分配。
 */

#define LOG_BUF_SIZE         MOS_LOG_BUF_SIZE /* 一行日志最大字节数 */
#define LOG_TS_BUF_SIZE       16u /* 时间戳文本长度上限 */
#define LOG_HEX_BYTES_LINE    16u /* hex dump 每行字节数 */
#define LOG_FMT_ERROR_TEXT    "<fmt-error>"
#define LOG_FMT_ERROR_LINE    LOG_FMT_ERROR_TEXT "\r\n"

/* TAG 独立配置条目 */
typedef struct
{
    char    tag[MOS_LOG_TAG_MAX_LEN + 1u]; /* NUL 结尾 TAG；槽位持有副本 */
    uint8_t level;                         /* TAG 等级或过滤配置 */
    uint8_t in_use;                        /* 非零表示该表项有效 */
} log_tag_config_t;

static mos_log_output_fn_t     s_output_fn;
static mos_log_timestamp_fn_t  s_timestamp_fn;
static uint8_t                 s_global_level = MOS_LOG_LEVEL_INFO;
static uint8_t                 s_tag_filter_count;

static log_tag_config_t s_tag_levels[MOS_LOG_MAX_TAG_LEVELS];
static log_tag_config_t s_tag_filters[MOS_LOG_MAX_TAG_FILTERS];

/* 等级到 5 字符短字符串映射 */
static const char *s_level_str[] = { "NONE ", "ERROR", "WARN ", "INFO ", "DEBUG" };

/* 等级转 5 字符短名；越界等级显示 "????"。 */
static const char *log_level_str(uint8_t level)
{
    if (level > MOS_LOG_LEVEL_DEBUG) { return "???? "; }
    return s_level_str[level];
}

/* TAG 大小写不敏感比较 */
static int log_tag_cmp(const char *a, const char *b)
{
    char ca, cb;

    if (a == b)      { return 0; }
    if (a == NULL)   { return -1; }
    if (b == NULL)   { return 1; }

    while (*a != '\0' && *b != '\0')
    {
        ca = (char)((*a >= 'A' && *a <= 'Z') ? (*a - 'A' + 'a') : *a);
        cb = (char)((*b >= 'A' && *b <= 'Z') ? (*b - 'A' + 'a') : *b);
        if (ca != cb) { return (int)ca - (int)cb; }
        a++; b++;
    }
    ca = (char)((*a >= 'A' && *a <= 'Z') ? (*a - 'A' + 'a') : *a);
    cb = (char)((*b >= 'A' && *b <= 'Z') ? (*b - 'A' + 'a') : *b);
    return (int)ca - (int)cb;
}

/* 复制 TAG 到定长缓冲并保证 NUL 结尾；src 为 NULL 时得到空串。 */
static void log_copy_tag(char *dst, const char *src)
{
    if (dst == NULL) { return; }
    if (src == NULL) { dst[0] = '\0'; return; }
    strncpy(dst, src, MOS_LOG_TAG_MAX_LEN);
    dst[MOS_LOG_TAG_MAX_LEN] = '\0';
}

/* ── 表操作 ── */

/* 在 TAG 配置表中按名字（大小写不敏感）查找已占用项；找不到返回 NULL。 */
static log_tag_config_t *log_find_tag_config(log_tag_config_t *table, uint8_t max, const char *tag)
{
    char norm[MOS_LOG_TAG_MAX_LEN + 1u];
    uint8_t i;

    if (tag == NULL || table == NULL) { return NULL; }
    log_copy_tag(norm, tag);
    for (i = 0u; i < max; ++i)
    {
        if (table[i].in_use != 0u && log_tag_cmp(table[i].tag, norm) == 0)
        {
            return &table[i];
        }
    }
    return NULL;
}

/* 在 TAG 配置表中分配一个空闲项；满表返回 NULL。 */
static log_tag_config_t *log_alloc_tag_config(log_tag_config_t *table, uint8_t max)
{
    uint8_t i;

    if (table == NULL) { return NULL; }
    for (i = 0u; i < max; ++i)
    {
        if (table[i].in_use == 0u) { return &table[i]; }
    }
    return NULL;
}

/* ── 判定 ── */

/* 查询某 TAG 当前生效等级（全局为上限，TAG 只能在约束下更紧） */
static uint8_t log_effective_level(const char *tag)
{
    log_tag_config_t *entry;
    uint8_t tag_level = s_global_level;

    if (tag != NULL && tag[0] != '\0')
    {
        entry = log_find_tag_config(s_tag_levels, MOS_LOG_MAX_TAG_LEVELS, tag);
        if (entry != NULL && entry->level < tag_level)
        {
            tag_level = entry->level;
        }
    }
    return tag_level;
}

/* 检查 TAG 是否命中白名单（白名单为空时全部放行） */
static bool log_tag_is_filtered(const char *tag)
{
    uint8_t i;

    if(s_tag_filter_count == 0u)
    {
        return true;
    }

    if (tag != NULL)
    {
        char norm[MOS_LOG_TAG_MAX_LEN + 1u];
        log_copy_tag(norm, tag);
        for (i = 0u; i < MOS_LOG_MAX_TAG_FILTERS; ++i)
        {
            if (s_tag_filters[i].in_use != 0u &&
                log_tag_cmp(s_tag_filters[i].tag, norm) == 0)
            {
                return true;
            }
        }
    }
    return false;
}

/* ── 公共 API ── */

/* 初始化日志模块：绑定输出回调，恢复全局 INFO 等级并清空 TAG 配置。 */
void mos_log_init(mos_log_output_fn_t output_fn)
{
    mos_crit_token_t key = mos_critical_enter_save();
    s_output_fn = output_fn;
    s_timestamp_fn = NULL;
    s_global_level = MOS_LOG_LEVEL_INFO;
    memset(s_tag_levels, 0, sizeof(s_tag_levels));
    memset(s_tag_filters, 0, sizeof(s_tag_filters));
    s_tag_filter_count = 0u;
    mos_critical_exit_restore(key);
}

/* 设置时间戳回调；NULL 表示日志行不带时间戳。 */
void mos_log_set_timestamp(mos_log_timestamp_fn_t fn)
{
    mos_crit_token_t key = mos_critical_enter_save();
    s_timestamp_fn = fn;
    mos_critical_exit_restore(key);
}

/* 设置全局日志上限；高于新上限的 TAG 等级随之夹回。 */
void mos_log_set_level(uint8_t level)
{
    mos_crit_token_t key;
    uint8_t i;

    if (level > MOS_LOG_LEVEL_DEBUG) { level = MOS_LOG_LEVEL_DEBUG; }
    key = mos_critical_enter_save();
    s_global_level = level;

    /* 全局降低后，高于上限的 TAG 等级被夹回上限 */
    for (i = 0u; i < MOS_LOG_MAX_TAG_LEVELS; ++i)
    {
        if (s_tag_levels[i].in_use != 0u && s_tag_levels[i].level > level)
        {
            s_tag_levels[i].level = level;
        }
    }
    mos_critical_exit_restore(key);
}

/* 读取当前全局日志等级。 */
uint8_t mos_log_get_level(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    uint8_t level = s_global_level;
    mos_critical_exit_restore(key);
    return level;
}

/* 原样输出字符串；未绑定输出回调或空串时直接返回。 */
void mos_log_write(const char *str)
{
    uint16_t len;

    if (str == NULL || s_output_fn == NULL) { return; }
    len = (uint16_t)strlen(str);
    if (len == 0u) { return; }
    s_output_fn((const uint8_t *)str, len);
}

/* 格式化并输出一条日志；格式非法输出错误提示行，超缓冲截断。 */
void mos_log_vprintf(const char *fmt, va_list ap)
{
    char buf[LOG_BUF_SIZE];
    int len;

    if (fmt == NULL || s_output_fn == NULL) { return; }
    len = mos_vsnprintf(buf, sizeof(buf), fmt, ap);
    if (len == MOS_FMT_ERR_UNSUPPORTED)
    {
        s_output_fn((const uint8_t *)LOG_FMT_ERROR_LINE,
                    (uint16_t)(sizeof(LOG_FMT_ERROR_LINE) - 1u));
        return;
    }
    if (len == 0) { return; }
    if (len >= (int)sizeof(buf)) { len = (int)sizeof(buf) - 1; }
    s_output_fn((const uint8_t *)buf, (uint16_t)len);
}

/* mos_log_vprintf 的可变参数包装。 */
void mos_log_printf(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    mos_log_vprintf(fmt, ap);
    va_end(ap);
}

/* 十六进制转储输出：每行 LOG_HEX_BYTES_LINE 字节，行首为偏移。 */
void mos_log_hex(const void *data, uint16_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint16_t i;

    if (p == NULL || len == 0u) { return; }
    for (i = 0u; i < len; ++i)
    {
        if ((i % LOG_HEX_BYTES_LINE) == 0u) { mos_log_printf("%04X:", i); }
        mos_log_printf(" %02X", p[i]);
        if (((i % LOG_HEX_BYTES_LINE) == (LOG_HEX_BYTES_LINE - 1u)) || (i + 1u == len))
        {
            mos_log_write("\r\n");
        }
    }
}

/* ── TAG 等级 ── */

/* 设置/更新 TAG 专属等级；不得超过全局上限，表满或参数非法返回 false。 */
bool mos_log_set_tag_level(const char *tag, uint8_t level)
{
    mos_crit_token_t key;
    log_tag_config_t *entry;

    if (tag == NULL || tag[0] == '\0' || level > MOS_LOG_LEVEL_DEBUG) { return false; }
    key = mos_critical_enter_save();
    if (level > s_global_level)
    {
        mos_critical_exit_restore(key);
        return false; /* TAG 不可超过全局上限 */
    }

    entry = log_find_tag_config(s_tag_levels, MOS_LOG_MAX_TAG_LEVELS, tag);
    if (entry != NULL)
    {
        entry->level = level;
        mos_critical_exit_restore(key);
        return true;
    }

    entry = log_alloc_tag_config(s_tag_levels, MOS_LOG_MAX_TAG_LEVELS);
    if (entry == NULL)
    {
        mos_critical_exit_restore(key);
        return false;
    }

    log_copy_tag(entry->tag, tag);
    entry->level = level;
    entry->in_use = 1u;
    mos_critical_exit_restore(key);
    return true;
}

/* 移除 TAG 专属等级，恢复跟随全局；不存在返回 false。 */
bool mos_log_remove_tag_level(const char *tag)
{
    mos_crit_token_t key;
    log_tag_config_t *entry;

    if (tag == NULL || tag[0] == '\0') { return false; }
    key = mos_critical_enter_save();
    entry = log_find_tag_config(s_tag_levels, MOS_LOG_MAX_TAG_LEVELS, tag);
    if (entry == NULL)
    {
        mos_critical_exit_restore(key);
        return false;
    }

    memset(entry, 0, sizeof(*entry));
    mos_critical_exit_restore(key);
    return true;
}

/* 读取 TAG 的生效等级（专属覆盖优先，否则全局）。 */
uint8_t mos_log_get_tag_level(const char *tag)
{
    mos_crit_token_t key = mos_critical_enter_save();
    uint8_t level = log_effective_level(tag);
    mos_critical_exit_restore(key);
    return level;
}

/* ── TAG 过滤 ── */

/* 把 TAG 加入白名单；已在表中视为成功，表满返回 false。 */
bool mos_log_add_tag_filter(const char *tag)
{
    mos_crit_token_t key;
    log_tag_config_t *entry;

    if (tag == NULL || tag[0] == '\0') { return false; }
    key = mos_critical_enter_save();

    /* 不重复添加 */
    if (log_find_tag_config(s_tag_filters, MOS_LOG_MAX_TAG_FILTERS, tag) != NULL)
    {
        mos_critical_exit_restore(key);
        return true;
    }

    entry = log_alloc_tag_config(s_tag_filters, MOS_LOG_MAX_TAG_FILTERS);
    if (entry == NULL)
    {
        mos_critical_exit_restore(key);
        return false;
    }

    log_copy_tag(entry->tag, tag);
    entry->in_use = 1u;
    s_tag_filter_count++;
    mos_critical_exit_restore(key);
    return true;
}

/* 把 TAG 移出白名单；不存在返回 false。 */
bool mos_log_remove_tag_filter(const char *tag)
{
    mos_crit_token_t key;
    log_tag_config_t *entry;

    if (tag == NULL || tag[0] == '\0') { return false; }
    key = mos_critical_enter_save();
    entry = log_find_tag_config(s_tag_filters, MOS_LOG_MAX_TAG_FILTERS, tag);
    if (entry == NULL)
    {
        mos_critical_exit_restore(key);
        return false;
    }

    memset(entry, 0, sizeof(*entry));
    s_tag_filter_count--;
    mos_critical_exit_restore(key);
    return true;
}

/* 清空 TAG 白名单；空表表示放行所有 TAG。 */
void mos_log_clear_tag_filters(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    memset(s_tag_filters, 0, sizeof(s_tag_filters));
    s_tag_filter_count = 0u;
    mos_critical_exit_restore(key);
}

/* 读取白名单中的 TAG 数。 */
uint8_t mos_log_get_filter_count(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    uint8_t count = s_tag_filter_count;
    mos_critical_exit_restore(key);
    return count;
}

/* ── 格式化输出 ── */

/* 在日志行缓冲尾部追加格式化内容；剩余空间不足则截断，len 表示已用长度。 */
static void log_append_v(char *buf, int *len, const char *fmt, va_list ap)
{
    int remain = (int)LOG_BUF_SIZE - *len;
    int written;

    if(remain <= 0)
    {
        return;
    }

    written = mos_vsnprintf(buf + *len, (size_t)remain, fmt, ap);
    if(written == MOS_FMT_ERR_UNSUPPORTED)
    {
        written = mos_snprintf(buf + *len, (size_t)remain,
                               "%s", LOG_FMT_ERROR_TEXT);
    }
    if(written > 0 && written < remain)
    {
        *len += written;
    }
    else if(written >= remain)
    {
        *len = (int)LOG_BUF_SIZE - 1;
    }
}

/* log_append_v 的可变参数包装。 */
static void log_append(char *buf, int *len, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    log_append_v(buf, len, fmt, ap);
    va_end(ap);
}

/* 输出一条带前缀的日志：依次过全局/TAG 等级与白名单，拼 "时间 等级 [TAG] 正文" 后写出。 */
void mos_log_output(uint8_t level, const char *tag, const char *fmt, ...)
{
    char                   buf[LOG_BUF_SIZE];
    int                    len = 0;
    int                    remain;
    va_list                ap;
    mos_crit_token_t       key;
    mos_log_output_fn_t    output_fn;
    mos_log_timestamp_fn_t timestamp_fn;
    bool                   allowed;

    if (fmt == NULL) { return; }
    if (level == MOS_LOG_LEVEL_OFF || level > MOS_LOG_LEVEL_DEBUG) { return; }

    key = mos_critical_enter_save();
    output_fn = s_output_fn;
    timestamp_fn = s_timestamp_fn;
    allowed = (output_fn != NULL) && (level <= log_effective_level(tag)) && log_tag_is_filtered(tag);
    mos_critical_exit_restore(key);
    if (!allowed) { return; }

    /* ── 拼装一行：时间戳 等级 [TAG] 正文 ── */

    /* 时间戳 */
    if (timestamp_fn != NULL)
    {
        uint32_t ms = timestamp_fn();
        uint32_t sec = ms / 1000u;
        uint32_t mmm = ms % 1000u;

        log_append(buf, &len, "[%05lu.%03lu] ",
                   (unsigned long)sec, (unsigned long)mmm);
    }

    /* 等级 */
    log_append(buf, &len, "%s ", log_level_str(level));

    /* TAG */
    if (tag != NULL && tag[0] != '\0')
    {
        log_append(buf, &len, "[%s] ", tag);
    }

    /* 正文 */
    remain = (int)sizeof(buf) - len;
    if (remain > 0)
    {
        va_start(ap, fmt);
        log_append_v(buf, &len, fmt, ap);
        va_end(ap);
    }

    /* 换行 */
    remain = (int)sizeof(buf) - len;
    if (remain >= 2)
    {
        buf[len++] = '\r';
        buf[len++] = '\n';
    }
    else if (remain == 1)
    {
        buf[len++] = '\n';
    }

    if (len > 0)
    {
        if(len < (int)sizeof(buf))
        {
            buf[len] = '\0';
        }
        output_fn((const uint8_t *)buf, (uint16_t)len);
    }
}
