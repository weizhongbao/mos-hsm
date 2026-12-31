/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖日志标签过滤、格式输出和 Shell 命令/历史/命令组交互；COOP、PREEMPT 共用。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -DMOS_SHELL_ENABLE_RESET=1 -I mos  *       -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT 内核四个 .c mos/mos_fmt.c mos/mos_log.c mos/mos_pool.c  *       mos/mos_ref.c mos/mos_shell.c mos/mos_shell_mem.c mos/tests/mos_log_shell_selftest.c
 * 被测 AO 都不启动：事件留在队列里供 shell 的 ao/ref 命令查看，由 mos_priv_get 取出，
 * 因此 COOP/PREEMPT 下行为一致。
 */
#include "mos.h"
#include "mos_internal.h"
#include "mos_log.h"
#include "mos_pool.h"
#include "mos_ref.h"
#include "mos_shell.h"
#include "mos_shell_mem.h"

#include <stdio.h>
#include <string.h>

/* 把 shell/log 输出重定向到内存缓冲，便于断言文本结果。 */
static char s_out[2048];
static uint16_t s_out_len;
static uint8_t s_reset_called;
static const void *s_expected_ref;

/* 输出回调：把 shell/log 产生的文本追加到 s_out，丢弃空参数与溢出部分。 */
static void out_write(const uint8_t *data, uint16_t len)
{
    if(data == NULL || len == 0u)
    {
        return;
    }

    if((uint32_t)s_out_len + len >= sizeof(s_out))
    {
        len = (uint16_t)(sizeof(s_out) - s_out_len - 1u);
    }

    if(len == 0u)
    {
        return;
    }

    memcpy(&s_out[s_out_len], data, len);
    s_out_len = (uint16_t)(s_out_len + len);
    s_out[s_out_len] = '\0';
}

/* 清空输出缓冲，开始下一段输出断言。 */
static void reset_out(void)
{
    memset(s_out, 0, sizeof(s_out));
    s_out_len = 0u;
}

/* 系统复位桩函数：记录 reset 命令是否真正触发复位。 */
void NVIC_SystemReset(void)
{
    s_reset_called = 1u;
}

/* ref 诊断的计数回调：只对期望的 payload 调 mos_ref_count，其余返回 0。 */
static uint16_t safe_ref_count(const void *payload)
{
    return (payload == s_expected_ref) ? mos_ref_count(payload) : 0u;
}

/* 空状态处理函数：测试 AO 不启动，仅为满足注册需要。 */
static mos_evt_rc_t shell_hsm_state(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_OK;
}

static const mos_state_t s_shell_hsm_table[] =
{
    MOS_STATE(MOS_HSM_ROOT_PARENT, shell_hsm_state)
};

/* 把字符串逐字节送入 shell 输入，模拟终端按键。 */
static void feed_str(mos_shell_t *shell, const char *text)
{
    mos_shell_input(shell, (const uint8_t *)text, (uint16_t)strlen(text));
}

/* 向 shell 送入一条 ESC [ x 的 CSI 转义序列，模拟方向键等特殊键。 */
static void feed_csi(mos_shell_t *shell, char final_ch)
{
    uint8_t seq[3];

    seq[0] = 0x1Bu;
    seq[1] = (uint8_t)'[';
    seq[2] = (uint8_t)final_ch;
    mos_shell_input(shell, seq, 3u);
}

/* 测试用应用命令：直接返回成功，仅用于验证命令注册与执行路径。 */
static int app_command(mos_shell_t *shell, int argc, char **argv)
{
    (void)shell;
    (void)argc;
    (void)argv;
    return 0;
}

/* 重新挂载 pool 命令组（先摘掉 Shell 上的全部命令组），用于验证 pool 命令对各种诊断表的处理。 */
static mos_shell_cmd_group_t s_pool_group_slot;
static mos_shell_pool_set_t s_pool_set_slot;
static mos_shell_cmd_group_t s_ref_group_slot;
static mos_shell_ref_diag_t *s_ref_diag_slot;

/* 用新的 pool 诊断表重新挂载 pool/ref 命令组，验证命令对各种诊断表的处理。 */
static void rebind_pools(mos_shell_t *shell, const mos_shell_pool_diag_t *pools, uint8_t count)
{
    shell->groups = NULL;
    memset(&s_pool_group_slot, 0, sizeof(s_pool_group_slot));
    memset(&s_ref_group_slot, 0, sizeof(s_ref_group_slot));
    s_pool_set_slot.pools = pools;
    s_pool_set_slot.count = count;
    (void)mos_shell_mem_add_pool_cmd(shell, &s_pool_group_slot, &s_pool_set_slot);
    (void)mos_shell_mem_add_ref_cmd(shell, &s_ref_group_slot, s_ref_diag_slot);
}

