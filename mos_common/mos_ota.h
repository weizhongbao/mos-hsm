/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_OTA_H
#define MOS_OTA_H

/*
 * ============================================================
 * MOS Common — 暂存区 OTA（请求/结果 + Boot 回写 App）
 * ============================================================
 *
 * 模型（对齐「先存 Flash/NOR，再重启由 Boot 擦 App 写入」）：
 *
 *   升级存储区（片内或外部 NOR）：
 *     [扇区0] mos_ota_meta_t  请求头 + result
 *             result 缺省/待处理 = 0xFFFFFFFF
 *     [扇区1…] 升级文件镜像
 *
 *   App：擦暂存 → 顺序写镜像 → 校验 CRC → 写入请求头(result=NONE)
 *        → 复位。
 *   Boot：写 result=APPLYING 后擦 App、拷贝并回读 App 区校验 CRC，成功再写 OK。
 *         APPLYING 表示 App 已被擦或正在拷贝，Boot 不得跳 App，须再次
 *         boot_apply 或停在 Boot；boot_apply 返回非 OK 后，App 必须再查
 *         boot_check，若为 APPLYING 则不能跳转。
 *
 * 不是 A/B 换槽；App 始终在固定运行区，向量表不变。
 * Flash 通过回调；无堆。依赖 MOS_COMMON_ENABLE_CRC。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_OTA_MAGIC           UINT32_C(0x4D4F5441) /* 'MOTA' */
#define MOS_OTA_HDR_VERSION     UINT16_C(1)
#define MOS_OTA_RESULT_NONE     UINT32_C(0xFFFFFFFF) /* 擦除态/尚未响应 */
#define MOS_OTA_RESULT_OK       UINT32_C(0)
/* 失败码保持 bit31=1，从 0xFFFFFFFF 编程若半写撕裂也不会误命中 APPLYING(0x7FFFFFFF)。 */
#define MOS_OTA_RESULT_FAIL      UINT32_C(0xBFFFFFFF)
#define MOS_OTA_RESULT_BAD_META  UINT32_C(0xDFFFFFFF)
#define MOS_OTA_RESULT_BAD_CRC   UINT32_C(0xEFFFFFFF)
#define MOS_OTA_RESULT_BAD_MODEL UINT32_C(0xF7FFFFFF) /* boot 核验型号不符，拒升 */
#define MOS_OTA_RESULT_APPLYING  UINT32_C(0x7FFFFFFF) /* 注意：ECC 强约束 NOR 需独立单次写槽位 */

typedef struct
{
    uint32_t magic;
    uint16_t hdr_ver;
    uint16_t reserved0;
    uint32_t image_size;    /* 镜像字节数（不含本 meta） */
    uint32_t image_crc32;   /* 镜像 IEEE CRC-32 */
    uint32_t image_version; /* 应用自定义版本号，可为 0 */
    uint32_t reserved1;
    uint32_t reserved2;
    uint32_t hdr_crc32; /* CRC-32：覆盖本字段之前的请求字段 */
    uint32_t result;    /* 在 CRC 之外；缺省 NONE，Boot 只改此字 */
} mos_ota_meta_t;

enum
{
    MOS_OTA_OK = 0,
    MOS_OTA_ERR_ARG = -1,
    MOS_OTA_ERR_STATE = -2,
    MOS_OTA_ERR_IO = -3,
    MOS_OTA_ERR_SIZE = -4,
    MOS_OTA_ERR_CRC = -5,
    MOS_OTA_ERR_META = -6,
    MOS_OTA_ERR_SPACE = -7
};

typedef enum
{
    MOS_OTA_IDLE = 0,
    MOS_OTA_STREAM,
    MOS_OTA_COMMITTED, /* 请求已落盘，等待复位 */
    MOS_OTA_FAILED
} mos_ota_state_t;

typedef enum
{
    MOS_OTA_BOOT_NONE = 0,    /* 无待处理请求 */
    MOS_OTA_BOOT_PENDING,     /* 有请求且 result==NONE */
    MOS_OTA_BOOT_DONE_OK,     /* 已有成功结果 */
    MOS_OTA_BOOT_DONE_FAIL,   /* 已有失败结果 */
    MOS_OTA_BOOT_BAD_META,
    MOS_OTA_BOOT_APPLYING      /* App 已被擦或正在拷贝，不能跳转 */
} mos_ota_boot_status_t;

/* 升级存储区相对偏移；返回 0 成功。 */
typedef int (*mos_ota_read_fn_t)(uint32_t offset, void *buf, uint32_t len,
                                 void *user);
typedef int (*mos_ota_write_fn_t)(uint32_t offset, const void *buf, uint32_t len,
                                  void *user);
typedef int (*mos_ota_erase_fn_t)(uint32_t offset, uint32_t len, void *user);

/* Boot 回写 App 区（绝对地址或由 user 解释）。 */
typedef int (*mos_ota_app_erase_fn_t)(uint32_t app_offset, uint32_t len,
                                      void *user);
typedef int (*mos_ota_app_read_fn_t)(uint32_t app_offset, void *buf,
                                     uint32_t len, void *user);
