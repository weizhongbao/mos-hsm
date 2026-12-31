/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_FRB_H
#define MOS_FRB_H

/*
 * ============================================================
 * MOS Common — Flash 环形记录缓冲（FRB）
 * ============================================================
 *
 * 磁盘布局：
 *   分区 → N 个等长扇区；每扇区：SectorHdr + Slot0..K；
 *   Slot = {seq, timestamp, flags, type} + data[data_size] + CRC16(MODBUS)
 *   + 4B 对齐填充。写满自动回卷覆盖最旧扇区；flags 初值 0xFF，
 *   记录 CRC 不包含 flags，以便标记只需清位（Flash 1→0 单向）。
 *
 * 几何由 init 参数给出（sector_size × sector_count，≥2 扇区）。
 * 读写擦经 ops 回调；无内部锁，调用方 AO 串行化。
 * 依赖 MOS_COMMON_ENABLE_CRC（mos_crc16_modbus）。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MOS_FRB_MAX_DATA_SIZE
#define MOS_FRB_MAX_DATA_SIZE 256u
#endif

#define MOS_FRB_SEQ_EMPTY 0xFFFFFFFFu
#define MOS_FRB_MAGIC     0x46524221u /* "FRB!" */

/* 标记位：初始 0xFF，置标记=清位（Flash 单向写），不可撤销。 */
#define MOS_FRB_MARK_PROCESSED (1u << 0)
#define MOS_FRB_MARK_UPLOADED  (1u << 1)
#define MOS_FRB_MARK_CONFIRMED (1u << 2)
#define MOS_FRB_MARK_RETRY     (1u << 3)
#define MOS_FRB_MARK_ERROR     (1u << 4)
#define MOS_FRB_MARK_USER1     (1u << 5)
#define MOS_FRB_MARK_USER2     (1u << 6)
#define MOS_FRB_MARK_DELETED   (1u << 7)

enum
{
    MOS_FRB_OK = 0,
    MOS_FRB_ERR_ARG = -1,
    MOS_FRB_ERR_IO = -2,
    MOS_FRB_ERR_NOT_FOUND = -3,
    MOS_FRB_ERR_CRC = -4,
    MOS_FRB_ERR_NOT_READY = -5,
    MOS_FRB_ERR_STORAGE = -6,
    MOS_FRB_ERR_FULL = -7
};

typedef struct
{
    uint32_t magic;
    uint16_t erase_count;
    uint8_t  status;
    uint8_t  reserved;
} mos_frb_sector_hdr_t;

typedef struct
{
    uint32_t seq;
    uint32_t timestamp;
    uint8_t  flags;
    uint8_t  type;
    uint16_t reserved;
} mos_frb_record_hdr_t;

typedef struct
{
    uint32_t seq;
    uint32_t timestamp;
    uint8_t  flags;
    uint8_t  type;
    uint16_t sector;
    uint16_t offset;
} mos_frb_record_info_t;

typedef int (*mos_frb_read_fn_t)(uint32_t offset, void *buf, size_t len,
                                 void *user);
typedef int (*mos_frb_write_fn_t)(uint32_t offset, const void *buf, size_t len,
                                  void *user);
typedef int (*mos_frb_erase_fn_t)(uint32_t offset, size_t len, void *user);

typedef struct
{
    mos_frb_read_fn_t  read_fn;
    mos_frb_write_fn_t write_fn;
    mos_frb_erase_fn_t erase_fn;
    void              *user;
} mos_frb_ops_t;

typedef struct
{
    mos_frb_ops_t ops;
    uint16_t      sector_size;        /* 扇区字节数 */
    uint16_t      sector_count;       /* ≥2 */
    uint16_t      data_size;          /* 用户载荷定长 */
    uint16_t      record_size;        /* hdr+data+crc+pad */
    uint16_t      records_per_sector; /* 每扇区槽数 */
    uint32_t      total_records;      /* 容量（槽总数） */

    uint32_t write_seq;      /* 下一写入序号 */
    uint16_t write_sector;   /* 当前写扇区 */
    uint16_t write_offset;   /* 扇区内下一槽偏移 */
    uint32_t oldest_seq;     /* 最旧有效序号 */
    uint16_t oldest_sector;
    uint16_t oldest_offset;
    uint32_t valid_count;    /* 有效记录数（非空且 CRC 过） */

    uint8_t work_buf[((12u + MOS_FRB_MAX_DATA_SIZE + 2u) + 3u) & ~3u]; /* 组帧暂存（含 4B 对齐填充） */
    bool    initialized;
} mos_frb_t;

