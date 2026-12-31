/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_CONF_H
#define MOS_CONF_H

/*
 * ============================================================
 * MOS 编译期配置 — 拷贝后 **只改本文件**
 * ============================================================
 *
 * 改完请核对：各 AO 的 queue storage（queue_size × sizeof(mos_evt_t)）
 * + MOS_MAX_TIMERS × sizeof(mos_timer_t) + 内核静态表。
 *
 * 非 Cortex-M：取消注释 MOS_PORT_ARCH_CUSTOM，并在板级提供
 * mos_critical_enter_save / mos_critical_exit_restore 强符号。
 *
 * 使用 Git submodule / CMake FetchContent 引入时，推荐通过
 * -DMOS_USER_CONF_FILE="my_mos_conf.h"（或在 include 路径提供
 * mos_user_conf.h）注入板级配置，无需改动本文件；也支持直接 -D 覆盖同名宏。
 * ============================================================
 */

/* ---- 内核选择常量（置于外部配置钩子前，便于在用户头中直接选用） ---- */
#define MOS_KERNEL_COOP    1u /* 协作式：main 调 mos_run()，一次处理一个事件，事件间不抢占 */
#define MOS_KERNEL_PREEMPT 2u /* 抢占式：post 后更高优先级 AO 立即抢占，支持抢占阈值与调度锁 */

/* 可选无侵入式外部配置入口 */
#if defined(MOS_USER_CONF_FILE)
#include MOS_USER_CONF_FILE
#elif defined(__has_include)
#if __has_include("mos_user_conf.h")
#include "mos_user_conf.h"
#endif
#endif

/* #define MOS_PORT_ARCH MOS_PORT_ARCH_CUSTOM */

/* Cortex-M 临界区示例（默认 PRIMASK；BASEPRI 配置需按芯片设置优先级位数）。
 * #define MOS_PORT_CRIT_MODE 1u
 * #define MOS_PORT_BASEPRI_PRIO 5u
 * #define MOS_PORT_NVIC_PRIO_BITS 4u
 * #define MOS_PORT_CM7_R0P1_ERRATA 1u
 * #define MOS_PORT_CHECK_ISR_PRIO 1u
 */

/* 仅宿主自测允许 CUSTOM 端口使用空临界区；裸机目标默认必须提供强符号。 */
#ifndef MOS_PORT_ALLOW_NOOP_CRITICAL
#if defined(_WIN32) || defined(__CYGWIN__) || defined(__linux__) || defined(__APPLE__)
#define MOS_PORT_ALLOW_NOOP_CRITICAL 1u
#else
#define MOS_PORT_ALLOW_NOOP_CRITICAL 0u
#endif
#endif

#ifndef MOS_KERNEL
#define MOS_KERNEL MOS_KERNEL_COOP
#endif
#if (MOS_KERNEL != MOS_KERNEL_COOP) && (MOS_KERNEL != MOS_KERNEL_PREEMPT)
#error "MOS_KERNEL must be MOS_KERNEL_COOP or MOS_KERNEL_PREEMPT"
#endif

/* ---- 内核容量 ---- */
#ifndef MOS_MAX_AO
#define MOS_MAX_AO          8u   /* 最大 AO 数，也是最大优先级；就绪位图为 32 位；各 AO queue 由应用静态分配 */
#endif

#if (MOS_MAX_AO == 0u) || (MOS_MAX_AO > 32u)
#error "MOS_MAX_AO must be in range 1..32"
#endif

#ifndef MOS_MAX_ACT_NEST
#define MOS_MAX_ACT_NEST MOS_MAX_AO /* 仅 PREEMPT：同步抢占激活的最大嵌套层数 */
#endif
#if (MOS_MAX_ACT_NEST < 1u) || (MOS_MAX_ACT_NEST > MOS_MAX_AO)
#error "MOS_MAX_ACT_NEST must be in range 1..MOS_MAX_AO"
#endif

#ifndef MOS_MAX_ISR_NEST
#define MOS_MAX_ISR_NEST    4u   /* 仅 PREEMPT：允许的硬件 ISR 嵌套层数 */
#endif
#if (MOS_MAX_ISR_NEST == 0u) || (MOS_MAX_ISR_NEST > 255u)
#error "MOS_MAX_ISR_NEST must be in range 1..255"
#endif

