/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_COMMON_CONF_H
#define MOS_COMMON_CONF_H

/*
 * ============================================================
 * MOS Common — 编译期裁剪与移植钩子
 * ============================================================
 *
 * 本目录是 mos（COOP/PREEMPT）共用的无内核依赖工具集：不 malloc、不浮点、
 * 不调用调度器。复制到工程后 **只改本文件**（或用编译器 -D 覆盖宏）。
 *
 * 开关取值只能是 0 或 1。置 0 后对应 .h 不再声明 API，对应 .c 整文件
 * 编译为空；工程里只加入实际用到的 .c，不要把 *_selftest.c 链进固件。
 *
 * 并发约定（各模块相同）：
 *   - 默认由一个 AO 独占，或调用方对同一对象的全部入口统一加锁
 *   - mos_ring 与 mos_ping_pong 是例外：允许 ISR 单生产者 + AO 单消费者，无需额外外层锁
 *   - 不要把同一对象同时交给多个抢占上下文直接改
 * ============================================================
 */

/* 可选无侵入式外部配置入口：通过 -DMOS_COMMON_USER_CONF_FILE="my_conf.h"
 * 或在 include 路径提供 mos_common_user_conf.h 覆盖下方默认开关。 */
#if defined(MOS_COMMON_USER_CONF_FILE)
#include MOS_COMMON_USER_CONF_FILE
#elif defined(__has_include)
#if __has_include("mos_common_user_conf.h")
#include "mos_common_user_conf.h"
#endif
#endif

/* ---------- 第一批：组帧 / 校验 / 健康监督 ---------- */

#ifndef MOS_COMMON_ENABLE_RING
#define MOS_COMMON_ENABLE_RING       1u  /* 固定元素 SPSC 环形队列 */
#endif

#ifndef MOS_COMMON_ENABLE_CRC
#define MOS_COMMON_ENABLE_CRC        1u  /* XOR/SUM8 与 CRC-16/32 */
#endif

#ifndef MOS_COMMON_ENABLE_FRAMER
#define MOS_COMMON_ENABLE_FRAMER     1u  /* 定长 / 分隔符 / 空闲超时组帧 */
#endif

#ifndef MOS_COMMON_ENABLE_SUPERVISOR
#define MOS_COMMON_ENABLE_SUPERVISOR 1u  /* 模块报活与硬件喂狗许可 */
#endif

/* ---------- 重试 / 记录 / 参数表 ---------- */

#ifndef MOS_COMMON_ENABLE_RETRY
#define MOS_COMMON_ENABLE_RETRY      1u  /* 有限重试 + 固定/指数退避 */
#endif

#ifndef MOS_COMMON_ENABLE_RECORDER
#define MOS_COMMON_ENABLE_RECORDER   1u  /* 定长 RAM 故障/事件记录 */
#endif

#ifndef MOS_COMMON_ENABLE_PARAM
#define MOS_COMMON_ENABLE_PARAM      1u  /* 描述表参数 + 事务式校验/存储 */
#endif

#ifndef MOS_COMMON_ENABLE_CALENDAR
#define MOS_COMMON_ENABLE_CALENDAR   1u  /* 公历墙钟规则 → 下次 UTC 秒（纯计算） */
#endif

#ifndef MOS_COMMON_ENABLE_BUTTON
#define MOS_COMMON_ENABLE_BUTTON     1u  /* 按键消抖/短长按/连发/双击 */
#endif

#ifndef MOS_COMMON_ENABLE_FILTER
#define MOS_COMMON_ENABLE_FILTER     1u  /* 滑动平均/中值3/限幅 */
#endif

#ifndef MOS_COMMON_ENABLE_SESSION
#define MOS_COMMON_ENABLE_SESSION    1u  /* 请求响应超时与有限重试 */
#endif

#ifndef MOS_COMMON_ENABLE_DEADLINE
#define MOS_COMMON_ENABLE_DEADLINE   1u  /* 多槽作业软超时表 */
#endif

#ifndef MOS_COMMON_ENABLE_TLV
#define MOS_COMMON_ENABLE_TLV        1u  /* Tag+Len+Value 短载荷编解码 */
#endif

#ifndef MOS_COMMON_ENABLE_SAMPLER
#define MOS_COMMON_ENABLE_SAMPLER    1u  /* 多通道采样周期表 */
#endif

#ifndef MOS_COMMON_ENABLE_POWER_GATE
#define MOS_COMMON_ENABLE_POWER_GATE 1u  /* 休眠否决位图 */
#endif