/* 验证 shell API 边界：命令注册/查找/执行、help/补全、超长输入
 * 截断、无输出回调的静默 shell 及格式化错误路径。 */
static int test_shell_api(mos_shell_t *shell)
{
    static const mos_shell_cmd_t cmds[] =
    {
        { "app", "app [arg]", "application command", app_command },
        { "bare", NULL, NULL, NULL },
        { "zebra", "zebra", "first completion", app_command },
        { "zenith", "zenith", "second completion", app_command },
        { NULL, NULL, NULL, NULL },
    };
    mos_shell_cmd_t many[17];
    mos_shell_t silent;
    char long_text[MOS_SHELL_PRINTF_BUF_SIZE + 16u];
    char long_name[MOS_SHELL_LINE_SIZE + 1u];
    uint8_t i;
    uint8_t byte = (uint8_t)'x';
    uint8_t tab = (uint8_t)'\t';

    if(mos_shell_init(NULL, out_write))
    {
        return 46;
    }
    mos_shell_bind(NULL, cmds, 5u, NULL);
    mos_shell_set_output(NULL, out_write);
    mos_shell_set_prompt(NULL, "x");
    mos_shell_set_echo(NULL, 1u);
    mos_shell_prompt(NULL);
    mos_shell_write_str(NULL, "ignored");
    mos_shell_write_str(shell, NULL);
    if(mos_shell_add_cmds(NULL, NULL) || mos_shell_cmd_ctx(NULL) != NULL ||
       mos_shell_mem_add_pool_cmd(NULL, NULL, NULL) ||
       mos_shell_mem_add_ref_cmd(NULL, NULL, NULL))
    {
        return 472;
    }
    mos_shell_input(NULL, &byte, 1u);
    mos_shell_input(shell, NULL, 1u);
    mos_shell_input(shell, &byte, 0u);
    if(mos_shell_get_echo(NULL) != 0u)
    {
        return 47;
    }

    if(!mos_shell_init(&silent, NULL))
    {
        return 48;
    }
    mos_shell_write_str(&silent, "silent");
    mos_shell_printf(&silent, "silent");
    mos_shell_printf(&silent, NULL);
    mos_shell_prompt(&silent);

    mos_shell_set_output(shell, NULL);
    mos_shell_write_str(shell, "silent");
    mos_shell_printf(shell, "silent");
    mos_shell_set_output(shell, out_write);
    mos_shell_printf(shell, NULL);
    mos_shell_printf(NULL, "ignored");
    mos_shell_set_prompt(shell, "");
    reset_out();
    mos_shell_prompt(shell);
    if(strcmp(s_out, "mos> ") != 0)
    {
        return 49;
    }
    mos_shell_set_prompt(shell, "test> ");
    reset_out();
    mos_shell_prompt(shell);
    if(strcmp(s_out, "test> ") != 0)
    {
        return 50;
    }
    mos_shell_set_prompt(shell, NULL);
    mos_shell_set_echo(shell, 2u);
    if(mos_shell_get_echo(shell) != 1u)
    {
        return 51;
    }
    mos_shell_set_echo(shell, 0u);
    if(mos_shell_get_echo(shell) != 0u)
    {
        return 52;
    }

    reset_out();
    mos_shell_printf(shell, "");
    mos_shell_write_str(shell, "");
    if(s_out_len != 0u)
    {
        return 53;
    }
    mos_shell_printf(shell, "%#x", 1u);
    if(strcmp(s_out, "<fmt-error>\r\n") != 0)
    {
        return 54;
    }
    memset(long_text, 'x', sizeof(long_text));
    long_text[sizeof(long_text) - 1u] = '\0';
    reset_out();
    mos_shell_printf(shell, "%s", long_text);
    if(s_out_len != MOS_SHELL_PRINTF_BUF_SIZE - 1u)
    {
        return 55;
    }

    if(mos_shell_exec_line(NULL, "echo") ||
       mos_shell_exec_line(shell, NULL) ||
       mos_shell_exec_line(shell, "") ||
       mos_shell_exec_line(shell, "  \t"))
    {
        return 56;
    }
    reset_out();
    if(mos_shell_exec_line(shell, "unknown") ||
       strstr(s_out, "unknown command: unknown") == NULL)
    {
        return 57;
    }

    mos_shell_bind(shell, cmds, 5u, (void *)cmds);
    if(mos_shell_find_cmd(NULL, "app") != NULL ||
       mos_shell_find_cmd(shell, NULL) != NULL ||
       mos_shell_find_cmd(shell, "missing") != NULL ||
       mos_shell_find_cmd(shell, "bare") != &cmds[1] ||
       mos_shell_find_cmd(shell, "app") != &cmds[0] ||
       mos_shell_find_cmd(shell, "help") == NULL ||
       mos_shell_find_cmd(shell, "Help") != NULL)
    {
        return 58;
    }
    if(!mos_shell_exec_line(shell, "app ok") ||
       mos_shell_exec_line(shell, "bare"))
    {
        return 59;
    }
    reset_out();
    if(!mos_shell_exec_line(shell, "help") ||
       strstr(s_out, "application command") != NULL ||
       strstr(s_out, "clear\r\n") == NULL ||
       strstr(s_out, "app\r\n") == NULL)
    {
        return 60;
    }
    reset_out();
    if(!mos_shell_exec_line(shell, "help app") ||
       strstr(s_out, "app [arg]") == NULL ||
       strstr(s_out, "application command") == NULL)
    {
        return 61;
    }
    reset_out();
    if(!mos_shell_exec_line(shell, "help bare") || s_out_len != 0u)
    {
        return 62;
    }
    reset_out();
    if(!mos_shell_exec_line(shell, "help missing") ||
       strstr(s_out, "unknown command: missing") == NULL)
    {
        return 63;
    }
    reset_out();
    if(!mos_shell_exec_line(shell, "clear") ||
       strcmp(s_out, "\033[2J\033[H") != 0)
    {
        return 64;
    }

    mos_shell_set_echo(shell, 1u);
    feed_str(shell, "z");
    mos_shell_input(shell, &tab, 1u);
    if(strcmp((const char *)shell->line, "ze") != 0 ||
       strstr(s_out, "zebra\r\n") == NULL ||
       strstr(s_out, "zenith\r\n") == NULL)
    {
        return 65;
    }

    if(!mos_shell_init(shell, out_write))
    {
        return 651;
    }
    mos_shell_bind(shell, cmds, 5u, NULL);
    mos_shell_set_echo(shell, 0u);
    feed_str(shell, "zz");
    mos_shell_input(shell, &tab, 1u);
    if(strcmp((const char *)shell->line, "zz") != 0)
    {
        return 652;
    }
    if(!mos_shell_init(shell, out_write))
    {
        return 653;
    }
    mos_shell_set_echo(shell, 0u);
    feed_str(shell, "cle");
    mos_shell_input(shell, &tab, 1u);
    if(strcmp((const char *)shell->line, "clear") != 0)
    {
        return 654;
    }
    feed_str(shell, "\r");

    for(i = 0u; i < 17u; i++)
    {
        many[i].name = "z";
        many[i].usage = NULL;
        many[i].help = NULL;
        many[i].handler = NULL;
    }
    if(!mos_shell_init(shell, out_write))
    {
        return 66;
    }
    mos_shell_bind(shell, many, 17u, NULL);
    mos_shell_set_echo(shell, 0u);
    mos_shell_input(shell, &tab, 1u);
    if(shell->len != 0u)
    {
        return 661;
    }
    feed_str(shell, "z");
    mos_shell_input(shell, &tab, 1u);
    if(strcmp((const char *)shell->line, "z") != 0)
    {
        return 67;
    }

    memset(long_name, 'l', MOS_SHELL_LINE_SIZE);
    long_name[MOS_SHELL_LINE_SIZE] = '\0';
    {
        mos_shell_cmd_t long_cmd = { long_name, NULL, NULL, NULL };
        if(!mos_shell_init(shell, out_write))
        {
            return 68;
        }
        mos_shell_bind(shell, &long_cmd, 1u, NULL);
        mos_shell_set_echo(shell, 0u);
        for(i = 0u; i < MOS_SHELL_LINE_SIZE - 1u; i++)
        {
            feed_str(shell, "l");
        }
        mos_shell_input(shell, &tab, 1u);
        if(shell->len != MOS_SHELL_LINE_SIZE - 1u)
        {
            return 69;
        }
    }

    if(!mos_shell_init(shell, out_write))
    {
        return 70;
    }
    mos_shell_set_echo(shell, 0u);
    feed_str(shell, "cle ");
    for(i = 0u; i < MOS_SHELL_LINE_SIZE - 5u; i++)
    {
        feed_str(shell, "x");
    }
    feed_str(shell, "q");
    if(shell->len != MOS_SHELL_LINE_SIZE - 1u)
    {
        return 701;
    }
    for(i = 0u; i < MOS_SHELL_LINE_SIZE - 4u; i++)
    {
        feed_csi(shell, 'D');
    }
    mos_shell_input(shell, &tab, 1u);
    if(shell->len != MOS_SHELL_LINE_SIZE - 1u ||
       memcmp(shell->line, "cle ", 4u) != 0)
    {
        return 71;
    }

    return 0;
}

