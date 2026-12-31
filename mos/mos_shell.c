/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_shell.h"

#include "mos_fmt.h"
#if MOS_SHELL_ENABLE_LOG
#include "mos_log.h"
#endif
#if MOS_SHELL_ENABLE_RESET && defined(MOS_SHELL_PLATFORM_HEADER) && \
    !defined(_WIN32) && !defined(__CYGWIN__) && !defined(__linux__) && \
    !defined(__APPLE__)
#include MOS_SHELL_PLATFORM_HEADER
#endif

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#if MOS_SHELL_ENABLE_RESET && (defined(_WIN32) || defined(__CYGWIN__) || \
    defined(__linux__) || defined(__APPLE__))
/* CMSIS 目标由芯片头文件提供；宿主自测在测试文件中提供替身。 */
void NVIC_SystemReset(void);
#endif

static const char s_default_prompt[] = "mos> ";
static const char s_fmt_error[] = "<fmt-error>\r\n";

typedef enum
{
    SHELL_ESC_IDLE = 0,
    SHELL_ESC_GOT_ESC,
    SHELL_ESC_GOT_BRACKET,
    SHELL_ESC_GOT_PARAM,
    SHELL_ESC_GOT_SS3
} mos_shell_esc_state_t;

static uint8_t shell_is_space(char ch);

/* 输出底层统一走这里，避免每个调用点重复判空。 */
/** @brief 通过已注册后端输出一段 Shell 原始字节。 */
static void shell_write_bytes(mos_shell_t *shell, const uint8_t *data, uint16_t len)
{
    if(shell == NULL || shell->output_fn == NULL || data == NULL || len == 0u)
    {
        return;
    }

    shell->output_fn(data, len);
}

/** @brief 向 Shell 输出零结尾字符串。 */
void mos_shell_write_str(mos_shell_t *shell, const char *str)
{
    if(str == NULL)
    {
        return;
    }

    shell_write_bytes(shell, (const uint8_t *)str, (uint16_t)strlen(str));
}

/** @brief 向 Shell 后端输出格式化文本。 */
void mos_shell_printf(mos_shell_t *shell, const char *fmt, ...)
{
    /* shell 输出栈缓冲，与 TX 缓冲等大，避免单次写入超过下游容量。 */
    char buf[MOS_SHELL_PRINTF_BUF_SIZE];
    va_list ap;
    int len;

    if(shell == NULL || shell->output_fn == NULL || fmt == NULL)
    {
        return;
    }

    va_start(ap, fmt);
    len = mos_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if(len == MOS_FMT_ERR_UNSUPPORTED)
    {
        shell_write_bytes(shell, (const uint8_t *)s_fmt_error,
                          (uint16_t)(sizeof(s_fmt_error) - 1u));
        return;
    }
    if(len == 0)
    {
        return;
    }

    if(len >= (int)sizeof(buf))
    {
        len = (int)sizeof(buf) - 1;
    }

    shell_write_bytes(shell, (const uint8_t *)buf, (uint16_t)len);
}

/** @brief 初始化 Shell 行缓冲、历史记录和输出后端。 */
bool mos_shell_init(mos_shell_t *shell, mos_shell_output_fn_t output_fn)
{
    if(shell == NULL)
    {
        return false;
    }

    memset(shell, 0, sizeof(*shell));
    shell->output_fn = output_fn;
    shell->prompt = s_default_prompt;
    shell->echo = 1u;
    shell->esc_state = SHELL_ESC_IDLE;
    return true;
}

/* 绑定应用层自定义命令表。内建命令始终可用，不需要重复注册。 */
/** @brief 绑定应用命令表及传递给命令处理器的用户上下文。 */
void mos_shell_bind(mos_shell_t *shell, const mos_shell_cmd_t *cmds, uint8_t cmd_count,
                    void *user)
{
    if(shell == NULL)
    {
        return;
    }

    shell->cmds = cmds;
    shell->cmd_count = cmd_count;
    shell->user = user;
}

/** @brief 替换 Shell 使用的字节输出回调。 */
void mos_shell_set_output(mos_shell_t *shell, mos_shell_output_fn_t output_fn)
{
    if(shell == NULL)
    {
        return;
    }

    shell->output_fn = output_fn;
}

/** @brief 追加一组命令：挂到命令组链尾，保持添加顺序；group 须由调用方静态持有。 */
bool mos_shell_add_cmds(mos_shell_t *shell, mos_shell_cmd_group_t *group)
{
    mos_shell_cmd_group_t **link;

    if(shell == NULL || group == NULL || group->cmds == NULL || group->cmd_count == 0u)
    {
        return false;
    }

    for(link = &shell->groups; *link != NULL; link = &(*link)->next)
    {
        if(*link == group)
        {
            return false;
        }
    }
    group->next = NULL;
    *link = group;
    return true;
}

/** @brief 返回当前 handler 的上下文：组→group->ctx，bind→user，内建→NULL。 */
void *mos_shell_cmd_ctx(const mos_shell_t *shell)
{
    return (shell != NULL) ? shell->cur_ctx : NULL;
}

/** @brief 设置 Shell 提示符字符串。 */
void mos_shell_set_prompt(mos_shell_t *shell, const char *prompt)
{
    if(shell == NULL)
    {
        return;
    }

    shell->prompt = (prompt != NULL && prompt[0] != '\0') ? prompt : s_default_prompt;
}

/** @brief 启用或关闭输入字符回显。 */
void mos_shell_set_echo(mos_shell_t *shell, uint8_t enable)
{
    if(shell == NULL)
    {
        return;
    }

    shell->echo = enable ? 1u : 0u;
}

/** @brief 返回 Shell 当前是否启用输入回显。 */
uint8_t mos_shell_get_echo(const mos_shell_t *shell)
{
    return (shell == NULL) ? 0u : shell->echo;
}