/* 遍历回调：返回非 0 终止遍历。 */
typedef int (*mos_frb_walk_cb_t)(const mos_frb_record_info_t *info,
                                 const void *data, void *arg);

#if MOS_COMMON_ENABLE_FRB

/* 绑定 ops/几何并扫描布局；data_size≤MOS_FRB_MAX_DATA_SIZE。 */
int mos_frb_init(mos_frb_t *frb, const mos_frb_ops_t *ops, uint16_t sector_size,
                 uint16_t sector_count, uint16_t data_size);
/* 擦全部分区并重建空扇区头（破坏性）。 */
int mos_frb_format(mos_frb_t *frb);

/* 追加记录（type=0）；满则覆盖最旧扇区。 */
int mos_frb_write(mos_frb_t *frb, const void *data, uint32_t timestamp);
int mos_frb_write_with_type(mos_frb_t *frb, const void *data, uint32_t timestamp,
                            uint8_t type);

int mos_frb_read_by_seq(mos_frb_t *frb, uint32_t seq, void *data,
                        uint32_t *timestamp);
/* index：0=最旧，正数向前；负数从最新倒数（-1=最新）。 */
int mos_frb_read_by_index(mos_frb_t *frb, int32_t index, void *data,
                          uint32_t *timestamp);
int mos_frb_read_latest(mos_frb_t *frb, void *data, uint32_t *timestamp);
int mos_frb_read_oldest(mos_frb_t *frb, void *data, uint32_t *timestamp);
int mos_frb_get_record_info(mos_frb_t *frb, uint32_t seq,
                            mos_frb_record_info_t *info);

/* 置标记：flags &= ~mark（Flash 1→0）；不可撤销。 */
int mos_frb_mark(mos_frb_t *frb, uint32_t seq, uint8_t mark);
int mos_frb_is_marked(mos_frb_t *frb, uint32_t seq, uint8_t mark, bool *result);
int mos_frb_get_flags(mos_frb_t *frb, uint32_t seq, uint8_t *flags);

uint32_t mos_frb_count(mos_frb_t *frb);    /* 有效条数 */
uint32_t mos_frb_capacity(mos_frb_t *frb); /* 槽容量 */
uint32_t mos_frb_get_latest_seq(mos_frb_t *frb);
uint32_t mos_frb_get_oldest_seq(mos_frb_t *frb);
bool     mos_frb_is_empty(mos_frb_t *frb);
bool     mos_frb_is_full(mos_frb_t *frb);

/* unmarked=true 找尚未带该 mark 的；返回写入 seq_list 的个数。 */
int32_t  mos_frb_find_by_mark(mos_frb_t *frb, uint8_t mark, bool unmarked,
                              uint32_t *seq_list, uint16_t max_count);
int32_t  mos_frb_find_by_time(mos_frb_t *frb, uint32_t start_time,
                              uint32_t end_time, uint32_t *seq_list,
                              uint16_t max_count);
uint32_t mos_frb_count_unmarked(mos_frb_t *frb, uint8_t mark);

/* 旧→新 / 新→旧 遍历；read_data=false 时 data 参数为 NULL。返回访问条数。 */
int32_t mos_frb_walk(mos_frb_t *frb, mos_frb_walk_cb_t callback, void *arg,
                     bool read_data);
int32_t mos_frb_walk_reverse(mos_frb_t *frb, mos_frb_walk_cb_t callback,
                             void *arg, bool read_data);

/* 全盘 CRC/布局自检；损坏返回负错误码。 */
int mos_frb_verify(mos_frb_t *frb);

#endif /* MOS_COMMON_ENABLE_FRB */

#ifdef __cplusplus
}
#endif

#endif /* MOS_FRB_H */