/* 验证 mos_shell_parse_args：空白/制表符分隔、argv 上限截断、
 * 引号不特殊处理、空串与 NULL 参数边界。 */
static int test_parse_args(void)
{
    char buf[64];
    char *argv[4];
    int argc;

    (void)strcpy(buf, "  cmd  a\tb  ");
    argc = mos_shell_parse_args(buf, argv, 4);
    if((argc != 3) || (strcmp(argv[0], "cmd") != 0) ||
       (strcmp(argv[1], "a") != 0) || (strcmp(argv[2], "b") != 0))
    {
        return 30;
    }

    (void)strcpy(buf, "one two three four");
    argc = mos_shell_parse_args(buf, argv, 2);
    if((argc != 2) || (strcmp(argv[0], "one") != 0) || (strcmp(argv[1], "two") != 0))
    {
        return 31;
    }

    (void)strcpy(buf, "\"a b\" c");
    argc = mos_shell_parse_args(buf, argv, 4);
    if((argc != 3) || (strcmp(argv[0], "\"a") != 0) ||
       (strcmp(argv[1], "b\"") != 0) || (strcmp(argv[2], "c") != 0))
    {
        return 32;
    }

    (void)strcpy(buf, "");
    argc = mos_shell_parse_args(buf, argv, 4);
    if(argc != 0)
    {
        return 33;
    }

    if((mos_shell_parse_args(NULL, argv, 4) != 0) ||
       (mos_shell_parse_args(buf, NULL, 4) != 0) ||
       (mos_shell_parse_args(buf, argv, 0) != 0))
    {
        return 34;
    }

    return 0;
}