/** @brief 输出当前 Shell 提示符。 */
void mos_shell_prompt(mos_shell_t *shell)
{
    if(shell == NULL)
    {
        return;
    }

    mos_shell_write_str(shell, shell->prompt);
}

/** @brief 判断字节是否属于 Shell 可接受的可打印 ASCII 字符。 */
static uint8_t shell_is_printable_char(uint8_t ch)
{
    return (uint8_t)((ch >= 0x20u && ch <= 0x7Eu) ? 1u : 0u);
}

/** @brief 判断字符是否为命令行参数分隔空白。 */
static uint8_t shell_is_space(char ch)
{
    return (uint8_t)((ch == ' ') || (ch == '\t'));
}

/** @brief 清除终端当前行并按缓冲区和光标位置重绘。 */
static void shell_redraw_line(mos_shell_t *shell)
{
    uint8_t i;

    if(shell == NULL || shell->echo == 0u)
    {
        return;
    }

    mos_shell_write_str(shell, "\r");
    mos_shell_write_str(shell, shell->prompt);
    shell_write_bytes(shell, shell->line, shell->len);
    mos_shell_write_str(shell, "\033[K");

    for(i = shell->cursor_pos; i < shell->len; i++)
    {
        mos_shell_write_str(shell, "\b");
    }
}

/** @brief 将行编辑光标向左移动一个字符。 */
static void shell_cursor_left(mos_shell_t *shell)
{
    if(shell == NULL || shell->cursor_pos == 0u)
    {
        return;
    }

    shell->cursor_pos--;

    if(shell->echo != 0u)
    {
        mos_shell_write_str(shell, "\033[D");
    }
}

/** @brief 将行编辑光标向右移动一个字符。 */
static void shell_cursor_right(mos_shell_t *shell)
{
    if(shell == NULL || shell->cursor_pos >= shell->len)
    {
        return;
    }

    shell->cursor_pos++;

    if(shell->echo != 0u)
    {
        mos_shell_write_str(shell, "\033[C");
    }
}

/** @brief 将非空且非重复命令保存到循环历史记录。 */
static void shell_history_push(mos_shell_t *shell, const char *line)
{
#if MOS_SHELL_HISTORY_DEPTH > 0u
    uint8_t slot;
    size_t len;

    if(shell == NULL || line == NULL || line[0] == '\0')
    {
        return;
    }

    len = strlen(line);
    if(len >= MOS_SHELL_LINE_SIZE)
    {
        len = MOS_SHELL_LINE_SIZE - 1u;
    }

    if(shell->hist_count > 0u)
    {
        uint8_t newest = (uint8_t)((shell->hist_head + shell->hist_count - 1u) % MOS_SHELL_HISTORY_DEPTH);

        if(strncmp((const char *)shell->history[newest], line, len) == 0 &&
           shell->history[newest][len] == '\0')
        {
            shell->hist_browse = 0u;
            shell->hist_draft_valid = 0u;
            return;
        }
    }

    if(shell->hist_count < MOS_SHELL_HISTORY_DEPTH)
    {
        slot = (uint8_t)((shell->hist_head + shell->hist_count) % MOS_SHELL_HISTORY_DEPTH);
        shell->hist_count++;
    }
    else
    {
        slot = shell->hist_head;
        shell->hist_head = (uint8_t)((shell->hist_head + 1u) % MOS_SHELL_HISTORY_DEPTH);
    }

    memcpy(shell->history[slot], line, len);
    shell->history[slot][len] = '\0';
    shell->hist_browse = 0u;
    shell->hist_draft_valid = 0u;
#else
    (void)shell;
    (void)line;
#endif
}

#if MOS_SHELL_HISTORY_DEPTH > 0u
/** @brief 按浏览索引返回对应的历史命令。 */
static const char *shell_history_entry(const mos_shell_t *shell, uint8_t browse_index)
{
    uint8_t slot;

    if(shell == NULL || browse_index == 0u || browse_index > shell->hist_count)
    {
        return NULL;
    }

    slot = (uint8_t)((shell->hist_head + shell->hist_count - browse_index) % MOS_SHELL_HISTORY_DEPTH);
    return (const char *)shell->history[slot];
}

/** @brief 用指定历史文本替换当前编辑行并重绘。 */
static void shell_history_show(mos_shell_t *shell, const char *text)
{
    size_t len;

    if(shell == NULL)
    {
        return;
    }

    if(text == NULL)
    {
        shell->line[0] = '\0';
        shell->len = 0u;
        shell->cursor_pos = 0u;
    }
    else
    {
        len = strlen(text);
        if(len >= MOS_SHELL_LINE_SIZE)
        {
            len = MOS_SHELL_LINE_SIZE - 1u;
        }

        memcpy(shell->line, text, len);
        shell->line[len] = '\0';
        shell->len = (uint8_t)len;
        shell->cursor_pos = shell->len;
    }

    shell_redraw_line(shell);
}
#endif

/** @brief 按方向在命令历史中前后浏览。 */
static void shell_history_browse(mos_shell_t *shell, int8_t direction)
{
#if MOS_SHELL_HISTORY_DEPTH > 0u
    const char *entry;

    if(shell == NULL || shell->hist_count == 0u || direction == 0)
    {
        return;
    }

    if(direction > 0)
    {
        if(shell->hist_browse == 0u)
        {
            if(shell->len > 0u)
            {
                memcpy(shell->hist_draft, shell->line, shell->len);
                shell->hist_draft[shell->len] = '\0';
                shell->hist_draft_valid = 1u;
            }
            else
            {
                shell->hist_draft_valid = 0u;
            }

            shell->hist_browse = 1u;
        }
        else if(shell->hist_browse < shell->hist_count)
        {
            shell->hist_browse++;
        }
        else
        {
            return;
        }

        entry = shell_history_entry(shell, shell->hist_browse);
        shell_history_show(shell, entry);
        return;
    }

    if(shell->hist_browse == 0u)
    {
        return;
    }

    if(shell->hist_browse > 1u)
    {
        shell->hist_browse--;
        entry = shell_history_entry(shell, shell->hist_browse);
        shell_history_show(shell, entry);
        return;
    }

    shell->hist_browse = 0u;
    if(shell->hist_draft_valid != 0u)
    {
        shell_history_show(shell, (const char *)shell->hist_draft);
        shell->hist_draft_valid = 0u;
    }
    else
    {
        shell_history_show(shell, NULL);
    }
#else
    (void)shell;
    (void)direction;
#endif
}