/* 句柄位宽：至少 16 位；默认 32 位以延长槽位代际回绕时间。 */
#ifndef MOS_TIMER_ID_BITS
#define MOS_TIMER_ID_BITS 32u
#endif
#if MOS_TIMER_ID_BITS == 8u
#error "MOS_TIMER_ID_BITS must be at least 16"
#elif (MOS_TIMER_ID_BITS != 16u) && (MOS_TIMER_ID_BITS != 32u)
#error "MOS_TIMER_ID_BITS must be 16 or 32"
#endif

#ifndef MOS_ENABLE_TICKLESS
#define MOS_ENABLE_TICKLESS 0u /* 1=提供 idle 窗口查询，板级负责一次性唤醒和计时。 */
#endif
#if MOS_ENABLE_TICKLESS > 1u
#error "MOS_ENABLE_TICKLESS must be 0 or 1"
#endif

#ifndef MOS_TICKLESS_MIN_SLEEP_MS
#define MOS_TICKLESS_MIN_SLEEP_MS 2u /* 小于此窗口不进入 tickless 休眠。 */
#endif
#if (MOS_TICKLESS_MIN_SLEEP_MS < 1u) || (MOS_TICKLESS_MIN_SLEEP_MS > 0x7FFFFFFFu)
#error "TICKLESS_MIN_SLEEP_MS must be in range 1..0x7FFFFFFF"
#endif

#ifndef MOS_ENABLE_PM_LOCK
#define MOS_ENABLE_PM_LOCK MOS_ENABLE_TICKLESS /* 可独立启用；禁用时不导出空实现。 */
#endif
#if (MOS_ENABLE_PM_LOCK != 0u) && (MOS_ENABLE_PM_LOCK != 1u)
#error "ENABLE_PM_LOCK must be 0 or 1"
#endif

#ifndef MOS_MAX_TIMERS
#define MOS_MAX_TIMERS      16u  /* 全局软件定时器槽；最大 255，以便用一个字节索引。 */
#endif
#if (MOS_MAX_TIMERS == 0u) || (MOS_MAX_TIMERS > 255u)
#error "MOS_MAX_TIMERS must be in range 1..255"
#endif

#ifndef MOS_ENABLE_TIMER_PERIODIC
#define MOS_ENABLE_TIMER_PERIODIC 1u /* 1=提供固定频率周期定时器 API。 */
#endif
#if (MOS_ENABLE_TIMER_PERIODIC != 0u) && (MOS_ENABLE_TIMER_PERIODIC != 1u)
#error "MOS_ENABLE_TIMER_PERIODIC must be 0 or 1"
#endif

/* 定时器到期满队重试已移除：满队直接丢弃，并通过统计、故障位和 mos_on_overflow 暴露，
 * 由应用按 q_high_water 配足队列，而不是由内核静默补投。 */
#ifdef MOS_TIMER_MAX_POST_RETRIES
#error "MOS_TIMER_MAX_POST_RETRIES has been removed: expired timers are dropped and reported on a full queue"
#endif

#ifndef MOS_MAX_HSM_DEPTH
#define MOS_MAX_HSM_DEPTH   8u   /* entry/exit/父链临时路径栈深度 */
#endif
#if (MOS_MAX_HSM_DEPTH == 0u) || (MOS_MAX_HSM_DEPTH > 255u)
#error "MOS_MAX_HSM_DEPTH must be in range 1..255"
#endif

#ifndef MOS_AO_MAX_COMP
#define MOS_AO_MAX_COMP     4u   /* 每个 AO 的正交组件槽数；0= 移除组件注册表及 mos_ao_comp_* API */
#endif
#if MOS_AO_MAX_COMP > 255u
#error "MOS_AO_MAX_COMP must be in range 0..255"
#endif

#ifndef MOS_TOPIC_MAX
#define MOS_TOPIC_MAX       4u   /* publish/subscribe 主题数 */
#endif
#if (MOS_TOPIC_MAX == 0u) || (MOS_TOPIC_MAX > 255u)
#error "MOS_TOPIC_MAX must be in range 1..255"
#endif

#ifndef MOS_ENABLE_PUBSUB
#define MOS_ENABLE_PUBSUB   1u   /* 0= 移除订阅表及 publish/subscribe API */
#endif

#ifndef MOS_ENABLE_DEFER
#define MOS_ENABLE_DEFER    1u   /* 0= 移除 defer/recall API */
#endif

