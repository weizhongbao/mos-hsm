/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_SESSION_H
#define MOS_SESSION_H

/*
 * ============================================================
 * MOS Common — 请求/响应会话（超时 + 有限重试）
 * ============================================================
 *
 * 只推进会话状态并告诉调用方下一步动作，不发送总线数据、不申请定时器。
 * 典型 AO 用法：
 *   1. start() → 执行 SEND，用 *wait_ms 装 post_later
 *   2. 超时 tick / 定时事件 → on_timeout() → RETRY_SEND 或 FAILED
 *   3. 收到响应 → on_response() → DONE 或忽略错包
 *
 * 与 mos_retry 独立：内置 attempt 计数与固定/可选指数等待，避免强耦合。
 * wait_ms 上限 INT32_MAX。无内部锁。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    MOS_SESS_IDLE = 0u,
    MOS_SESS_WAIT,
    MOS_SESS_DONE,
    MOS_SESS_FAILED
} mos_sess_state_t;

typedef enum
{
    MOS_SESS_ACT_NONE = 0u,
    MOS_SESS_ACT_SEND,       /* 应发起/重发请求；*wait_ms 为本次等待 */
    MOS_SESS_ACT_DONE,       /* 成功结束 */
    MOS_SESS_ACT_FAILED      /* 超时耗尽或取消 */
} mos_sess_action_t;

typedef struct
{
    uint32_t timeout_ms;     /* 单次等待；0 非法 */
    uint16_t max_tries;      /* 总发送次数，含首次；须 >= 1 */
    uint8_t  backoff_mul;    /* 1=固定 timeout；>=2 每次等待 *= mul，封顶 cap_ms */
    uint32_t cap_ms;         /* 退避上限；须 >= timeout_ms */
} mos_sess_cfg_t;

typedef struct
{
    mos_sess_cfg_t  cfg;
    mos_sess_state_t state;
    uint16_t        tries_left;  /* 剩余可发送次数（含当前未发出的） */
    uint32_t        wait_ms;     /* 下一次 SEND 应对应的等待 */
    uint16_t        corr;        /* 可选相关元；0 表示不校验 */
    uint8_t         use_corr;
} mos_session_t;

#if MOS_COMMON_ENABLE_SESSION

bool mos_session_init(mos_session_t *s, const mos_sess_cfg_t *cfg);

/* 开始新事务；写出首次 SEND 与 wait_ms。busy 中调用失败。 */
bool mos_session_start(mos_session_t *s, mos_sess_action_t *act, uint32_t *wait_ms);

/* 可选：启动时绑定相关元，on_response 须匹配才 DONE。 */
bool mos_session_start_corr(mos_session_t *s, uint16_t corr,
                            mos_sess_action_t *act, uint32_t *wait_ms);

/* 等待中收到响应；corr 不匹配则 NONE（仍 WAIT）。 */
bool mos_session_on_response(mos_session_t *s, uint16_t corr,
                             mos_sess_action_t *act);

/* 等待超时：RETRY_SEND（act=SEND）或 FAILED。 */
bool mos_session_on_timeout(mos_session_t *s, mos_sess_action_t *act,
                            uint32_t *wait_ms);

/* 仅 WAIT 中取消 → FAILED；其它状态 act=NONE 不改状态。 */
bool mos_session_cancel(mos_session_t *s, mos_sess_action_t *act);

mos_sess_state_t mos_session_state(const mos_session_t *s);

#endif /* MOS_COMMON_ENABLE_SESSION */

#ifdef __cplusplus
}
#endif

#endif /* MOS_SESSION_H */
