/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_SHELL_H
#define MOS_SHELL_H

/*
 * MOS 命令行调试壳
 *
 * 目标：
 * - 提供轻量串口命令行，不依赖动态内存
 * - help / echo / clear 始终内建，其余命令由 mos_conf.h 的 MOS_SHELL_ENABLE_* 按需编入
 * - prof 随 MOS_ENABLE_PROF / MOS_SHELL_ENABLE_PROF：打印 RTC 耗时聚合与超阈值样本
 * - 允许应用层附加自定义命令（bind 表或命令组链）；pool/ref 命令见 mos_shell_mem.h
 * - ↑/↓ 浏览历史命令，条数由 mos_conf.h 的 MOS_SHELL_HISTORY_DEPTH 配置
 * - printf 走 mos_fmt，与日志共用整数格式化，不链接 C 库浮点打印
 */

#include <stdbool.h>
#include <stdint.h>

#include "mos.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 行长、参数个数、printf 栈缓冲见 mos_conf.h 的 MOS_SHELL_* 宏。 */

struct mos_shell_s;
typedef struct mos_shell_s mos_shell_t;

/* 字节输出：通常绑定到串口发送或调试控制台。 */
typedef void (*mos_shell_output_fn_t)(const uint8_t *data, uint16_t len);
/* 命令处理函数：返回 0 表示执行成功。 */
typedef int (*mos_shell_cmd_fn_t)(mos_shell_t *shell, int argc, char **argv);
typedef struct mos_shell_cmd_s {
    const char      *name;     /* NUL 结尾命令名；调用方保持字符串有效 */
    const char      *usage;    /* NUL 结尾用法文本；可为 NULL */
    const char      *help;     /* NUL 结尾说明；可为 NULL */
    mos_shell_cmd_fn_t handler;/* 同步执行的命令处理器 */
} mos_shell_cmd_t;

/* 命令组：一组命令加各自的上下文，组对象由调用方静态持有并预先填好 cmds/cmd_count/ctx，
 * 通过 mos_shell_add_cmds() 挂到 Shell 的命令组链上；next 由 Shell 维护，调用方不要改。 */
typedef struct mos_shell_cmd_group_s {
    const mos_shell_cmd_t *cmds;      /* 命令表；调用方保持表和字符串有效 */
    uint8_t                cmd_count; /* 命令表项数 */
    void                  *ctx;       /* 本组命令的上下文，命令里用 mos_shell_cmd_ctx() 取回 */
    struct mos_shell_cmd_group_s *next; /* 命令组链的下一项；由 Shell 维护 */
} mos_shell_cmd_group_t;

struct mos_shell_s {
    mos_shell_output_fn_t   output_fn;     /* 输出回调；数据仅在回调期间借用 */
    const mos_shell_cmd_t  *cmds;          /* 应用命令表；调用方保持表和字符串有效 */
    uint8_t                 cmd_count;     /* 应用命令项数；由 bind 设置 */
    void                   *user;          /* 命令处理器的应用上下文；所有权归调用方 */
    const char             *prompt;        /* NUL 结尾提示符；调用方保持字符串有效 */
    uint8_t                 echo;          /* 回显开关，0=关、非 0=开 */
    uint8_t                 last_cr;       /* 上一换行是否为 CR；输入处理函数维护 */
    uint8_t                 esc_state;     /* ANSI 转义解析状态；输入处理函数维护 */
    uint8_t                 line[MOS_SHELL_LINE_SIZE]; /* 当前编辑行缓冲，单位字节 */
#if MOS_SHELL_HISTORY_DEPTH > 0u
    uint8_t                 history[MOS_SHELL_HISTORY_DEPTH][MOS_SHELL_LINE_SIZE]; /* 命令历史环形存储。 */
    uint8_t                 hist_count;    /* 已存历史条数，范围 0..DEPTH；输入函数维护 */
    uint8_t                 hist_head;     /* 最旧条目的环形槽位；输入函数维护 */
    uint8_t                 hist_browse;   /* 0=实时编辑，1=最新历史，递增表示更旧 */
    uint8_t                 hist_draft[MOS_SHELL_LINE_SIZE]; /* 进入浏览前暂存未提交行 */
    uint8_t                 hist_draft_valid; /* hist_draft 是否保存了可恢复的编辑行。 */
#endif
    uint8_t                 len;           /* 当前行字节数，不含 NUL；输入函数维护 */
    uint8_t                 cursor_pos;    /* 光标字节偏移，范围 0..len */
    mos_shell_cmd_group_t  *groups;        /* 命令组链表头；按添加顺序查找 */
    void                   *cur_ctx;       /* 当前 handler 有效期内的 ctx；内建为 NULL */
};

/* 初始化 Shell 对象；调用者提供长期有效的输出回调，成功返回 true。 */
bool mos_shell_init(mos_shell_t *shell, mos_shell_output_fn_t output_fn);
/* 绑定调用方持有的命令表及用户上下文；表和字符串须在 Shell 使用期间保持有效。 */
void mos_shell_bind(mos_shell_t *shell, const mos_shell_cmd_t *cmds, uint8_t cmd_count,
                    void *user);
/* 在任务上下文替换输出回调；回调参数为本次输出的借用缓冲区。 */
void mos_shell_set_output(mos_shell_t *shell, mos_shell_output_fn_t output_fn);
/* 追加一个命令组（如 mos_shell_mem 的 pool/ref 命令）。查找顺序：内建 → bind 表 → 各组按添加顺序。
 * group 须静态持有且只能挂一次；cmds 为空或 cmd_count 为 0 时返回 false。 */
bool mos_shell_add_cmds(mos_shell_t *shell, mos_shell_cmd_group_t *group);
/* 命令处理函数内调用：组命令→group->ctx，bind 表→shell->user，内建→NULL。 */
void *mos_shell_cmd_ctx(const mos_shell_t *shell);
/* 设置提示符文本。 */
void mos_shell_set_prompt(mos_shell_t *shell, const char *prompt);
/* 开关本地回显。 */
void mos_shell_set_echo(mos_shell_t *shell, uint8_t enable);
/* 查询当前回显状态。 */
uint8_t mos_shell_get_echo(const mos_shell_t *shell);
/* 主动输出提示符。 */
void mos_shell_prompt(mos_shell_t *shell);
/* 按字节喂入并可能同步执行完整命令。只允许在任务或 AO 上下文调用。
 * ISR 只负责把字节入队，再通知任务/AO 调用本函数；不要在中断里执行命令。 */
void mos_shell_input(mos_shell_t *shell, const uint8_t *data, uint16_t len);
/* 直接执行一行命令，便于脚本/自测复用。 */
bool mos_shell_exec_line(mos_shell_t *shell, const char *line);
/* 原地按空白拆分参数，不处理引号或转义；超出 max_args 的参数被丢弃。 */
int mos_shell_parse_args(char *line, char **argv, int max_args);
/* 查询命令定义：内建 → bind 表 → 命令组。 */
const mos_shell_cmd_t *mos_shell_find_cmd(const mos_shell_t *shell, const char *name);
/* 输出字符串。 */
void mos_shell_write_str(mos_shell_t *shell, const char *str);
/* printf 风格输出；格式化见 mos_fmt.h。 */
void mos_shell_printf(mos_shell_t *shell, const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* MOS_SHELL_H */