/** @brief 退出历史浏览，丢弃草稿并继续编辑当前行。 */
static void shell_history_leave_browse(mos_shell_t *shell)
{
#if MOS_SHELL_HISTORY_DEPTH > 0u
    if(shell == NULL || shell->hist_browse == 0u)
    {
        return;
    }

    shell->hist_browse = 0u;
    shell->hist_draft_valid = 0u;
#else
    (void)shell;
#endif
}

/** @brief 在当前光标处插入字符并更新终端显示。 */
static void shell_line_insert_char(mos_shell_t *shell, uint8_t ch)
{
    if(shell == NULL || shell->len >= (MOS_SHELL_LINE_SIZE - 1u))
    {
        return;
    }

    shell_history_leave_browse(shell);

    if(shell->cursor_pos < shell->len)
    {
        memmove(&shell->line[shell->cursor_pos + 1u],
                &shell->line[shell->cursor_pos],
                (size_t)(shell->len - shell->cursor_pos));
    }

    shell->line[shell->cursor_pos] = ch;
    shell->cursor_pos++;
    shell->len++;
    shell->line[shell->len] = '\0';

    if(shell->echo != 0u)
    {
        shell_redraw_line(shell);
    }
}

/** @brief 删除光标左侧字符并更新终端显示。 */
static void shell_line_backspace(mos_shell_t *shell)
{
    if(shell == NULL || shell->cursor_pos == 0u)
    {
        return;
    }

    shell_history_leave_browse(shell);

    shell->cursor_pos--;

    if(shell->cursor_pos < shell->len)
    {
        memmove(&shell->line[shell->cursor_pos],
                &shell->line[shell->cursor_pos + 1u],
                (size_t)(shell->len - shell->cursor_pos - 1u));
    }

    shell->len--;
    shell->line[shell->len] = '\0';

    if(shell->echo != 0u)
    {
        shell_redraw_line(shell);
    }
}

/* 不区分大小写比较，便于接受 on/off、INFO/debug 这类输入。 */
/** @brief 对两个 ASCII 字符串执行不区分大小写的相等比较。 */
static int shell_str_ieq(const char *a, const char *b)
{
    unsigned char ca;
    unsigned char cb;

    if(a == NULL || b == NULL)
    {
        return 0;
    }

    while((*a != '\0') && (*b != '\0'))
    {
        ca = (unsigned char)tolower((unsigned char) * a);
        cb = (unsigned char)tolower((unsigned char) * b);

        if(ca != cb)
        {
            return 0;
        }

        a++;
        b++;
    }

    return (*a == '\0') && (*b == '\0');
}

/** @brief 将常见开关文本解析为布尔值。 */
static uint8_t shell_parse_bool(const char *str, uint8_t *value)
{
    if(str == NULL || value == NULL)
    {
        return 0u;
    }

    if((strcmp(str, "0") == 0) || shell_str_ieq(str, "off") || shell_str_ieq(str, "false"))
    {
        *value = 0u;
        return 1u;
    }

    if((strcmp(str, "1") == 0) || shell_str_ieq(str, "on") || shell_str_ieq(str, "true"))
    {
        *value = 1u;
        return 1u;
    }

    return 0u;
}

/* 解析日志等级名称或 0..4 数字；非法输入不修改输出值。 */
#if MOS_SHELL_ENABLE_LOG
static uint8_t shell_parse_level(const char *str, uint8_t *level)
{
    if(str == NULL || level == NULL)
    {
        return 0u;
    }

    if(shell_str_ieq(str, "off") || (strcmp(str, "0") == 0))
    {
        *level = MOS_LOG_LEVEL_OFF;
        return 1u;
    }

    if(shell_str_ieq(str, "error") || (strcmp(str, "1") == 0))
    {
        *level = MOS_LOG_LEVEL_ERROR;
        return 1u;
    }

    if(shell_str_ieq(str, "warn") || (strcmp(str, "2") == 0))
    {
        *level = MOS_LOG_LEVEL_WARN;
        return 1u;
    }

    if(shell_str_ieq(str, "info") || (strcmp(str, "3") == 0))
    {
        *level = MOS_LOG_LEVEL_INFO;
        return 1u;
    }

    if(shell_str_ieq(str, "debug") || (strcmp(str, "4") == 0))
    {
        *level = MOS_LOG_LEVEL_DEBUG;
        return 1u;
    }

    return 0u;
}
#endif

/* 按 strtoul 的 base-0 规则严格解析无符号 32 位整数，拒绝空白、正负号、空串与溢出。 */
#if MOS_SHELL_ENABLE_AO || MOS_SHELL_ENABLE_PUBSUB || MOS_SHELL_ENABLE_PROF
static int shell_parse_u32_arg(const char *str, uint32_t *value)
{
    char *end = NULL;
    unsigned long v;

    if(str == NULL || value == NULL || str[0] == '\0' ||
       shell_is_space(str[0]) || str[0] == '+' || str[0] == '-')
    {
        return 0;
    }

    errno = 0;
    v = strtoul(str, &end, 0);

    if(errno == ERANGE || end == NULL || end == str ||
       *end != '\0' || v > (unsigned long)UINT32_MAX)
    {
        return 0;
    }

    *value = (uint32_t)v;
    return 1;
}
#endif

