/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_BUTTON_H
#define MOS_BUTTON_H

/*
 * ============================================================
 * MOS Common — 单路按键消抖 / 短按 / 长按 / 连发 / 双击
 * ============================================================
 *
 * 纯软件状态机：调用方周期（或边沿后）喂 raw 电平与 now_ms，
 * 本模块不读 GPIO、不申请定时器、不 post。
 *
 * feed() 每次最多产出一个事件；若同拍有多个语义，优先更高优先级：
 *   DOUBLE > LONG > REPEAT > SHORT > PRESS > RELEASE > NONE
 * 实际路径上同拍通常只有一个。
 *
 * 时间用 uint32 毫秒，允许回绕（有符号差比较，间隔须 < 2^31）。
 * 无内部锁；一键一对象，或统一加锁。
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
    MOS_BTN_NONE = 0u,
    MOS_BTN_PRESS,   /* 消抖后稳定按下 */
    MOS_BTN_RELEASE, /* 消抖后稳定抬起（未判短/长时也可单独关注） */
    MOS_BTN_SHORT,   /* 抬起且未达长按；若启用双击则可能推迟到双击窗结束 */
    MOS_BTN_LONG,    /* 按住超过 long_ms（按下期间上报一次） */
    MOS_BTN_REPEAT,  /* 长按后按 repeat_ms 周期连发（0=关闭） */
    MOS_BTN_DOUBLE   /* 双击窗内第二次稳定按下 */
} mos_btn_evt_t;

typedef struct
{
    uint32_t debounce_ms; /* 消抖，建议 10..50；0=边沿即稳 */
    uint32_t long_ms;     /* 长按门槛；0=不产生 LONG/REPEAT */
    uint32_t repeat_ms;   /* 连发周期；0=不连发；须 long_ms>0 */
    uint32_t double_ms;   /* 双击窗；0=不判双击，短按抬起立即 SHORT */
} mos_btn_cfg_t;

typedef struct
{
    mos_btn_cfg_t cfg;
    uint8_t  state;       /* 内部态 */
    uint8_t  stable_down; /* 消抖后电平 */
    uint8_t  raw_down;
    uint8_t  long_sent;
    uint8_t  wait_double;
    uint8_t  double_sent; /* 利用现有对齐填充字节，抑制双击抬起后误报 SHORT */
    uint32_t t_edge;      /* 最近原始边沿或稳态时刻 */
    uint32_t t_long;      /* 进入稳定按下时刻 */
    uint32_t t_repeat;
    uint32_t t_double;    /* 单击抬起时刻 */
} mos_button_t;

#if MOS_COMMON_ENABLE_BUTTON

/* cfg 无效（如 repeat 开但 long=0）返回 false。 */
bool mos_button_init(mos_button_t *btn, const mos_btn_cfg_t *cfg);

/* 喂入当前原始按下电平（true=按下）与单调毫秒时钟。 */
mos_btn_evt_t mos_button_feed(mos_button_t *btn, uint32_t now_ms, bool raw_down);

#endif /* MOS_COMMON_ENABLE_BUTTON */

#ifdef __cplusplus
}
#endif

#endif /* MOS_BUTTON_H */