typedef int (*mos_ota_app_write_fn_t)(uint32_t app_offset, const void *buf,
                                      uint32_t len, void *user);

typedef struct
{
    mos_ota_read_fn_t  read_fn;
    mos_ota_write_fn_t write_fn;
    mos_ota_erase_fn_t erase_fn;
    void              *user;
    uint32_t           region_size; /* 整个升级存储区字节数 */
    uint32_t           sector_size; /* 首扇区大小；镜像从 sector_size 起 */
} mos_ota_store_ops_t;

typedef struct
{
    mos_ota_store_ops_t store;
    mos_ota_app_erase_fn_t app_erase_fn;
    mos_ota_app_write_fn_t app_write_fn;
    mos_ota_app_read_fn_t  app_read_fn; /* 写后回读复核必填 */
    void                  *app_user;
    uint32_t               app_max_size;
    uint8_t               *chunk; /* 调用方提供拷贝缓冲 */
    uint32_t               chunk_size;
} mos_ota_boot_ops_t;

typedef struct
{
    mos_ota_store_ops_t ops;
    uint32_t            image_size;
    uint32_t            expect_crc;
    uint32_t            image_version;
    uint32_t            written;
    uint32_t            crc_state;
    mos_ota_state_t     state;
    int                 last_error;
    uint8_t             trailer; /* 1=自校验尾缀模式（mos_ota_begin_trailer） */
} mos_ota_t;

#if MOS_COMMON_ENABLE_OTA

/* 计算 meta 中 hdr_crc32 之前字段的 IEEE CRC-32；meta 为 NULL 返回 0。 */
uint32_t mos_ota_meta_crc(const mos_ota_meta_t *meta);
/* 校验 meta 魔数、头版本、非零 image_size 及 hdr_crc32（不校验 result）。 */
bool mos_ota_meta_valid(const mos_ota_meta_t *meta);

/* ---------- App 侧：写入暂存并提交请求 ---------- */

/* 绑定存储区回调并复位上下文为 IDLE；参数非法返回 false。 */
bool mos_ota_init(mos_ota_t *ota, const mos_ota_store_ops_t *ops);

/* 擦升级区（至少覆盖 meta+镜像），开始收 image_size 字节。 */
int mos_ota_begin(mos_ota_t *ota, uint32_t image_size, uint32_t expect_crc,
                  uint32_t image_version);

/* 自校验尾缀格式：[固件本体][crc32(本体) 大端 4 字节]，commit 时自动提取 size/crc。 */
int mos_ota_begin_trailer(mos_ota_t *ota, uint32_t max_total,
                          uint32_t image_version);

/* 顺序追加镜像数据并累计 CRC；超长或写失败会转入 FAILED 并返回对应错误码。 */
int mos_ota_write(mos_ota_t *ota, const void *data, uint32_t len);

/*
 * 长度与 CRC 通过后写入 meta：result=NONE。
 * 成功后状态 COMMITTED，调用方自行复位。
 */
int mos_ota_commit(mos_ota_t *ota);

/* 主动中止本次升级，将状态置为 FAILED 并记录 error；ota 为 NULL 时忽略。 */
void mos_ota_abort(mos_ota_t *ota, int error);
/* 查询当前升级状态；ota 为 NULL 时返回 MOS_OTA_FAILED。 */
mos_ota_state_t mos_ota_state(const mos_ota_t *ota);
/* 镜像区可用容量（region - 一个 meta 扇区）；begin_trailer 的 max_total 上界。 */
uint32_t mos_ota_capacity(const mos_ota_t *ota);
/* 查询已成功写入暂存区的镜像字节数；ota 为 NULL 时返回 0。 */
uint32_t mos_ota_written(const mos_ota_t *ota);
/* 查询最近一次记录的错误码；ota 为 NULL 时返回 MOS_OTA_ERR_ARG。 */
int mos_ota_last_error(const mos_ota_t *ota);

/* 读出当前 meta（App 查上次升级结果）。 */
int mos_ota_read_meta(const mos_ota_store_ops_t *ops, mos_ota_meta_t *out);

/* ---------- Boot 侧：判请求并回写 App ---------- */

/* 读取首扇区 meta 并返回 Boot 侧状态；meta_out 非 NULL 时回填原始头，全 FF 魔数视为 NONE。 */
mos_ota_boot_status_t mos_ota_boot_check(const mos_ota_store_ops_t *ops,
                                         mos_ota_meta_t *meta_out);

/*
 * PENDING 时先写 APPLYING，再擦 App、从暂存拷贝并回读 App 校验 CRC，成功写 OK。
 * 非 OK 返回后应用须再查 boot_check；若为 APPLYING 则不能跳 App。
 */
int mos_ota_boot_apply(const mos_ota_boot_ops_t *ops);

/* Boot 侧拒收待办镜像：写 result 终态（boot_check 转 DONE_FAIL，幂等跳过）。 */
int mos_ota_boot_write_result(const mos_ota_store_ops_t *ops, uint32_t result);

#endif /* MOS_COMMON_ENABLE_OTA */

#ifdef __cplusplus
}
#endif

#endif /* MOS_OTA_H */