/** @brief 原地按空白拆分命令行，不处理引号或转义。 */
int mos_shell_parse_args(char *line, char **argv, int max_args)
{
    int argc = 0;

    if(line == NULL || argv == NULL || max_args <= 0)
    {
        return 0;
    }

    while(*line != '\0')
    {
        /* 原地把空白字符改为 '\0'，避免二次分配参数数组。 */
        while(shell_is_space(*line))
        {
            line++;
        }

        if(*line == '\0')
        {
            break;
        }

        if(argc >= max_args)
        {
            break;
        }

        argv[argc++] = line;

        while((*line != '\0') && !shell_is_space(*line))
        {
            line++;
        }

        if(*line == '\0')
        {
            break;
        }

        *line++ = '\0';
    }

    return argc;
}

#if MOS_SHELL_ENABLE_STATS
/* stats 命令统一从快照接口取值，避免直接暴露内部计数器。 */
/** @brief 输出 MOS 调度器累计运行统计。 */
static void shell_print_stats(mos_shell_t *shell)
{
    mos_stats_t stats;
    mos_stats_snapshot(&stats);
    mos_shell_printf(shell,
                     "post_ok=%lu post_fail=%lu dispatch=%lu isr_overflow=%lu\r\n",
                     (unsigned long)stats.post_ok_count,
                     (unsigned long)stats.post_fail_count,
                     (unsigned long)stats.dispatch_count,
                     (unsigned long)stats.isr_overflow_count);
    mos_shell_printf(shell,
                     "timer_arm=%lu timer_cancel=%lu timer_fire=%lu timer_drop=%lu hsm=%lu idle=%lu\r\n",
                     (unsigned long)stats.timer_arm_count,
                     (unsigned long)stats.timer_cancel_count,
                     (unsigned long)stats.timer_fire_count,
                     (unsigned long)stats.timer_drop_count,
                     (unsigned long)stats.hsm_transition_count,
                     (unsigned long)stats.idle_count);
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    mos_shell_printf(shell,
                     "activate=%lu sched_lock=%lu\r\n",
                     (unsigned long)stats.activate_count,
                     (unsigned long)stats.sched_lock_count);
#endif
}
#endif

static int shell_cmd_help(mos_shell_t *shell, int argc, char **argv);
#if MOS_SHELL_ENABLE_LOG
static int shell_cmd_log(mos_shell_t *shell, int argc, char **argv);
#endif
#if MOS_SHELL_ENABLE_STATS
static int shell_cmd_stats(mos_shell_t *shell, int argc, char **argv);
#endif
#if MOS_SHELL_ENABLE_PROF
static int shell_cmd_prof(mos_shell_t *shell, int argc, char **argv);
#endif
#if MOS_SHELL_ENABLE_AO
static int shell_cmd_ao(mos_shell_t *shell, int argc, char **argv);
#endif
#if MOS_SHELL_ENABLE_TIMER
static int shell_cmd_timer(mos_shell_t *shell, int argc, char **argv);
#endif
#if MOS_SHELL_ENABLE_PUBSUB
static int shell_cmd_pubsub(mos_shell_t *shell, int argc, char **argv);
#endif
static int shell_cmd_echo(mos_shell_t *shell, int argc, char **argv);
static int shell_cmd_clear(mos_shell_t *shell, int argc, char **argv);
#if MOS_SHELL_ENABLE_RESET
static int shell_cmd_reset(mos_shell_t *shell, int argc, char **argv);
#endif

static const mos_shell_cmd_t s_builtin_cmds[] =
{
    { "help",  "help [cmd]",           "List commands or show command help", shell_cmd_help  },
#if MOS_SHELL_ENABLE_LOG
    { "log",   "log [off|error|warn|info|debug|0..4]", "Get or set log level", shell_cmd_log   },
#endif
#if MOS_SHELL_ENABLE_STATS
    { "stats", "stats [reset]",        "Print or reset runtime statistics", shell_cmd_stats },
#endif
#if MOS_SHELL_ENABLE_PROF
    { "prof",  "prof [reset|overrun|threshold [us]]",
      "Print/reset AO RTC timing or overrun samples", shell_cmd_prof },
#endif
#if MOS_SHELL_ENABLE_AO
    { "ao",    "ao [index]",           "Print active object state", shell_cmd_ao },
#endif
#if MOS_SHELL_ENABLE_TIMER
    { "timer", "timer",                "Print software timer state", shell_cmd_timer },
#endif
#if MOS_SHELL_ENABLE_PUBSUB
    { "pubsub", "pubsub [topic]",       "Print topic subscriptions", shell_cmd_pubsub },
#endif
    { "echo",  "echo [0|1]",           "Enable or disable local echo", shell_cmd_echo  },
    { "clear", "clear",                "Clear terminal", shell_cmd_clear },
#if MOS_SHELL_ENABLE_RESET
    { "reset", "reset",                "Reset the controller", shell_cmd_reset },
#endif
};

/** @brief 收集名称匹配给定前缀的内建和应用命令。 */
static uint8_t shell_collect_matches(const mos_shell_t *shell,
                                     const char *prefix,
                                     const mos_shell_cmd_t **matches,
                                     uint8_t max_matches)
{
    uint8_t count = 0u;
    uint8_t i;
    size_t prefix_len;

    if(shell == NULL || prefix == NULL || matches == NULL || max_matches == 0u)
    {
        return 0u;
    }

    prefix_len = strlen(prefix);

    for(i = 0u; i < (uint8_t)(sizeof(s_builtin_cmds) / sizeof(s_builtin_cmds[0])) && count < max_matches; i++)
    {
        if(strncmp(s_builtin_cmds[i].name, prefix, prefix_len) == 0)
        {
            matches[count++] = &s_builtin_cmds[i];
        }
    }

    if(shell->cmds != NULL)
    {
        for(i = 0u; i < shell->cmd_count && count < max_matches; i++)
        {
            if(shell->cmds[i].name != NULL &&
                    strncmp(shell->cmds[i].name, prefix, prefix_len) == 0)
            {
                matches[count++] = &shell->cmds[i];
            }
        }
    }

    {
        const mos_shell_cmd_group_t *g;

        for(g = shell->groups; g != NULL; g = g->next)
        {
            for(i = 0u; i < g->cmd_count && count < max_matches; i++)
            {
                if(g->cmds[i].name != NULL &&
                   strncmp(g->cmds[i].name, prefix, prefix_len) == 0)
                {
                    matches[count++] = &g->cmds[i];
                }
            }
        }
    }

    return count;
}