/* 验证行输入交互：回显开关、上下历史、Tab 补全、控制字符
 * 忽略、退格编辑和左右方向键光标移动。 */
static int test_input_history_tab(mos_shell_t *shell)
{
    uint8_t tab = (uint8_t)'\t';
    uint8_t i;
    uint8_t control[2] = { 0x01u, 0x80u };
    int rc;

    rc = test_parse_args();
    if(rc != 0)
    {
        return rc;
    }

    mos_shell_set_echo(shell, 1u);
    feed_csi(shell, 'B');

    reset_out();
    feed_str(shell, "echo\r\n");
    if((strstr(s_out, "echo=") == NULL) || (shell->len != 0u))
    {
        return 35;
    }

    feed_str(shell, "ab");
    feed_csi(shell, 'D');
    feed_str(shell, "x");
    if((shell->len != 3u) || (strcmp((const char *)shell->line, "axb") != 0))
    {
        return 36;
    }
    feed_str(shell, "\b");
    if((shell->len != 2u) || (strcmp((const char *)shell->line, "ab") != 0))
    {
        return 37;
    }
    feed_str(shell, "\x7f");
    feed_str(shell, "\b");
    feed_csi(shell, 'C');
    feed_csi(shell, 'C');
    feed_str(shell, "\x7f");
    if((shell->len != 0u) || (shell->cursor_pos != 0u))
    {
        return 371;
    }
    feed_str(shell, "\r");
    mos_shell_input(shell, control, sizeof(control));
    feed_str(shell, "\033x\033[1;5A\033[?1A\033[;1A\033[x\033[/\033[1?A\033[1\001");
    if(shell->len != 0u || shell->esc_state != 0u)
    {
        return 372;
    }
    feed_str(shell, "\n");

    if(!mos_shell_exec_line(shell, "pubsub"))
    {
        return 38;
    }

#if MOS_SHELL_HISTORY_DEPTH > 0u
    reset_out();
    feed_str(shell, "log");
    feed_csi(shell, 'A');
    if(strcmp((const char *)shell->line, "pubsub") != 0)
    {
        return 39;
    }
    for(i = 0u; i < shell->hist_count; i++)
    {
        feed_csi(shell, 'A');
    }
    if(shell->hist_browse != shell->hist_count)
    {
        return 40;
    }
    for(i = 0u; i < shell->hist_count; i++)
    {
        feed_csi(shell, 'B');
    }
    if(strcmp((const char *)shell->line, "log") != 0)
    {
        return 401;
    }
    if(strstr(s_out, "\033[K") == NULL)
    {
        return 41;
    }
    feed_str(shell, "\r");
    feed_csi(shell, 'A');
    feed_csi(shell, 'B');
    if(shell->hist_browse != 0u || shell->line[0] != '\0')
    {
        return 402;
    }
#endif

    feed_str(shell, "he extra");
    for(i = 0u; i < 6u; i++)
    {
        feed_csi(shell, 'D');
    }
    mos_shell_input(shell, &tab, 1u);
    if(strcmp((const char *)shell->line, "help extra") != 0)
    {
        return 42;
    }
    feed_str(shell, "\r");

#if MOS_SHELL_HISTORY_DEPTH > 0u
    feed_str(shell, "st");
    feed_csi(shell, 'A');
    if(shell->hist_browse == 0u)
    {
        return 43;
    }
    mos_shell_input(shell, &tab, 1u);
    if(shell->hist_browse != 0u)
    {
        return 44;
    }
    feed_csi(shell, 'B');
    if(strcmp((const char *)shell->line, "st") == 0)
    {
        return 45;
    }
    feed_str(shell, "\r");
#endif

    mos_shell_set_echo(shell, 0u);
    feed_csi(shell, 'A');
    feed_csi(shell, 'B');
    for(i = 0u; i < MOS_SHELL_LINE_SIZE - 1u; i++)
    {
        feed_str(shell, "q");
    }
    feed_str(shell, "q");
    if(shell->len != MOS_SHELL_LINE_SIZE - 1u)
    {
        return 46;
    }
    feed_str(shell, "\b");
    feed_str(shell, "q");
    for(i = 0u; i < MOS_SHELL_LINE_SIZE; i++)
    {
        feed_csi(shell, 'D');
    }
    feed_str(shell, "\b");
    feed_csi(shell, 'C');
    feed_csi(shell, 'C');
    feed_str(shell, "\n");

    return 0;
}