#ifndef MOS_ENABLE_STATS
#define MOS_ENABLE_STATS    1u   /* 0= 去掉 stats API 与计数开销 */
#endif

#ifndef MOS_ENABLE_HSM_HISTORY
#define MOS_ENABLE_HSM_HISTORY 0u /* 1=复合态深/浅历史；需配对提供 hist 与 hist_len */
#endif

#ifndef MOS_ENABLE_CAL_SERVICE
#define MOS_ENABLE_CAL_SERVICE 0u /* 1=日历服务 AO（mos_cal_service + mos_calendar）；本工程未用 */
#endif

#ifndef MOS_ENABLE_PROF
#define MOS_ENABLE_PROF     0u   /* 1=事件 RTC 耗时剖析（mos_prof）；产品保持 0，
                                  * 编译期移除 dispatch 测量点与数据区 */
#endif

#if (MOS_ENABLE_PUBSUB > 1u) || (MOS_ENABLE_DEFER > 1u) || (MOS_ENABLE_STATS > 1u) || \
    (MOS_ENABLE_HSM_HISTORY > 1u) || (MOS_ENABLE_CAL_SERVICE > 1u) || \
    (MOS_ENABLE_PROF > 1u)
#error "MOS ENABLE switches must be 0 or 1"
#endif

#ifndef MOS_ENABLE_TRACE
#define MOS_ENABLE_TRACE    1u   /* 0=编译期移除 trace_* 五个观测钩子的调用点与
                                  * weak 默认实现（尺寸优先的量产档）；只影响纯
                                  * 观测，on_overflow/on_discard/on_assert 等
                                  * 功能性钩子不受此开关管辖 */
#endif
#if MOS_ENABLE_TRACE > 1u
#error "MOS_ENABLE_TRACE must be 0 or 1"
#endif

#if MOS_ENABLE_PROF
#ifndef MOS_PROF_OVERRUN_DEPTH
#define MOS_PROF_OVERRUN_DEPTH 16u /* 超阈值样本环形缓冲条数 */
#endif
#if (MOS_PROF_OVERRUN_DEPTH == 0u) || (MOS_PROF_OVERRUN_DEPTH > 255u)
#error "MOS_PROF_OVERRUN_DEPTH must be in range 1..255"
#endif

#ifndef MOS_PROF_THRESHOLD_US
#define MOS_PROF_THRESHOLD_US 1000u /* 默认超阈值（µs）；0=只聚合不记 overrun */
#endif
#endif /* MOS_ENABLE_PROF */

/* ---- 日志（mos_log.c） ---- */
#ifndef MOS_LOG_COMPILE_LEVEL
#define MOS_LOG_COMPILE_LEVEL 3u /* 编译期上限；3=INFO，见 mos_log.h */
#endif

#ifndef MOS_LOG_BUF_SIZE
#define MOS_LOG_BUF_SIZE         128u /* 单条格式化日志缓冲字节数；至少 1。 */
#endif
#if MOS_LOG_BUF_SIZE == 0u
#error "MOS_LOG_BUF_SIZE must be at least 1"
#endif

#ifndef MOS_LOG_MAX_TAG_LEVELS
#define MOS_LOG_MAX_TAG_LEVELS   4u /* TAG 等级覆盖表容量，单位：项。 */
#endif

#ifndef MOS_LOG_MAX_TAG_FILTERS
#define MOS_LOG_MAX_TAG_FILTERS  4u /* TAG 白名单容量，单位：项。 */
#endif

#ifndef MOS_LOG_TAG_MAX_LEN
#define MOS_LOG_TAG_MAX_LEN      7u /* 日志 TAG 最大字符数，不含结尾 NUL。 */
#endif

/* ---- Shell（mos_shell.c） ---- */
/* 目标端应指定声明 NVIC_SystemReset() 的 CMSIS/芯片头文件。 */
/* #define MOS_SHELL_PLATFORM_HEADER "n32wb03x.h" */

#ifndef MOS_SHELL_ENABLE_LOG
#define MOS_SHELL_ENABLE_LOG          1u /* 0=隐藏日志命令，1=启用；取值 0/1。 */
#endif

#ifndef MOS_SHELL_ENABLE_STATS
#define MOS_SHELL_ENABLE_STATS        MOS_ENABLE_STATS /* 0=隐藏统计命令，1=启用；取值 0/1。 */
#endif