/** @brief 用文本替换当前行的第一个 token，保留其后参数。 */
static uint8_t shell_replace_first_token(mos_shell_t *shell, uint8_t token_end,
                                         const char *text, uint8_t text_len)
{
    uint8_t tail_len;
    uint16_t new_len;

    if(shell == NULL || text == NULL || token_end > shell->len)
    {
        return 0u;
    }

    tail_len = (uint8_t)(shell->len - token_end);
    new_len = (uint16_t)text_len + (uint16_t)tail_len;
    if(new_len >= MOS_SHELL_LINE_SIZE)
    {
        return 0u;
    }

    if(tail_len > 0u)
    {
        memmove(&shell->line[text_len], &shell->line[token_end], (size_t)tail_len);
    }

    memcpy(shell->line, text, (size_t)text_len);
    shell->len = (uint8_t)new_len;
    shell->cursor_pos = text_len;
    shell->line[shell->len] = '\0';
    return 1u;
}

/** @brief 执行命令名补全或列出多个候选项。 */
static void shell_handle_tab(mos_shell_t *shell)
{
    const mos_shell_cmd_t *matches[16];
    char prefix[MOS_SHELL_LINE_SIZE];
    uint8_t match_count;
    uint8_t prefix_len = 0u;
    uint8_t token_end;
    size_t common_len;
    uint8_t i;

    if(shell == NULL || shell->cursor_pos == 0u)
    {
        return;
    }

    shell_history_leave_browse(shell);

    while(prefix_len < shell->cursor_pos &&
            !shell_is_space((char)shell->line[prefix_len]))
    {
        prefix[prefix_len] = (char)shell->line[prefix_len];
        prefix_len++;
    }

    if(prefix_len != shell->cursor_pos)
    {
        return;
    }

    token_end = prefix_len;
    while(token_end < shell->len &&
            !shell_is_space((char)shell->line[token_end]))
    {
        token_end++;
    }

    prefix[prefix_len] = '\0';
    match_count = shell_collect_matches(shell, prefix, matches, (uint8_t)(sizeof(matches) / sizeof(matches[0])));

    if(match_count == 0u)
    {
        return;
    }

    if(match_count == 1u)
    {
        size_t name_len = strlen(matches[0]->name);

        if((name_len < MOS_SHELL_LINE_SIZE) &&
           (shell_replace_first_token(shell, token_end, matches[0]->name, (uint8_t)name_len) != 0u))
        {
            shell_redraw_line(shell);
        }

        return;
    }

    common_len = prefix_len;

    while((common_len < (size_t)MOS_SHELL_LINE_SIZE) &&
          (matches[0]->name[common_len] != '\0'))
    {
        char c = matches[0]->name[common_len];
        uint8_t same = 1u;

        for(i = 1u; i < match_count; i++)
        {
            if(matches[i]->name[common_len] != c)
            {
                same = 0u;
                break;
            }
        }

        if(same == 0u)
        {
            break;
        }

        common_len++;
    }

    if(common_len > prefix_len && common_len < MOS_SHELL_LINE_SIZE)
    {
        memcpy(prefix, matches[0]->name, (size_t)common_len);
        prefix[common_len] = '\0';
        (void)shell_replace_first_token(shell, token_end, prefix, (uint8_t)common_len);
    }

    if(shell->echo != 0u)
    {
        mos_shell_write_str(shell, "\r\n");

        for(i = 0u; i < match_count; i++)
        {
            mos_shell_printf(shell, "%s\r\n", matches[i]->name);
        }

        shell_redraw_line(shell);
    }
}

/* 内建命令优先级高于应用层自定义命令，避免重名覆盖基础诊断功能。 */
/** @brief 按名称查找 Shell 内建命令。 */
static const mos_shell_cmd_t *shell_find_builtin(const char *name)
{
    uint8_t i;

    if(name == NULL)
    {
        return NULL;
    }

    for(i = 0u; i < (uint8_t)(sizeof(s_builtin_cmds) / sizeof(s_builtin_cmds[0])); i++)
    {
        if(strcmp(s_builtin_cmds[i].name, name) == 0)
        {
            return &s_builtin_cmds[i];
        }
    }

    return NULL;
}

/** @brief 按“内建 → bind 表 → 各命令组（按添加顺序）”查找命令，并通过 ctx_out 返回绑定上下文。 */
static const mos_shell_cmd_t *shell_lookup(const mos_shell_t *shell, const char *name,
                                           void **ctx_out)
{
    const mos_shell_cmd_t *builtin = shell_find_builtin(name);
    const mos_shell_cmd_group_t *g;
    uint8_t i;

    if(ctx_out != NULL)
    {
        *ctx_out = NULL;
    }
    if(builtin != NULL)
    {
        return builtin;
    }
    for(i = 0u; (shell->cmds != NULL) && (i < shell->cmd_count); i++)
    {
        if((shell->cmds[i].name != NULL) && (strcmp(shell->cmds[i].name, name) == 0))
        {
            if(ctx_out != NULL)
            {
                *ctx_out = shell->user;
            }
            return &shell->cmds[i];
        }
    }
    for(g = shell->groups; g != NULL; g = g->next)
    {
        for(i = 0u; i < g->cmd_count; i++)
        {
            if((g->cmds[i].name != NULL) && (strcmp(g->cmds[i].name, name) == 0))
            {
                if(ctx_out != NULL)
                {
                    *ctx_out = g->ctx;
                }
                return &g->cmds[i];
            }
        }
    }
    return NULL;
}

