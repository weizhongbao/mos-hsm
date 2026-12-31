/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_RECORDER_H
#define MOS_RECORDER_H

/*
 * ============================================================
 * MOS Common — 定长 RAM 事件/故障记录
 * ============================================================
 *
 * 环形覆盖最旧记录。满员后继续 put 会丢掉最老的一条，并累加
 * overwritten。freeze 后拒绝写入，便于导出故障现场。
 *
 * 这是普通 RAM：不承诺掉电或复位后仍在。若放到 .noinit 段，
 * 需要应用自己做魔数/版本/CRC 校验，本模块不负责恢复。
 *
 * 读出按时间顺序：oldest_index=0 是当前保留的最旧一条，
 * count-1 是最新。复制到调用方结构，不借出内部指针，因此
 * 导出期间仍可能被同一上下文继续 put（除非先 freeze）。
 *
 * 无内部锁。一个 AO 独占，或对 put/read/freeze/clear 统一加锁。
 * 导出和写入应在同一上下文完成，避免读到一半被覆盖。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t time_ms;  /* 调用方时间戳，允许自然回绕 */
    uint32_t arg0;     /* 业务上下文，例如错误寄存器 */
    uint32_t arg1;     /* 第二个业务参数 */
    uint16_t code;     /* 应用定义的事件/故障编号 */
    uint16_t source;   /* 应用定义的模块/AO 编号 */
} mos_record_t;

typedef struct {
    mos_record_t *records;    /* 调用方提供的定长数组 */
    uint16_t      capacity;   /* 数组元素数量，必须 > 0 */
    uint16_t      next;       /* 下一写入下标，满员后在 [0, capacity) 回绕 */
    uint16_t      count;      /* 当前有效记录数，0..capacity */
    uint32_t      overwritten;/* 被覆盖的旧记录总数，饱和 */
    bool          frozen;     /* true：put 直接失败，现场冻结 */
} mos_recorder_t;

#if MOS_COMMON_ENABLE_RECORDER

/* 绑定外部静态数组，并 clear()。 */
bool mos_recorder_init(mos_recorder_t *rec, mos_record_t *storage, uint16_t capacity);

/* 写入一条。冻结、空指针或未 init 返回 false。满员时覆盖最旧。 */
bool mos_recorder_put(mos_recorder_t *rec, const mos_record_t *record);

/*
 * oldest_index=0 为最旧一条。复制到 *out，不借出内部指针。
 * index >= count 时返回 false。
 */
bool mos_recorder_read(const mos_recorder_t *rec, uint16_t oldest_index,
                       mos_record_t *out);

/* frozen=true 拒绝后续 put；false 恢复写入。不影响已有记录。 */
void mos_recorder_freeze(mos_recorder_t *rec, bool frozen);

/* 清空计数、覆盖统计并解除冻结；不擦除底层字节。 */
void mos_recorder_clear(mos_recorder_t *rec);

#endif /* MOS_COMMON_ENABLE_RECORDER */

#ifdef __cplusplus
}
#endif

#endif /* MOS_RECORDER_H */