#ifndef MOS_SHELL_ENABLE_PROF
#define MOS_SHELL_ENABLE_PROF         MOS_ENABLE_PROF /* 0=隐藏 prof 命令；默认随 MOS_ENABLE_PROF */
#endif

#ifndef MOS_SHELL_ENABLE_AO
#define MOS_SHELL_ENABLE_AO           1u /* 0=隐藏 AO 查询命令，1=启用；取值 0/1。 */
#endif

#ifndef MOS_SHELL_ENABLE_TIMER
#define MOS_SHELL_ENABLE_TIMER        1u /* 0=隐藏定时器命令，1=启用；取值 0/1。 */
#endif

#ifndef MOS_SHELL_ENABLE_PUBSUB
#define MOS_SHELL_ENABLE_PUBSUB       MOS_ENABLE_PUBSUB /* 0=隐藏订阅命令，1=启用；取值 0/1。 */
#endif

#ifndef MOS_SHELL_ENABLE_RESET
#define MOS_SHELL_ENABLE_RESET        0u /* 目标已提供 CMSIS NVIC_SystemReset 时再开启 */
#endif

#ifndef MOS_SHELL_LINE_SIZE
#define MOS_SHELL_LINE_SIZE          64u /* 命令行缓冲字节数，含结尾 NUL；范围 2..256。 */
#endif

#if (MOS_SHELL_LINE_SIZE < 2u) || (MOS_SHELL_LINE_SIZE > 256u)
#error "MOS_SHELL_LINE_SIZE must be in range 2..256 (len/cursor_pos are uint8_t)"
#endif

#ifndef MOS_SHELL_MAX_ARGS
#define MOS_SHELL_MAX_ARGS            8u /* 最多解析参数数；使用 uint8_t 计数，范围 1..255。 */
#endif

#ifndef MOS_SHELL_PRINTF_BUF_SIZE
#define MOS_SHELL_PRINTF_BUF_SIZE   128u /* Shell 格式化输出缓冲字节数；至少 1。 */
#endif

#ifndef MOS_SHELL_HISTORY_DEPTH
#define MOS_SHELL_HISTORY_DEPTH      4u  /* 0=关；↑/↓ 历史行数 */
#endif

#if MOS_SHELL_HISTORY_DEPTH > 255u
#error "MOS_SHELL_HISTORY_DEPTH must be in range 0..255"
#endif

#if (MOS_SHELL_ENABLE_LOG > 1u) || (MOS_SHELL_ENABLE_STATS > 1u) || \
    (MOS_SHELL_ENABLE_PROF > 1u) || (MOS_SHELL_ENABLE_AO > 1u) || \
    (MOS_SHELL_ENABLE_TIMER > 1u) || (MOS_SHELL_ENABLE_PUBSUB > 1u) || \
    (MOS_SHELL_ENABLE_RESET > 1u)
#error "MOS_SHELL_ENABLE_* switches must be 0 or 1"
#endif

#if MOS_SHELL_ENABLE_PUBSUB && !MOS_ENABLE_PUBSUB
#error "MOS_SHELL_ENABLE_PUBSUB requires MOS_ENABLE_PUBSUB"
#endif

#if MOS_SHELL_ENABLE_STATS && !MOS_ENABLE_STATS
#error "MOS_SHELL_ENABLE_STATS requires MOS_ENABLE_STATS"
#endif

#if MOS_SHELL_ENABLE_PROF && !MOS_ENABLE_PROF
#error "MOS_SHELL_ENABLE_PROF requires MOS_ENABLE_PROF"
#endif

#if MOS_SHELL_ENABLE_RESET && !defined(MOS_SHELL_PLATFORM_HEADER) && \
    !defined(_WIN32) && !defined(__CYGWIN__) && !defined(__linux__) && \
    !defined(__APPLE__)
#error "MOS_SHELL_ENABLE_RESET requires MOS_SHELL_PLATFORM_HEADER on target"
#endif

/*
 * 参数 A/B 页（mos_cfg_ab.c，可选）：
 * 不占内核 RAM。应用提供参数 struct 与两页 Flash 端口。
 * 可在包含 mos_cfg_ab.h 前覆盖 MOS_CFG_AB_MAGIC / MOS_CFG_AB_COMMIT_MARK。
 */

#endif /* MOS_CONF_H */