/* 主测试：覆盖日志格式化输出与 shell 全命令集（help/ao/timer/
 * pubsub/log/stats/echo/pool/ref/reset）、命令组重复挂载、
 * 诊断命令对 AO/池/引用计数的展示及行编辑历史。 */
int main(void)
{
    mos_shell_t shell;
    uint8_t queue[MOS_REF_BLOCK_SIZE(1u) * 2u];
    uint8_t bitmap[MOS_POOL_BITMAP_BYTES(2u)];
    mos_pool_t pool;
    mos_evt_t ao_q[2];
    mos_evt_t ao2_q[2];
    mos_evt_t queued_evt;
    mos_evt_t queued_evt2;
    mos_evt_t queued_evt_hsm;
    mos_ao_t ao;
    mos_ao_t ao2;
    mos_ao_t ao_hsm;
    mos_evt_t ao_hsm_q[2];
    void *payload;
    uint32_t i;
    mos_shell_pool_diag_t pools[1];
    mos_shell_cmd_group_t pool_group;
    mos_shell_pool_set_t pool_set;
    mos_shell_cmd_group_t ref_group;
    mos_shell_ref_diag_t ref_diag;
    mos_ao_cfg_t cfg;

    if(!mos_init())
    {
        return 10;
    }
    if(!mos_pool_init(&pool, queue, bitmap,
                      (uint16_t)MOS_REF_BLOCK_SIZE(1u), 2u))
    {
        return 101;
    }

    /* 先验证 log 基础输出。 */
    mos_log_init(out_write);
    mos_log_set_level(MOS_LOG_LEVEL_INFO);
    reset_out();
    mos_log_printf("hello %d\r\n", 7);
    if(strstr(s_out, "hello 7") == NULL)
    {
        return 11;
    }

    reset_out();
    MOS_LOGI("FMT", "uid=%08lX n=%d", 0xABCDul, 3);
    if((strstr(s_out, "INFO  [FMT] uid=0000ABCD n=3\r\n") == NULL) ||
       (strstr(s_out, "\r\n\r\n") != NULL))
    {
        return 111;
    }

    reset_out();
    mos_log_printf("bad=%#x", 7u);
    if(strcmp(s_out, "<fmt-error>\r\n") != 0)
    {
        return 112;
    }
    reset_out();
    MOS_LOGI("FMT", "bad=%#x", 7u);
    if(strstr(s_out, "INFO  [FMT] <fmt-error>\r\n") == NULL)
    {
        return 114;
    }

    if(!mos_shell_init(&shell, out_write))
    {
        return 12;
    }
    {
        int rc = test_shell_api(&shell);
        if(rc != 0)
        {
            return rc;
        }
    }
    if(!mos_shell_init(&shell, out_write))
    {
        return 120;
    }
    reset_out();
    mos_shell_printf(&shell, "bad=%+d", 7);
    if(strcmp(s_out, "<fmt-error>\r\n") != 0)
    {
        return 113;
    }
    mos_shell_bind(&shell, NULL, 0u, NULL);
    reset_out();
    if(!mos_shell_exec_line(&shell, "help"))
    {
        return 1201;
    }
    pools[0].name = "p0";
    pools[0].pool = &pool;
    ref_diag.ref_count_fn = safe_ref_count;
    s_ref_diag_slot = &ref_diag;
    memset(&pool_group, 0, sizeof(pool_group));
    memset(&ref_group, 0, sizeof(ref_group));
    /* 同一个命令组对象只能挂一次：重复挂载必须失败且不破坏链表。 */
    pool_set.pools = pools;
    pool_set.count = 1u;
    if(!mos_shell_mem_add_pool_cmd(&shell, &pool_group, &pool_set) ||
       mos_shell_mem_add_pool_cmd(&shell, &pool_group, &pool_set) ||
       !mos_shell_mem_add_ref_cmd(&shell, &ref_group, &ref_diag) ||
       mos_shell_add_cmds(&shell, &ref_group) ||
       mos_shell_cmd_ctx(&shell) != NULL)
    {
        return 1202;
    }
    feed_csi(&shell, 'A');
    feed_csi(&shell, 'B');

    memset(&cfg, 0, sizeof(cfg));
    cfg.queue_buf = ao_q;
    cfg.queue_size = 2u;
    cfg.states = s_shell_hsm_table;
    cfg.state_count = 1u;
    cfg.name = "a0";
    cfg.prio = 3u;
    if(!mos_ao_init(&ao, &cfg))
    {
        return 102;
    }
    mos_priv_ao_accept(&ao);
    cfg.queue_buf = ao2_q;
    cfg.name = "a1";
    cfg.prio = 2u;
    if(!mos_ao_init(&ao2, &cfg))
    {
        return 104;
    }
    mos_priv_ao_accept(&ao2);
    cfg.queue_buf = ao_hsm_q;
    cfg.name = NULL;
    cfg.prio = 1u;
    if(!mos_ao_init(&ao_hsm, &cfg))
    {
        return 1041;
    }
    mos_priv_ao_accept(&ao_hsm);
    if(!mos_subscribe(&ao, 0u))
    {
        return 103;
    }
    if(!mos_subscribe(&ao2, 0u))
    {
        return 105;
    }
    if(!mos_subscribe(&ao_hsm, 0u))
    {
        return 1051;
    }

    reset_out();
    if(!mos_shell_exec_line(&shell, "ao") ||
       strstr(s_out, "[0] name=a0 prio=3 pthre=3 started=0") == NULL ||
       strstr(s_out, "state=255") == NULL)
    {
        return 204;
    }
    reset_out();
    if(!mos_shell_exec_line(&shell, "ao 1") ||
       strstr(s_out, "[1] name=a1 prio=2") == NULL)
    {
        return 205;
    }
    reset_out();
    if(!mos_shell_exec_line(&shell, "ao 2") ||
       strstr(s_out, "[2] name=-") == NULL ||
       strstr(s_out, "state=255") == NULL)
    {
        return 2051;
    }
    if(mos_shell_exec_line(&shell, "ao bad") ||
       mos_shell_exec_line(&shell, "ao 3") ||
       mos_shell_exec_line(&shell, "ao -1"))
    {
        return 206;
    }
    reset_out();
    if(!mos_shell_exec_line(&shell, "timer") ||
       strstr(s_out, "active_timers=") == NULL)
    {
        return 207;
    }
#if MOS_SHELL_ENABLE_PUBSUB
    reset_out();
    if(!mos_shell_exec_line(&shell, "pubsub 0") ||
       strstr(s_out, "topic[0]: a0 a1 -") == NULL)
    {
        return 208;
    }
    {
        char command[16];
        (void)sprintf(command, "pubsub %u", (unsigned)mos_topic_count());
        if(mos_shell_exec_line(&shell, "pubsub bad") ||
           mos_shell_exec_line(&shell, command))
        {
            return 209;
        }
    }
#endif
#if MOS_SHELL_ENABLE_LOG
    {
        static const char *const levels[] =
        {
            "off", "0", "error", "1", "warn", "2", "info", "3", "debug", "4",
        };
        static const uint8_t expected[] =
        {
            MOS_LOG_LEVEL_OFF, MOS_LOG_LEVEL_OFF,
            MOS_LOG_LEVEL_ERROR, MOS_LOG_LEVEL_ERROR,
            MOS_LOG_LEVEL_WARN, MOS_LOG_LEVEL_WARN,
            MOS_LOG_LEVEL_INFO, MOS_LOG_LEVEL_INFO,
            MOS_LOG_LEVEL_DEBUG, MOS_LOG_LEVEL_DEBUG,
        };
        uint8_t i;

        for(i = 0u; i < (uint8_t)(sizeof(levels) / sizeof(levels[0])); i++)
        {
            char command[16];
            (void)sprintf(command, "log %s", levels[i]);
            if(!mos_shell_exec_line(&shell, command) ||
               mos_log_get_level() != expected[i])
            {
                return 210;
            }
        }
        if(mos_shell_exec_line(&shell, "log invalid") ||
           mos_shell_exec_line(&shell, "log debugx") ||
           mos_shell_exec_line(&shell, "log deb") ||
           !mos_shell_exec_line(&shell, "log"))
        {
            return 211;
        }
        mos_log_set_level(MOS_LOG_LEVEL_INFO);
    }
#endif
#if MOS_SHELL_ENABLE_STATS
    reset_out();
    if(!mos_shell_exec_line(&shell, "stats reset") ||
       strstr(s_out, "stats reset") == NULL)
    {
        return 212;
    }
    if(!mos_shell_exec_line(&shell, "stats other"))
    {
        return 2121;
    }
#endif
    if(!mos_shell_exec_line(&shell, "echo") ||
       !mos_shell_exec_line(&shell, "echo 0") ||
       mos_shell_get_echo(&shell) != 0u ||
       !mos_shell_exec_line(&shell, "echo off") ||
       !mos_shell_exec_line(&shell, "echo false") ||
       !mos_shell_exec_line(&shell, "echo 1") ||
       mos_shell_get_echo(&shell) != 1u ||
       !mos_shell_exec_line(&shell, "echo on") ||
       !mos_shell_exec_line(&shell, "echo true") ||
       !mos_shell_exec_line(&shell, "echo OFF") ||
       !mos_shell_exec_line(&shell, "echo true") ||
       mos_shell_exec_line(&shell, "echo invalid"))
    {
        return 216;
    }
    if(mos_shell_exec_line(&shell, "echo offx") ||
       mos_shell_exec_line(&shell, "echo o"))
    {
        return 2161;
    }
    mos_shell_set_echo(&shell, 1u);

    {
        mos_shell_pool_diag_t empty_pool = { "empty", NULL };
        mos_shell_pool_diag_t unnamed_pool = { NULL, NULL };

        rebind_pools(&shell, pools, 0u);
        if(mos_shell_exec_line(&shell, "pool"))
        {
            return 2171;
        }
        rebind_pools(&shell, &unnamed_pool, 1u);
        reset_out();
        if(!mos_shell_exec_line(&shell, "pool") ||
           strstr(s_out, "name=-") == NULL)
        {
            return 2172;
        }
        rebind_pools(&shell, NULL, 0u);
        reset_out();
        if(mos_shell_exec_line(&shell, "pool") ||
           strstr(s_out, "no pool registered") == NULL)
        {
            return 217;
        }
        rebind_pools(&shell, &empty_pool, 1u);
        reset_out();
        if(!mos_shell_exec_line(&shell, "pool") ||
           strstr(s_out, "block=0 free=0 cap=0") == NULL)
        {
            return 218;
        }
        if(!mos_shell_exec_line(&shell, "pool 0") ||
           mos_shell_exec_line(&shell, "pool bad") ||
           mos_shell_exec_line(&shell, "pool 1"))
        {
            return 219;
        }
        rebind_pools(&shell, pools, 1u);
    }

    reset_out();
    if(mos_shell_exec_line(&shell, "ref") ||
       mos_shell_exec_line(&shell, "ref bad") ||
       mos_shell_exec_line(&shell, "ref 0 extra") ||
       mos_shell_exec_line(&shell, "ref 99") ||
       mos_shell_exec_line(&shell, "ref 1") ||
       strstr(s_out, "ao queue empty") == NULL)
    {
        return 213;
    }
    if(!mos_post(&ao2, 10u, 0u, (void *)(uintptr_t)1u))
    {
        return 214;
    }
    ref_diag.ref_count_fn = NULL;
    reset_out();
    if(mos_shell_exec_line(&shell, "ref 1") ||
       strstr(s_out, "ref query not bound") == NULL ||
       !mos_priv_get(&ao2, &queued_evt2))
    {
        return 215;
    }
    ref_diag.ref_count_fn = safe_ref_count;
    if(!mos_post(&ao2, 11u, 0u, NULL))
    {
        return 220;
    }
    reset_out();
    if(!mos_shell_exec_line(&shell, "ref 1") ||
       strstr(s_out, "refs=0") == NULL ||
       !mos_priv_get(&ao2, &queued_evt2))
    {
        return 221;
    }
    reset_out();
    if(!mos_post(&ao_hsm, 12u, 0u, NULL) ||
       !mos_shell_exec_line(&shell, "ref 2") ||
       strstr(s_out, "ao=-") == NULL ||
       !mos_priv_get(&ao_hsm, &queued_evt2))
    {
        return 2211;
    }

    /* 普通事件指针必须由应用适配器安全拒绝，Shell 不得自行向前解引用。 */
    if(!mos_post(&ao, 9u, 0u, (void *)(uintptr_t)1u))
    {
        return 106;
    }
    reset_out();
    if(!mos_shell_exec_line(&shell, "ref 0") ||
       strstr(s_out, "refs=0") == NULL ||
       !mos_priv_get(&ao, &queued_evt))
    {
        return 107;
    }

    reset_out();
    mos_shell_prompt(&shell);
    if(strstr(s_out, "mos> ") == NULL)
    {
        return 13;
    }

    reset_out();
    if(!mos_shell_exec_line(&shell, "stats"))
    {
        return 14;
    }
    if(strstr(s_out, "post_ok=") == NULL)
    {
        return 15;
    }

    reset_out();
    if(!mos_shell_exec_line(&shell, "pubsub"))
    {
        return 151;
    }
    if(strstr(s_out, "topic[0]: a0") == NULL)
    {
        return 152;
    }

    {
        int rc = test_input_history_tab(&shell);
        if(rc != 0)
        {
            return rc;
        }
    }

    reset_out();
    if(!mos_shell_exec_line(&shell, "pool"))
    {
        return 153;
    }
    if(strstr(s_out, "name=p0") == NULL)
    {
        return 154;
    }

    reset_out();
    if(!mos_shell_exec_line(&shell, "log debug"))
    {
        return 16;
    }
    if(mos_log_get_level() != MOS_LOG_LEVEL_DEBUG)
    {
        return 17;
    }

    reset_out();
    if(!mos_shell_exec_line(&shell, "echo off"))
    {
        return 18;
    }
    if(mos_shell_get_echo(&shell) != 0u)
    {
        return 19;
    }

    payload = mos_ref_alloc(&pool, 1u, NULL, NULL);
    if(payload == NULL)
    {
        return 191;
    }
    /* helper 为队列中的接收者引用负责，调用方仍保留原引用。 */
    if(!mos_ref_post(&ao, 1u, 0u, payload) || mos_ref_count(payload) != 2u)
    {
        return 192;
    }
    s_expected_ref = payload;
    reset_out();
    if(!mos_shell_exec_line(&shell, "ref 0"))
    {
        return 193;
    }
    if(strstr(s_out, "refs=2") == NULL)
    {
        return 194;
    }
    if(!mos_priv_get(&ao, &queued_evt) || queued_evt.ptr != payload)
    {
        return 195;
    }
    (void)mos_ref_release(queued_evt.ptr);
    if(mos_ref_count(payload) != 1u)
    {
        return 196;
    }
    s_expected_ref = NULL;
    (void)mos_ref_release(payload);

    payload = mos_ref_alloc(&pool, 1u, NULL, NULL);
    if(payload == NULL || !mos_ref_publish(0u, 2u, 9u, payload) ||
       mos_ref_count(payload) != 4u)
    {
        return 197;
    }
    if(!mos_priv_get(&ao, &queued_evt) || !mos_priv_get(&ao2, &queued_evt2) ||
       !mos_priv_get(&ao_hsm, &queued_evt_hsm) ||
       queued_evt.ptr != payload || queued_evt2.ptr != payload)
    {
        return 198;
    }
    (void)mos_ref_release(queued_evt.ptr);
    (void)mos_ref_release(queued_evt2.ptr);
    (void)mos_ref_release(queued_evt_hsm.ptr);
    if(mos_ref_count(payload) != 1u)
    {
        return 199;
    }
    (void)mos_ref_release(payload);

    payload = mos_ref_alloc(&pool, 1u, NULL, NULL);
    if(payload == NULL)
    {
        return 203;
    }
    for(i = 1u; i < (uint32_t)UINT16_MAX - 1u; ++i)
    {
        if(mos_ref_retain(payload) == NULL)
        {
            return 204;
        }
    }
    if(mos_ref_count(payload) != (uint16_t)(UINT16_MAX - 1u) ||
       mos_ref_publish(0u, 6u, 0u, payload) ||
       mos_ref_count(payload) != (uint16_t)(UINT16_MAX - 1u))
    {
        return 205;
    }
    for(i = (uint32_t)UINT16_MAX - 1u; i > 0u; --i)
    {
        if(mos_ref_release(payload) != (uint16_t)(i - 1u))
        {
            return 206;
        }
    }

    /* 任一订阅者满队时，引用数和所有订阅者队列都必须保持不变。 */
    if(!mos_post(&ao, 3u, 0u, NULL) || !mos_post(&ao, 4u, 0u, NULL))
    {
        return 200;
    }
    payload = mos_ref_alloc(&pool, 1u, NULL, NULL);
    if(payload == NULL || mos_ref_publish(0u, 5u, 0u, payload) ||
       mos_ref_count(payload) != 1u || mos_priv_get(&ao2, &queued_evt2))
    {
        return 201;
    }
    (void)mos_ref_release(payload);
    if(!mos_priv_get(&ao, &queued_evt) || !mos_priv_get(&ao, &queued_evt2))
    {
        return 202;
    }

    reset_out();
    if(!mos_shell_exec_line(&shell, "reset"))
    {
        return 20;
    }
    if(s_out_len != 0u)
    {
        return 21;
    }
    if(s_reset_called == 0u)
    {
        return 22;
    }

    puts("mos log/shell selftest ok");
    return 0;
}