/** @brief 按优先级查找内建命令、bind 表命令或命令组命令。 */
const mos_shell_cmd_t *mos_shell_find_cmd(const mos_shell_t *shell, const char *name)
{
    if(shell == NULL || name == NULL)
    {
        return shell_find_builtin(name);
    }
    return shell_lookup(shell, name, NULL);
}

/* help 支持“总览”与“单命令帮助”两种形式。 */
/** @brief 输出全部命令列表或指定命令的帮助信息。 */
static void shell_print_help(mos_shell_t *shell, const char *name)
{
    uint8_t i;

    if(name == NULL || name[0] == '\0')
    {
        for(i = 0u; i < (uint8_t)(sizeof(s_builtin_cmds) / sizeof(s_builtin_cmds[0])); i++)
        {
            if(s_builtin_cmds[i].name != NULL)
            {
                mos_shell_printf(shell, "%s\r\n", s_builtin_cmds[i].name);
            }
        }

        if(shell != NULL && shell->cmds != NULL)
        {
            for(i = 0u; i < shell->cmd_count; i++)
            {
                if(shell->cmds[i].name != NULL)
                {
                    mos_shell_printf(shell, "%s\r\n", shell->cmds[i].name);
                }
            }
        }

        /* 与查找/补全一致：mos_shell_add_cmds() 挂上的命令组也要列出来。 */
        if(shell != NULL)
        {
            const mos_shell_cmd_group_t *g;

            for(g = shell->groups; g != NULL; g = g->next)
            {
                for(i = 0u; i < g->cmd_count; i++)
                {
                    if(g->cmds != NULL && g->cmds[i].name != NULL)
                    {
                        mos_shell_printf(shell, "%s\r\n", g->cmds[i].name);
                    }
                }
            }
        }

        return;
    }

    {
        const mos_shell_cmd_t *cmd = mos_shell_find_cmd(shell, name);

        if(cmd == NULL)
        {
            mos_shell_printf(shell, "unknown command: %s\r\n", name);
            return;
        }

        if(cmd->usage != NULL)
        {
            mos_shell_printf(shell, "%s\r\n", cmd->usage);
        }

        if(cmd->help != NULL)
        {
            mos_shell_printf(shell, "%s\r\n", cmd->help);
        }
    }
}

/** @brief 实现 help 内建命令。 */
static int shell_cmd_help(mos_shell_t *shell, int argc, char **argv)
{
    shell_print_help(shell, (argc > 1) ? argv[1] : NULL);
    return 0;
}

#if MOS_SHELL_ENABLE_LOG
/* log 命令只负责等级控制，真正输出仍由 mos_log 模块完成。 */
/** @brief 实现日志级别查询和设置命令。 */
static int shell_cmd_log(mos_shell_t *shell, int argc, char **argv)
{
    uint8_t level;

    if(argc == 1)
    {
        mos_shell_printf(shell, "log=%u\r\n", (unsigned)mos_log_get_level());
        return 0;
    }

    if(!shell_parse_level(argv[1], &level))
    {
        mos_shell_write_str(shell, "log level: off/error/warn/info/debug\r\n");
        return -1;
    }

    mos_log_set_level(level);
    mos_shell_printf(shell, "log=%u\r\n", (unsigned)level);
    return 0;
}
#endif

#if MOS_SHELL_ENABLE_STATS
/** @brief 实现 MOS 调度统计查询与清零命令。 */
static int shell_cmd_stats(mos_shell_t *shell, int argc, char **argv)
{
    if((argc > 1) && shell_str_ieq(argv[1], "reset"))
    {
        mos_stats_reset();
        mos_shell_write_str(shell, "stats reset\r\n");
        return 0;
    }

    shell_print_stats(shell);
    return 0;
}
#endif

#if MOS_SHELL_ENABLE_PROF
/** @brief 输出各 AO 的 RTC 耗时聚合。 */
static void shell_print_prof(mos_shell_t *shell)
{
    /* 静态快照缓冲（Shell 仅在单任务上下文执行），避免大配置下栈溢出。 */
    static mos_prof_ao_stats_t stats[MOS_MAX_AO + 1u];
    mos_ao_snapshot_t info;
    uint8_t ao_count = mos_ao_count();
    uint8_t i;

    mos_prof_ao_snapshot(stats);
    mos_shell_printf(shell, "threshold_us=%lu\r\n",
                     (unsigned long)mos_prof_get_threshold_us());

    for(i = 0u; i < ao_count; i++)
    {
        const mos_prof_ao_stats_t *st;

        if(!mos_ao_snapshot(i, &info) ||
           (info.prio == 0u) || (info.prio > MOS_MAX_AO))
        {
            continue;
        }

        st = &stats[info.prio];
        mos_shell_printf(shell,
                         "prio=%u name=%s count=%lu sum_us=%lu max_us=%lu max_sig=%u\r\n",
                         (unsigned)info.prio,
                         (info.name != NULL) ? info.name : "-",
                         (unsigned long)st->count,
                         (unsigned long)st->sum_us,
                         (unsigned long)st->max_us,
                         (unsigned)st->max_sig);
    }
}

/** @brief 输出超阈值样本（从旧到新）。 */
static void shell_print_prof_overrun(mos_shell_t *shell)
{
    /* 静态快照缓冲（Shell 仅在单任务上下文执行），避免大配置下栈溢出。 */
    static mos_prof_sample_t samples[MOS_PROF_OVERRUN_DEPTH];
    uint8_t n;
    uint8_t i;

    n = mos_prof_overrun_copy(samples, MOS_PROF_OVERRUN_DEPTH);
    mos_shell_printf(shell, "overrun_count=%u threshold_us=%lu\r\n",
                     (unsigned)n,
                     (unsigned long)mos_prof_get_threshold_us());
    for(i = 0u; i < n; i++)
    {
        mos_shell_printf(shell,
                         "[%u] ao=%u sig=%u us=%lu\r\n",
                         (unsigned)i,
                         (unsigned)samples[i].ao,
                         (unsigned)samples[i].sig,
                         (unsigned long)samples[i].us);
    }
}

