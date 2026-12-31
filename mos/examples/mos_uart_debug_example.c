/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * mos_uart_debug_example.c
 *
 * 目的：
 * 1. 演示如何把 mos_log 和 mos_shell 挂到串口
 * 2. 演示用 mos_shell_mem 把 pool / ref 命令以命令组方式挂到 Shell
 * 3. 演示“ISR 只入队，任务/AO 再 shell_input()”的接法
 *
 * 说明：
 * - 本文件只给接入方式，不绑定具体 MCU 寄存器
 * - uart_write_bytes() 由项目自己实现
 * - pool/ref 命令来自 mos_shell_mem.c，工程需同时加入 mos_pool.c / mos_ref.c
 * - 串口 ISR 里先 mos_isr_enter()，投递完再 mos_isr_exit()，COOP/PREEMPT 下写法一致
 * - mos_shell_input() 会同步执行命令，禁止在 ISR 里调用
 */

#include "mos.h"
#include "mos_log.h"
#include "mos_pool.h"
#include "mos_ref.h"
#include "mos_shell.h"
#include "mos_shell_mem.h"

#include <string.h>

enum { SHELL_EVT_RX = 1u };
enum { SHELL_S_TOP = 0u, SHELL_S_ACTIVE, SHELL_S_COUNT };

#define SHELL_RX_SIZE 64u
#define SHELL_RX_MASK (SHELL_RX_SIZE - 1u)

typedef struct {
    mos_shell_t shell;          /* shell 对象 */
    mos_evt_t   shell_queue[4]; /* 调试 AO 的事件队列 */
    mos_ao_t    shell_ao;       /* 接收并处理 SHELL_EVT_RX */
} app_diag_t;

static app_diag_t s_diag;
static uint8_t s_rx_ring[SHELL_RX_SIZE];
static volatile uint8_t s_rx_head;
static volatile uint8_t s_rx_tail;
static volatile uint8_t s_rx_overflow_head;
static volatile bool s_rx_discard_line;
static volatile bool s_rx_reset_pending;
static volatile uint32_t s_rx_overflow_count;

MOS_POOL_DEF(g_frame_pool, 64u, 8u);

static const mos_shell_pool_diag_t s_pools[] = {
    { "frame_pool", &g_frame_pool }
};
static mos_shell_pool_set_t s_pool_set;    /* pool 命令的诊断集合 */
static mos_shell_cmd_group_t s_pool_group; /* pool 命令组，由 Shell 链表持有引用 */
static mos_shell_cmd_group_t s_ref_group;  /* ref 命令组 */
static mos_shell_ref_diag_t s_ref_diag;    /* ref 命令的引用计数查询适配器 */

/* 只对确认是引用对象的指针查询计数；这里的示例没有引用对象事件，恒返回 0。 */
static uint16_t app_ref_count(const void *payload)
{
    (void)payload;
    return 0u;
}

/* 向串口写出一段字节；示例中为空实现，实际工程对接 UART/DMA 发送。 */
static void uart_write_bytes(const uint8_t *data, uint16_t len)
{
    (void)data;
    (void)len;
    /* 这里接项目自己的串口发送函数，例如 DMA/中断发送。 */
}

static void shell_reset_input_line(mos_shell_t *shell)
{
    if(shell == NULL)
    {
        return;
    }

    shell->line[0] = '\0';
    shell->len = 0u;
    shell->cursor_pos = 0u;
    shell->last_cr = 0u;
    shell->esc_state = 0u;
#if MOS_SHELL_HISTORY_DEPTH > 0u
    shell->hist_browse = 0u;
    shell->hist_draft_valid = 0u;
#endif
}

/* 顶层兜底状态：忽略全部事件，仅作状态树根父态（返回 MOS_EVT_IGNORED）。 */
static mos_evt_rc_t shell_top_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 调试 Shell 活跃态消费串口输入并维护命令行状态。 */
static mos_evt_rc_t shell_active_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_crit_token_t key;
    bool reset_line = false;

    (void)ao;

    if(evt->sig != SHELL_EVT_RX)
    {
        return MOS_EVT_SUPER;
    }

    key = mos_critical_enter_save();
    if(s_rx_reset_pending)
    {
        s_rx_tail = s_rx_overflow_head;
        s_rx_reset_pending = false;
        s_rx_discard_line = false;
        reset_line = true;
    }
    mos_critical_exit_restore(key);
    if(reset_line)
    {
        shell_reset_input_line(&s_diag.shell);
    }

    while(s_rx_tail != s_rx_head)
    {
        uint8_t ch = s_rx_ring[s_rx_tail];
        s_rx_tail = (uint8_t)((s_rx_tail + 1u) & SHELL_RX_MASK);
        mos_shell_input(&s_diag.shell, &ch, 1u);
    }
    return MOS_EVT_OK;
}