#ifndef MOS_COMMON_ENABLE_REC_STORE
#define MOS_COMMON_ENABLE_REC_STORE  1u  /* recorder 整包落盘（需 RECORDER+CRC） */
#endif

#ifndef MOS_COMMON_ENABLE_OTA
#define MOS_COMMON_ENABLE_OTA        1u  /* 暂存区 OTA 请求/结果+Boot 回写（需 CRC） */
#endif

#ifndef MOS_COMMON_ENABLE_BATTERY
#define MOS_COMMON_ENABLE_BATTERY    1u  /* 电压查表 SOC（滤波+充放迟滞） */
#endif

#ifndef MOS_COMMON_ENABLE_MODBUS
#define MOS_COMMON_ENABLE_MODBUS     1u  /* Modbus RTU PDU/ADU 编解码（需 CRC） */
#endif

#ifndef MOS_COMMON_ENABLE_COBS
#define MOS_COMMON_ENABLE_COBS       1u  /* COBS 编解码 */
#endif

#ifndef MOS_COMMON_ENABLE_FRAME_PARSER
#define MOS_COMMON_ENABLE_FRAME_PARSER 1u /* 头+长度+校验组帧（需 CRC） */
#endif

#ifndef MOS_COMMON_ENABLE_YMODEM
#define MOS_COMMON_ENABLE_YMODEM     1u  /* YMODEM 收发（需 CRC） */
#endif

#ifndef MOS_COMMON_ENABLE_PID
#define MOS_COMMON_ENABLE_PID        1u  /* 定点 PID */
#endif

#ifndef MOS_COMMON_ENABLE_NVS
#define MOS_COMMON_ENABLE_NVS        1u  /* Zephyr 风格 NVS 键值（需 CRC） */
#endif

#ifndef MOS_COMMON_ENABLE_SHA256
#define MOS_COMMON_ENABLE_SHA256     1u  /* SHA-256 流式摘要 */
#endif

#ifndef MOS_COMMON_ENABLE_BASE64
#define MOS_COMMON_ENABLE_BASE64     1u  /* RFC4648 Base64 */
#endif

#ifndef MOS_COMMON_ENABLE_FAULT_RECORD
#define MOS_COMMON_ENABLE_FAULT_RECORD 1u /* .noinit 故障快照（需 CRC） */
#endif

#ifndef MOS_COMMON_ENABLE_JSON_EMIT
#define MOS_COMMON_ENABLE_JSON_EMIT  1u  /* 有界缓冲 JSON 生成器 */
#endif

#ifndef MOS_COMMON_ENABLE_JSON_EMIT_FLOAT
#define MOS_COMMON_ENABLE_JSON_EMIT_FLOAT 0u /* 手写定点 float；默认关（无软浮点） */
#endif

#ifndef MOS_COMMON_ENABLE_FRB
#define MOS_COMMON_ENABLE_FRB        1u  /* Flash 环形记录缓冲（需 CRC） */
#endif

#ifndef MOS_COMMON_ENABLE_PING_PONG
#define MOS_COMMON_ENABLE_PING_PONG  1u  /* DMA 双半区 ping-pong */
#endif

#if (MOS_COMMON_ENABLE_RETRY > 1u) || (MOS_COMMON_ENABLE_RECORDER > 1u) || \
    (MOS_COMMON_ENABLE_PARAM > 1u) || (MOS_COMMON_ENABLE_CALENDAR > 1u) || \
    (MOS_COMMON_ENABLE_BUTTON > 1u) || (MOS_COMMON_ENABLE_FILTER > 1u) || \
    (MOS_COMMON_ENABLE_SESSION > 1u) || (MOS_COMMON_ENABLE_DEADLINE > 1u) || \
    (MOS_COMMON_ENABLE_TLV > 1u) || (MOS_COMMON_ENABLE_SAMPLER > 1u) || \
    (MOS_COMMON_ENABLE_POWER_GATE > 1u) || (MOS_COMMON_ENABLE_REC_STORE > 1u) || \
    (MOS_COMMON_ENABLE_OTA > 1u) || (MOS_COMMON_ENABLE_BATTERY > 1u) || \
    (MOS_COMMON_ENABLE_MODBUS > 1u) || (MOS_COMMON_ENABLE_COBS > 1u) || \
    (MOS_COMMON_ENABLE_FRAME_PARSER > 1u) || (MOS_COMMON_ENABLE_YMODEM > 1u) || \
    (MOS_COMMON_ENABLE_PID > 1u) || (MOS_COMMON_ENABLE_NVS > 1u) || \
    (MOS_COMMON_ENABLE_SHA256 > 1u) || (MOS_COMMON_ENABLE_BASE64 > 1u) || \
    (MOS_COMMON_ENABLE_FAULT_RECORD > 1u) || (MOS_COMMON_ENABLE_JSON_EMIT > 1u) || \
    (MOS_COMMON_ENABLE_JSON_EMIT_FLOAT > 1u) || (MOS_COMMON_ENABLE_FRB > 1u) || \
    (MOS_COMMON_ENABLE_PING_PONG > 1u) || \
    (MOS_COMMON_ENABLE_RING > 1u) || (MOS_COMMON_ENABLE_CRC > 1u) || \
    (MOS_COMMON_ENABLE_FRAMER > 1u) || (MOS_COMMON_ENABLE_SUPERVISOR > 1u)