/** @brief 实现事件 RTC 耗时剖析查询/清零/阈值配置。 */
static int shell_cmd_prof(mos_shell_t *shell, int argc, char **argv)
{
    if(argc <= 1)
    {
        shell_print_prof(shell);
        return 0;
    }

    if(shell_str_ieq(argv[1], "reset"))
    {
        mos_prof_reset();
        mos_shell_write_str(shell, "prof reset\r\n");
        return 0;
    }

    if(shell_str_ieq(argv[1], "overrun"))
    {
        shell_print_prof_overrun(shell);
        return 0;
    }

    if(shell_str_ieq(argv[1], "threshold"))
    {
        uint32_t us;

        if(argc == 2)
        {
            mos_shell_printf(shell, "threshold_us=%lu\r\n",
                             (unsigned long)mos_prof_get_threshold_us());
            return 0;
        }
        if((argc == 3) && shell_parse_u32_arg(argv[2], &us))
        {
            mos_prof_set_threshold_us(us);
            mos_shell_printf(shell, "threshold_us=%lu\r\n",
                             (unsigned long)mos_prof_get_threshold_us());
            return 0;
        }
    }

    mos_shell_write_str(shell, "prof [reset|overrun|threshold [us]]\r\n");
    return -1;
}
#endif

#if MOS_SHELL_ENABLE_AO
/* 输出 AO 运行态信息（按优先级从高到低），便于观察队列深度、启动状态和当前状态。 */
/** @brief 输出活动对象队列、优先级和运行统计。 */
static int shell_cmd_ao(mos_shell_t *shell, int argc, char **argv)
{
    mos_ao_snapshot_t info;
    uint32_t index = 0u;
    uint8_t ao_count = mos_ao_count();
    uint8_t i;
    uint8_t begin = 0u;
    uint8_t end = ao_count;

    if(argc > 1)
    {
        if(!shell_parse_u32_arg(argv[1], &index) || index >= end)
        {
            mos_shell_write_str(shell, "ao [index]\r\n");
            return -1;
        }

        begin = (uint8_t)index;
        end = (uint8_t)(index + 1u);
    }

    mos_shell_printf(shell, "ao_count=%u now_ms=%lu\r\n",
                     (unsigned)ao_count,
                     (unsigned long)mos_now_ms());

    for(i = begin; i < end; i++)
    {
        if(!mos_ao_snapshot(i, &info))
        {
            continue;
        }

        mos_shell_printf(shell,
                         "[%u] name=%s prio=%u pthre=%u started=%u q=%u state=%u\r\n",
                         (unsigned)i,
                         (info.name != NULL) ? info.name : "-",
                         (unsigned)info.prio,
                         (unsigned)info.pthre,
                         (unsigned)info.started,
                         (unsigned)info.queue_count,
                         (unsigned)info.state);
    }

    return 0;
}
#endif

#if MOS_SHELL_ENABLE_TIMER
/** @brief 输出当前活动软件定时器数量。 */
static int shell_cmd_timer(mos_shell_t *shell, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    mos_shell_printf(shell, "now_ms=%lu active_timers=%u\r\n",
                     (unsigned long)mos_now_ms(),
                     (unsigned)mos_timer_active_count());
    return 0;
}
#endif

#if MOS_SHELL_ENABLE_PUBSUB
/* 打印每个 topic 当前有哪些 AO 已订阅。 */
/** @brief 输出主题订阅统计或指定主题的订阅关系。 */
static int shell_cmd_pubsub(mos_shell_t *shell, int argc, char **argv)
{
    mos_ao_snapshot_t info;
    uint8_t ao_count = mos_ao_count();
    uint32_t topic = 0u;
    uint8_t t_begin = 0u;
    uint8_t t_end = mos_topic_count();
    uint8_t t;

    if(argc > 1)
    {
        if(!shell_parse_u32_arg(argv[1], &topic) || topic >= t_end)
        {
            mos_shell_write_str(shell, "pubsub [topic]\r\n");
            return -1;
        }

        t_begin = (uint8_t)topic;
        t_end = (uint8_t)(topic + 1u);
    }

    for(t = t_begin; t < t_end; t++)
    {
        uint8_t i;
        mos_shell_printf(shell, "topic[%u]:", (unsigned)t);

        for(i = 0u; i < ao_count; i++)
        {
            if(mos_ao_snapshot(i, &info) && mos_topic_is_subscribed(t, info.prio))
            {
                mos_shell_printf(shell, " %s", (info.name != NULL) ? info.name : "-");
            }
        }

        mos_shell_write_str(shell, "\r\n");
    }

    return 0;
}
#endif

/** @brief 查询或切换 Shell 输入回显。 */
static int shell_cmd_echo(mos_shell_t *shell, int argc, char **argv)
{
    uint8_t enable;

    if(argc == 1)
    {
        mos_shell_printf(shell, "echo=%u\r\n", shell->echo);
        return 0;
    }

    if(!shell_parse_bool(argv[1], &enable))
    {
        mos_shell_write_str(shell, "echo 0|1|on|off\r\n");
        return -1;
    }

    mos_shell_set_echo(shell, enable != 0u);
    mos_shell_printf(shell, "echo=%u\r\n", shell->echo);
    return 0;
}

/* 常见串口终端都支持 ANSI 清屏序列。 */
/** @brief 发送 ANSI 序列清屏并重置光标。 */
static int shell_cmd_clear(mos_shell_t *shell, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    mos_shell_write_str(shell, "\033[2J\033[H");
    return 0;
}

