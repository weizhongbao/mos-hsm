/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_REC_STORE_H
#define MOS_REC_STORE_H

/*
 * ============================================================
 * MOS Common — recorder → 非易失存储桥
 * ============================================================
 *
 * 把 mos_recorder 整包导出/装回一块线性区域（Flash/EEPROM 页）。
 * 布局：hdr(magic/ver/count) + records[count] + CRC-32/IEEE。
 * 单副本 save 会先擦整区再写头、记录和 CRC，掉电可能同时丢失新旧记录；
 * 应用需要掉电保护时应使用两个区域交替保存。
 *
 * 擦写由调用方回调完成；本模块不算驱动。save 前建议 freeze。
 * 依赖 MOS_COMMON_ENABLE_RECORDER 与 MOS_COMMON_ENABLE_CRC。
 * 返回 0 成功，负数为错误码。
 * ============================================================
 */

#include "mos_common_conf.h"

#include "mos_recorder.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_REC_STORE_MAGIC   UINT32_C(0x4D524543) /* 'MREC' */
#define MOS_REC_STORE_VERSION UINT16_C(1)

enum
{
    MOS_REC_STORE_OK = 0,
    MOS_REC_STORE_ERR_ARG = -1,
    MOS_REC_STORE_ERR_SPACE = -2,
    MOS_REC_STORE_ERR_IO = -3,
    MOS_REC_STORE_ERR_MAGIC = -4,
    MOS_REC_STORE_ERR_VERSION = -5,
    MOS_REC_STORE_ERR_CRC = -6,
    MOS_REC_STORE_ERR_CAP = -7
};

typedef struct
{
    uint32_t magic;
    uint16_t version;
    uint16_t count;
} mos_rec_store_hdr_t;

/* 返回 0 成功，非 0 失败。offset 相对本存储区起点。 */
typedef int (*mos_rec_store_read_fn_t)(uint32_t offset, void *buf, uint16_t len,
                                      void *user);
typedef int (*mos_rec_store_write_fn_t)(uint32_t offset, const void *buf,
                                       uint16_t len, void *user);
typedef int (*mos_rec_store_erase_fn_t)(void *user);

typedef struct
{
    mos_rec_store_read_fn_t  read_fn;
    mos_rec_store_write_fn_t write_fn;
    mos_rec_store_erase_fn_t erase_fn; /* 可为 NULL：直接覆盖写 */
    void                    *user;
    uint32_t                 region_size; /* 整区字节数 */
} mos_rec_store_ops_t;

#if MOS_COMMON_ENABLE_REC_STORE

/* hdr + n*record + crc 所需字节数；n 过大回绕时返回 0。 */
uint32_t mos_rec_store_bytes_needed(uint16_t record_count);

/* 整包写入；count=0 仍写合法空镜像。 */
int mos_rec_store_save(const mos_recorder_t *rec, const mos_rec_store_ops_t *ops);

/* 读入并替换 recorder 内容（先 clear）；CRC/魔数失败不改动已有记录。 */
int mos_rec_store_load(mos_recorder_t *rec, const mos_rec_store_ops_t *ops);

#endif /* MOS_COMMON_ENABLE_REC_STORE */

#ifdef __cplusplus
}
#endif

#endif /* MOS_REC_STORE_H */