#error "MOS_COMMON_ENABLE_* switches must be 0 or 1"
#endif

#if (MOS_COMMON_ENABLE_JSON_EMIT_FLOAT != 0u) && \
    (MOS_COMMON_ENABLE_JSON_EMIT == 0u)
#error "MOS_COMMON_ENABLE_JSON_EMIT_FLOAT requires JSON_EMIT"
#endif

#if (MOS_COMMON_ENABLE_REC_STORE != 0u) && \
    ((MOS_COMMON_ENABLE_RECORDER == 0u) || (MOS_COMMON_ENABLE_CRC == 0u))
#error "MOS_COMMON_ENABLE_REC_STORE requires RECORDER and CRC"
#endif

#if (MOS_COMMON_ENABLE_OTA != 0u) && (MOS_COMMON_ENABLE_CRC == 0u)
#error "MOS_COMMON_ENABLE_OTA requires CRC"
#endif

#if (MOS_COMMON_ENABLE_MODBUS != 0u) && (MOS_COMMON_ENABLE_CRC == 0u)
#error "MOS_COMMON_ENABLE_MODBUS requires CRC"
#endif

#if (MOS_COMMON_ENABLE_FRAME_PARSER != 0u) && (MOS_COMMON_ENABLE_CRC == 0u)
#error "MOS_COMMON_ENABLE_FRAME_PARSER requires CRC"
#endif

#if (MOS_COMMON_ENABLE_YMODEM != 0u) && (MOS_COMMON_ENABLE_CRC == 0u)
#error "MOS_COMMON_ENABLE_YMODEM requires CRC"
#endif

#if (MOS_COMMON_ENABLE_NVS != 0u) && (MOS_COMMON_ENABLE_CRC == 0u)
#error "MOS_COMMON_ENABLE_NVS requires CRC"
#endif

#if (MOS_COMMON_ENABLE_FAULT_RECORD != 0u) && (MOS_COMMON_ENABLE_CRC == 0u)
#error "MOS_COMMON_ENABLE_FAULT_RECORD requires CRC"
#endif

#if (MOS_COMMON_ENABLE_FRB != 0u) && (MOS_COMMON_ENABLE_CRC == 0u)
#error "MOS_COMMON_ENABLE_FRB requires CRC"
#endif

/*
 * 编译器内存屏障，不是 CPU DMB/DSB。
 *
 * mos_ring 在单核 MCU 上靠 SPSC + 序号发布实现无锁：必须先写完槽数据，
 * 再发布 head；先读完槽数据，再发布 tail。没有这道屏障，优化器可能把
 * memcpy 与 volatile 序号访问重排，消费者会读到半写入元素。
 *
 * 多核或不保证 store 对 ISR/线程立即可见的平台，需要换成硬件屏障，
 * 或改用带锁的队列，不要只依赖本宏。
 */
#ifndef MOS_COMMON_MEMORY_BARRIER
#if defined(__GNUC__) || defined(__clang__) || \
    (defined(__ARMCC_VERSION) && (__ARMCC_VERSION >= 6010050))
#define MOS_COMMON_MEMORY_BARRIER() __asm__ volatile ("" : : : "memory")
#elif defined(__CC_ARM) || defined(__ARMCC_VERSION)
#define MOS_COMMON_MEMORY_BARRIER() __schedule_barrier()
#elif defined(__ICCARM__)
#define MOS_COMMON_MEMORY_BARRIER() __asm volatile ("")
#else
#define MOS_COMMON_MEMORY_BARRIER() do { } while(0)
#endif
#endif

#endif /* MOS_COMMON_CONF_H */
