/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_FRAMER_H
#define MOS_FRAMER_H

/*
 * ============================================================
 * MOS Common — 字节流组帧
 * ============================================================
 *
 * 从逐字节输入拼出一帧，三种边界，互斥选用：
 *
 *   FIXED     收满 frame_length 字节即成帧
 *   DELIMITER 遇到单字节分隔符成帧；分隔符本身不写入帧
 *   IDLE      由调用方在“线路空闲”时调 mos_framer_idle() 成帧
 *             （例如 UART 空闲中断、或超时定时器到期）
 *
 * 持有协议（避免消费期间缓冲区被覆盖）：
 *   put/idle 返回 FRAME_READY 后，ready 置位，后续 put/idle 一律
 *   返回 BUSY 并丢掉新字节（busy_drop_count++）。调用方用
 *   mos_framer_frame() 取指针，处理或复制完毕后必须
 *   mos_framer_release() 才能收下一帧。
 *
 * 溢出：当前帧尚未成帧却已写满 capacity 时进入 dropping。
 *   FIXED/IDLE：丢弃直到 reset，或 IDLE 模式下一次 idle() 清掉半帧；
 *   DELIMITER：继续丢字节，直到下一个分隔符，再开始新帧。
 *
 * 空帧：分隔符紧挨着出现、或 idle() 时 length==0，返回 MORE，不成帧。
 *
 * 并发契约：内部无锁/无内存屏障，所有 API 必须在同一执行上下文（AO）调用，勿跨 ISR/AO 并发访问。
 * 帧指针只在 release 前有效，需要跨事件保存时先 memcpy。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MOS_FRAMER_MODE_FIXED = 0,  /* 定长 */
    MOS_FRAMER_MODE_DELIMITER,  /* 单字节分隔符 */
    MOS_FRAMER_MODE_IDLE        /* 空闲/超时定界 */
} mos_framer_mode_t;

typedef enum {
    MOS_FRAMER_MORE = 0,     /* 还需要更多字节，或空闲边界上没有数据 */
    MOS_FRAMER_FRAME_READY,  /* 完整帧已保持，须 frame()+release() */
    MOS_FRAMER_OVERFLOW,     /* 本字节导致超出 capacity，进入丢弃 */
    MOS_FRAMER_BUSY          /* 上一帧未 release，或对象/模式无效 */
} mos_framer_result_t;

typedef struct {
    uint8_t          *buffer;          /* 调用方提供的帧缓冲区 */
    uint16_t          capacity;        /* 缓冲区容量，也是单帧上限 */
    uint16_t          length;          /* 当前正在拼或已保持的帧长度 */
    uint16_t          fixed_length;    /* FIXED 模式目标长度 */
    uint8_t           delimiter;       /* DELIMITER 模式终止字节，不入帧 */
    mos_framer_mode_t mode;          /* FIXED/DELIMITER/IDLE，决定帧边界规则 */
    bool              ready;           /* true：frame() 可读，拒绝新输入 */
    bool              dropping;        /* true：本帧已溢出，等到边界再同步 */
    uint32_t          frame_count;     /* 成功成帧次数，饱和 */
    uint32_t          overflow_count;  /* 溢出次数，饱和 */
    uint32_t          busy_drop_count; /* ready 期间被丢掉的字节数，饱和 */
} mos_framer_t;

#if MOS_COMMON_ENABLE_FRAMER

/* 帧缓冲由调用方提供并在 release 前保持有效；对象不加锁，不可并发 put/frame。
 * put 可在 ISR 调用；FRAME_READY 后应尽快 frame/release，ready 期间输入会丢弃。
 */
/* 固定长度模式；frame_length 必须在 1..capacity，失败不保证 *framer 内容。 */
bool mos_framer_init_fixed(mos_framer_t *framer, void *buffer,
                           uint16_t capacity, uint16_t frame_length);

/* 分隔符模式；delimiter 可以是任意字节，包括 0x00 / '\n' / 0x7E。 */
bool mos_framer_init_delimiter(mos_framer_t *framer, void *buffer,
                               uint16_t capacity, uint8_t delimiter);

/* IDLE 模式以调用 mos_framer_idle() 作为帧边界；容量必须非零。 */
bool mos_framer_init_idle(mos_framer_t *framer, void *buffer, uint16_t capacity);

/* 丢掉半帧和 ready/dropping 状态；诊断计数保留。 */
void mos_framer_reset(mos_framer_t *framer);

/* 喂一个字节。ISR 里调用也可以，但 FRAME_READY 后仍须尽快 release。 */
mos_framer_result_t mos_framer_put(mos_framer_t *framer, uint8_t byte);

/* 仅 IDLE 模式：宣告线路空闲。length>0 则成帧，否则返回 MORE。 */
mos_framer_result_t mos_framer_idle(mos_framer_t *framer);

/* 取出当前保持帧的借用指针和长度；数据在 release 前有效，未 ready 返回 false。 */
bool mos_framer_frame(const mos_framer_t *framer,
                      const uint8_t **data, uint16_t *length);

/* 释放保持，允许下一帧。未 ready 时为空操作。 */
void mos_framer_release(mos_framer_t *framer);

#endif /* MOS_COMMON_ENABLE_FRAMER */

#ifdef __cplusplus
}
#endif

#endif /* MOS_FRAMER_H */