#if MOS_SHELL_ENABLE_RESET
/** @brief 直接调用 CMSIS 实现复位，不输出确认文本。 */
static int shell_cmd_reset(mos_shell_t *shell, int argc, char **argv)
{
    (void)shell;
    (void)argc;
    (void)argv;
    NVIC_SystemReset();
    return 0;
}
#endif

/** @brief 解析并同步执行一条完整 Shell 命令行。 */
bool mos_shell_exec_line(mos_shell_t *shell, const char *line)
{
    /* 复制到临时缓冲后再解析，避免修改调用方传入的 const 字符串。 */
    char work[MOS_SHELL_LINE_SIZE];
    char *argv[MOS_SHELL_MAX_ARGS];
    int argc;
    const mos_shell_cmd_t *cmd;
    const char *nul;
    size_t line_len;
    void *cmd_ctx = NULL;
    void *prev_ctx;
    bool ok;

    if(shell == NULL || line == NULL)
    {
        return false;
    }

    nul = (const char *)memchr(line, '\0', sizeof(work));
    if(nul == NULL)
    {
        mos_shell_write_str(shell, "line too long\r\n");
        return false;
    }
    line_len = (size_t)(nul - line);
    memcpy(work, line, line_len + 1u);
    argc = mos_shell_parse_args(work, argv, (int)MOS_SHELL_MAX_ARGS);

    if(argc <= 0)
    {
        return false;
    }

    cmd = shell_lookup(shell, argv[0], &cmd_ctx);

    if(cmd == NULL)
    {
        mos_shell_printf(shell, "unknown command: %s\r\n", argv[0]);
        return false;
    }

    shell_history_push(shell, line);
    /* 保存并恢复 cur_ctx，支持命令回调内嵌套调用 mos_shell_exec_line。 */
    prev_ctx = shell->cur_ctx;
    shell->cur_ctx = cmd_ctx;
    ok = (cmd->handler != NULL) ? (cmd->handler(shell, argc, argv) == 0) : false;
    shell->cur_ctx = prev_ctx;
    return ok;
}

/** @brief 消费终端输入字节并处理编辑、历史、补全和命令执行。 */
void mos_shell_input(mos_shell_t *shell, const uint8_t *data, uint16_t len)
{
    uint16_t i;
    uint8_t ch;

    if(shell == NULL || data == NULL || len == 0u)
    {
        return;
    }

    for(i = 0u; i < len; i++)
    {
        ch = data[i];

        if(ch == 0x1Bu)
        {
            shell->esc_state = SHELL_ESC_GOT_ESC;
            continue;
        }

        if(shell->esc_state == SHELL_ESC_GOT_ESC)
        {
            if(ch == '[')
            {
                shell->esc_state = SHELL_ESC_GOT_BRACKET;
            }
            else if(ch == 'O')
            {
                shell->esc_state = SHELL_ESC_GOT_SS3;
            }
            else
            {
                shell->esc_state = SHELL_ESC_IDLE;
            }
            continue;
        }

        if((shell->esc_state == SHELL_ESC_GOT_BRACKET) ||
           (shell->esc_state == SHELL_ESC_GOT_SS3))
        {
            uint8_t is_csi = (shell->esc_state == SHELL_ESC_GOT_BRACKET) ? 1u : 0u;

            if(ch == 'A')
            {
                shell->esc_state = SHELL_ESC_IDLE;
                shell_history_browse(shell, 1);
                continue;
            }

            if(ch == 'B')
            {
                shell->esc_state = SHELL_ESC_IDLE;
                shell_history_browse(shell, -1);
                continue;
            }

            if(ch == 'C')
            {
                shell->esc_state = SHELL_ESC_IDLE;
                shell_cursor_right(shell);
                continue;
            }

            if(ch == 'D')
            {
                shell->esc_state = SHELL_ESC_IDLE;
                shell_cursor_left(shell);
                continue;
            }

            /* ECMA-48 CSI 参数字节 0x30..0x3F 与中间字节 0x20..0x2F。 */
            if((is_csi != 0u) && (ch >= 0x20u) && (ch <= 0x3Fu))
            {
                shell->esc_state = SHELL_ESC_GOT_PARAM;
            }
            else
            {
                shell->esc_state = SHELL_ESC_IDLE;
            }

            continue;
        }

        if(shell->esc_state == SHELL_ESC_GOT_PARAM)
        {
            if((ch >= 0x20u) && (ch <= 0x3Fu))
            {
                continue;
            }

            shell->esc_state = SHELL_ESC_IDLE;
            continue;
        }

        /* 兼容 CRLF：如果上一字节已经是 '\r'，则吞掉后续 '\n'。 */
        if((shell->last_cr != 0u) && (ch == '\n'))
        {
            shell->last_cr = 0u;
            continue;
        }

        /* 收到换行后执行整行命令，并重新输出提示符。 */
        if((ch == '\r') || (ch == '\n'))
        {
            shell->line[shell->len] = '\0';

            if(shell->echo != 0u)
            {
                mos_shell_write_str(shell, "\r\n");
            }

            (void)mos_shell_exec_line(shell, (char *)shell->line);
            shell->len = 0u;
            shell->cursor_pos = 0u;
            shell->line[0] = '\0';
            shell->last_cr = (ch == '\r') ? 1u : 0u;
            mos_shell_prompt(shell);
            continue;
        }

        shell->last_cr = 0u;

        /* 处理退格，保持本地回显与内部缓冲一致。 */
        if((ch == '\b') || (ch == 0x7Fu))
        {
            shell_line_backspace(shell);
            continue;
        }

        if(ch == '\t')
        {
            shell_handle_tab(shell);
            continue;
        }

        if(!shell_is_printable_char(ch))
        {
            continue;
        }

        shell_line_insert_char(shell, ch);
    }
}
