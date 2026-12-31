/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_NVS_H
#define MOS_NVS_H

/*
 * ============================================================
 * MOS Common — NVS（非易失键值存储，Zephyr NVS / Laczen 算法）
 * ============================================================
 *
 * ATE 日志式布局：数据从扇区头顺序写，ATE 从扇区尾倒序追加；写满后
 * 关闭扇区并 GC。所有读写擦经 ops 回调；几何由 init 传入。调用方 AO
 * 串行化，无内部锁。依赖 MOS_COMMON_ENABLE_CRC。
 *
 * 裁剪宏（可在包含前 #define）：
 *   MOS_NVS_LOOKUP_CACHE / SIZE — id→ATE 查找缓存
 *   MOS_NVS_DATA_CRC — 数据尾随 CRC32
 *   MOS_NVS_INIT_BAD_REGION — 坏区发现时尝试修复/格式化
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MOS_NVS_LOOKUP_CACHE
#define MOS_NVS_LOOKUP_CACHE 1 /* 1=启用 id 查找缓存 */
#endif
#ifndef MOS_NVS_LOOKUP_CACHE_SIZE
#define MOS_NVS_LOOKUP_CACHE_SIZE 32u /* 缓存槽数（须为 2 的幂更佳） */
#endif
#ifndef MOS_NVS_DATA_CRC
#define MOS_NVS_DATA_CRC 1 /* 1=每条数据附 CRC32 */
#endif
#ifndef MOS_NVS_INIT_BAD_REGION
#define MOS_NVS_INIT_BAD_REGION 1 /* 1=mount 遇坏布局可抢救 */
#endif

/* 核心层唯一保留 id：close/gc_done 标记，write/delete 拒绝。
 * 分区魔数/版本等元信息归应用层（任选一个用户 id，如 0xFFFE）。 */
#define MOS_NVS_RESERVED_ID 0xFFFFu

enum
{
    MOS_NVS_OK = 0,
    MOS_NVS_ERR_ARG = -1,       /* 参数非法 */
    MOS_NVS_ERR_IO = -2,        /* ops 读写擦失败 */
    MOS_NVS_ERR_FULL = -3,      /* 无空闲空间 */
    MOS_NVS_ERR_NOT_FOUND = -4, /* id 不存在或已删 */
    MOS_NVS_ERR_CRC = -5,       /* 数据/ATE CRC 失败 */
    MOS_NVS_ERR_NOT_READY = -6, /* 未 mount 成功 */
    MOS_NVS_ERR_STORAGE = -7    /* 布局/几何异常 */
};

/* ops：offset 相对 NVS 区起点；返回 0 成功，非 0 失败。 */
typedef int (*mos_nvs_read_fn_t)(uint32_t offset, void *buf, size_t len,
                                 void *user);
typedef int (*mos_nvs_write_fn_t)(uint32_t offset, const void *buf, size_t len,
                                  void *user);
typedef int (*mos_nvs_erase_fn_t)(uint32_t offset, size_t len, void *user);

typedef struct
{
    mos_nvs_read_fn_t  read_fn;
    mos_nvs_write_fn_t write_fn;
    mos_nvs_erase_fn_t erase_fn;
    void              *user;
} mos_nvs_ops_t;

typedef struct
{
    mos_nvs_ops_t ops;
    uint32_t ate_wra;          /* 下一 ATE 写入地址（扇区内倒序） */
    uint32_t data_wra;         /* 下一数据写入地址 */
    uint16_t sector_size;      /* 单扇区字节数 */
    uint16_t sector_count;     /* 扇区个数（≥2） */
    uint8_t  write_block_size; /* 最小写粒度（对齐） */
    uint8_t  erase_value;      /* 擦除态填充，通常 0xFF */
    bool     ready;            /* mount 成功后为 true */
#if MOS_NVS_LOOKUP_CACHE
    uint32_t lookup_cache[MOS_NVS_LOOKUP_CACHE_SIZE];
#endif
} mos_nvs_t;

#if MOS_COMMON_ENABLE_NVS

/* 绑定 ops/几何并挂载，不读写任何应用数据条目。挂载错误原样返回：
 * MOS_NVS_ERR_STORAGE=布局损坏（调用方可 format），IO 等其他错误不应擦库。 */
int mos_nvs_init(mos_nvs_t *fs, const mos_nvs_ops_t *ops,
                 uint16_t sector_size, uint16_t sector_count,
                 uint8_t write_block_size, uint8_t erase_value);

/* 扫描布局进入 ready；坏区处理见 MOS_NVS_INIT_BAD_REGION。 */
int mos_nvs_mount(mos_nvs_t *fs);

/* 擦全部扇区并重建空布局（破坏性）。 */
int mos_nvs_format(mos_nvs_t *fs);

/* 擦除全部扇区并置 ready=false；调用后须重新 mos_nvs_mount/format。 */
int mos_nvs_clear(mos_nvs_t *fs);

/*
 * 写/覆盖 id（MOS_NVS_RESERVED_ID 返回 MOS_NVS_ERR_ARG）：
 * 成功返回写入用户字节数；len=0 表示删除写；同内容同长度可短路为无擦写。
 */
int32_t mos_nvs_write(mos_nvs_t *fs, uint16_t id, const void *data, size_t len);

/* 删除 id（写 tombstone）；成功返回 0。 */
int32_t mos_nvs_delete(mos_nvs_t *fs, uint16_t id);

/* 读最新版本；成功返回实际长度（可小于 len）。 */
int32_t mos_nvs_read(mos_nvs_t *fs, uint16_t id, void *data, size_t len);

/* 读历史版本：cnt=0 最新，1 上一版… */
int32_t mos_nvs_read_hist(mos_nvs_t *fs, uint16_t id, void *data, size_t len,
                          uint16_t cnt);

/* 仅查询历史版本长度（不含尾随 CRC）。 */
int32_t mos_nvs_read_hist_len(mos_nvs_t *fs, uint16_t id, uint16_t cnt);

/* 估算当前可写用户数据空闲字节。 */
int32_t mos_nvs_calc_free_space(mos_nvs_t *fs);

/* 单扇区理论最大用户数据长度（扣 ATE/CRC）。 */
size_t  mos_nvs_sector_max_data_size(mos_nvs_t *fs);

/* 主动关闭当前扇区并切到下一扇区（触发 GC 路径）。 */
int     mos_nvs_sector_use_next(mos_nvs_t *fs);

/* 若不存在则写入 default；已存在则原样保留。成功返回 0（新写入）或 1（已存在），负数为错误。 */
int32_t mos_nvs_init_param(mos_nvs_t *fs, uint16_t id, const void *default_data,
                           size_t default_len);

/* 1=最新有效且含数据；0=无/已删；负数为错误。 */
int32_t mos_nvs_is_exist(mos_nvs_t *fs, uint16_t id);

#endif /* MOS_COMMON_ENABLE_NVS */

#ifdef __cplusplus
}
#endif

#endif /* MOS_NVS_H */