static const mos_state_t s_shell_states[SHELL_S_COUNT] = {
    [SHELL_S_TOP] = MOS_STATE(MOS_STATE_NONE, shell_top_handler),
    [SHELL_S_ACTIVE] = MOS_STATE(SHELL_S_TOP, shell_active_handler)
};

/* 初始化日志、Shell 与调试 AO 并注册 AO；仅注册不启动，由 mos_start 启动运行。 */
void app_diag_init(void)
{
    s_rx_head = 0u;
    s_rx_tail = 0u;
    s_rx_overflow_head = 0u;
    s_rx_discard_line = false;
    s_rx_reset_pending = false;
    s_rx_overflow_count = 0u;
    memset(s_rx_ring, 0, sizeof(s_rx_ring));
    mos_log_init(uart_write_bytes);
    mos_log_set_level(MOS_LOG_LEVEL_INFO);

    (void)mos_shell_init(&s_diag.shell, uart_write_bytes);
    mos_shell_bind(&s_diag.shell, NULL, 0u, NULL);
    s_ref_diag.ref_count_fn = app_ref_count;
    s_pool_set.pools = s_pools;
    s_pool_set.count = (uint8_t)(sizeof(s_pools) / sizeof(s_pools[0]));
    (void)mos_shell_mem_add_pool_cmd(&s_diag.shell, &s_pool_group, &s_pool_set);
    (void)mos_shell_mem_add_ref_cmd(&s_diag.shell, &s_ref_group, &s_ref_diag);
    (void)mos_ao_init(&s_diag.shell_ao, &(const mos_ao_cfg_t){
        .name = "shell",
        .user = &s_diag,
        .queue_buf = s_diag.shell_queue,
        .queue_size = (uint8_t)(sizeof(s_diag.shell_queue) / sizeof(s_diag.shell_queue[0])),
        .states = s_shell_states,
        .state_count = SHELL_S_COUNT,
        .initial = SHELL_S_ACTIVE,
        .prio = 1u
    });
    mos_shell_prompt(&s_diag.shell);
}

/* 串口接收 ISR：字节入环形缓冲并通知 AO；函数体内按约定先 mos_isr_enter()、最后 mos_isr_exit()。 */
void app_uart_rx_isr_byte(uint8_t ch)
{
    uint8_t next = (uint8_t)((s_rx_head + 1u) & SHELL_RX_MASK);

    mos_isr_enter();
    if(s_rx_reset_pending)
    {
        if(s_rx_discard_line && ch == '\n')
        {
            s_rx_discard_line = false;
        }
    }
    else if(s_rx_discard_line)
    {
        if(ch == '\n')
        {
            s_rx_discard_line = false;
        }
    }
    else if(next != s_rx_tail)
    {
        s_rx_ring[s_rx_head] = ch;
        s_rx_head = next;
        (void)mos_notify_isr_once(&s_diag.shell_ao, SHELL_EVT_RX, 0u, 0);
    }
    else
    {
        if(s_rx_overflow_count != UINT32_MAX)
        {
            s_rx_overflow_count++;
        }
        s_rx_discard_line = (ch != '\n');
        s_rx_overflow_head = s_rx_head;
        s_rx_reset_pending = true;
    }
    mos_isr_exit();
}

/* 从内存池分配引用对象并拷入一帧，演示 mos_ref 的分配/计数/释放流程。 */
void app_publish_frame_ref(const void *data, uint16_t len)
{
    void *payload;

    if(len > (uint16_t)(mos_pool_block_size(&g_frame_pool) - sizeof(uint32_t)))
    {
        return;
    }

    payload = mos_ref_alloc(&g_frame_pool, len, NULL, NULL);
    if(payload == NULL)
    {
        MOS_LOGW("uart", "frame alloc failed\r\n");
        return;
    }

    memcpy(payload, data, len);
    MOS_LOGI("uart", "frame ready refs=%u\r\n", (unsigned)mos_ref_count(payload));
    (void)mos_ref_release(payload);
}
