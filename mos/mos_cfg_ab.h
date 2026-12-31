/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_CFG_AB_H
#define MOS_CFG_AB_H

/*
 * ============================================================
 * MOS 参数 A/B 双页 — 跟 app_config 同一套记录模型
 * ============================================================
 *
 * Flash 上是一条 C 记录，不是「手写 20 字节头 + 另附 blob」。
 *
 *   MOS_CFG_AB_RECORD(app_cfg_record_t, app_cfg_t) 展开为：
 *
 *   typedef struct {
 *       uint32_t magic;
 *       uint16_t format_version;
 *       uint16_t header_size;    offsetof(record, payload)
 *       uint16_t record_size;    sizeof(record)
 *       uint16_t payload_size;   sizeof(payload 成员)，不含记录尾填充
 *       uint32_t sequence;
 *       uint16_t crc;            覆盖 [0, crc) 以及 (commit, 记录尾]
 *       uint16_t commit;         最后写的半字；掉电半截页无效
 *       app_cfg_t payload;
 *   } app_cfg_record_t;
 *
 * 三个长度不要混：
 *   header_size  — 头，到 payload 之前（含 commit 后、payload 前的对齐空洞）
 *   payload_size — 业务 struct 本身
 *   record_size  — 整条记录，可能因对齐比 header+payload 更大
 *
 * 写页：擦较旧页 → 写除 commit 外的整条记录 → 最后写 commit →
 *       读回校验；上一世代保留到下一次提交。
 *
 *   typedef struct { uint32_t baud; uint16_t addr; uint16_t flags; } app_cfg_t;
 *   MOS_CFG_AB_RECORD(app_cfg_record_t, app_cfg_t);
 *   static app_cfg_record_t s_rec;
 *   mos_cfg_ab_desc_t desc = MOS_CFG_AB_DESC(app_cfg_record_t, &s_rec, 1u,
 *                                            cfg_default, cfg_check);
 *   mos_cfg_ab_init(&port, &desc);
 *   mos_cfg_ab_begin_edit()->baud = 115200u;
 *   mos_cfg_ab_commit();
 *
 * 布局变了就升 format_version。不要在 ISR 里 commit。
 * read/begin_edit 使用初始化时已校验的 RAM 镜像；未 commit 的改动不落盘。
 * ============================================================
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MOS_CFG_AB_MAGIC
#define MOS_CFG_AB_MAGIC       0x3150514Du /* 页上字节 'MOS1' */
#endif

#ifndef MOS_CFG_AB_COMMIT_MARK
#define MOS_CFG_AB_COMMIT_MARK 0xA55Au /* 最后写入Flash的有效提交标记。 */
#endif

/* 生成包含完整A/B记录头和业务payload的结构类型；字段顺序必须与
 * app_config_record_t一致，payload接在commit后面。 */
#define MOS_CFG_AB_RECORD(name_, payload_t_) \
typedef struct name_##_s {                   \
    uint32_t magic;          /**< 记录格式魔数，固定为 MOS_CFG_AB_MAGIC。 */ \
    uint16_t format_version; /**< 应用定义的 payload 格式版本。 */          \
    uint16_t header_size;    /**< 从记录起点到 payload 的字节偏移。 */       \
    uint16_t record_size;    /**< 记录头与 payload 的总字节数。 */           \
    uint16_t payload_size;   /**< 应用 payload 的字节数。 */                 \
    uint32_t sequence;       /**< 每次成功提交后递增的回绕安全序号。 */       \
    uint16_t crc;            /**< 记录头关键字段及 payload 的 CRC-16。 */     \
    uint16_t commit;         /**< 最后写入的原子提交标志。 */                 \
    payload_t_ payload;      /**< 由应用定义并持久化的配置数据。 */           \
} name_

/* 仅用来取 crc/commit 偏移；完整记录用 MOS_CFG_AB_RECORD 生成。 */
typedef struct
{
    uint32_t magic;          /**< 记录格式魔数，固定为 MOS_CFG_AB_MAGIC。 */
    uint16_t format_version; /**< 应用定义的 payload 格式版本。 */
    uint16_t header_size;    /**< 从记录起点到 payload 的字节偏移。 */
    uint16_t record_size;    /**< 记录头与 payload 的总字节数。 */
    uint16_t payload_size;   /**< 应用 payload 的字节数。 */
    uint32_t sequence;       /**< 每次成功提交后递增的回绕安全序号。 */
    uint16_t crc;            /**< 记录头关键字段及 payload 的 CRC-16。 */
    uint16_t commit;         /**< 最后写入的原子提交标志。 */
} mos_cfg_ab_hdr_t;

#define MOS_CFG_AB_CRC_OFF     ((uint16_t)offsetof(mos_cfg_ab_hdr_t, crc))    /* CRC字段相对记录起点的字节偏移。 */
#define MOS_CFG_AB_COMMIT_OFF  ((uint16_t)offsetof(mos_cfg_ab_hdr_t, commit)) /* 提交标记相对记录起点的字节偏移。 */

/* 由记录类型、缓冲区、格式版本及应用回调生成mos_cfg_ab_desc_t初始化值。 */
#define MOS_CFG_AB_DESC(rec_t_, rec_ptr_, ver_, def_fn_, chk_fn_) \
{                                                                 \
    (rec_ptr_),                                                   \
    (uint16_t)sizeof(rec_t_),                                     \
    (uint16_t)offsetof(rec_t_, payload),                          \
    (uint16_t)sizeof(((rec_t_ *)0)->payload),                     \
    (ver_),                                                       \
    (def_fn_),                                                    \
    (chk_fn_)                                                     \
}

#define MOS_CFG_AB_OK          0 /* 操作成功。 */
#define MOS_CFG_AB_RECOVERED   1 /* 仅一页可用或已恢复上一世代配置。 */
#define MOS_CFG_AB_DEFAULTED   2 /* 双页均不可用，已装载出厂默认值。 */
#define MOS_CFG_AB_ERR_ARG    -1 /* 参数或描述符无效。 */
#define MOS_CFG_AB_ERR_CHECK  -2 /* 业务配置校验未通过。 */
#define MOS_CFG_AB_ERR_STORE  -3 /* Flash擦写、读取或回读校验失败。 */
#define MOS_CFG_AB_ERR_SIZE   -4 /* 记录大小或布局超出页容量。 */

/** 最近一次初始化加载的详细结果，用于区分首次空白与存储损坏。 */
typedef enum
{
    MOS_CFG_AB_LOAD_UNINITIALIZED = 0, /**< 尚未初始化。 */
    MOS_CFG_AB_LOAD_VALID,             /**< 已装载序号最新的有效记录。 */
    MOS_CFG_AB_LOAD_RECOVERED,         /**< 仅一页可用或已回退另一有效页。 */
    MOS_CFG_AB_LOAD_DEFAULT_EMPTY,     /**< 两页均为空白，使用出厂默认值。 */
    MOS_CFG_AB_LOAD_DEFAULT_CORRUPT,   /**< 记录头、CRC或业务校验失败。 */
    MOS_CFG_AB_LOAD_DEFAULT_INCOMPATIBLE, /**< 记录格式版本与固件不兼容。 */
    MOS_CFG_AB_LOAD_DEFAULT_IO_ERROR   /**< 非易失存储读取失败。 */
} mos_cfg_ab_load_status_t;

typedef struct
{
    uint32_t page_a_addr; /**< A 槽 Flash 页的基地址。 */
    uint32_t page_b_addr; /**< B 槽 Flash 页的基地址。 */
    uint16_t page_size;   /**< 每个配置页可用的总字节数。 */
    uint16_t page_a_index; /**< 传给端口回调的 A 槽页索引。 */
    uint16_t page_b_index; /**< 传给端口回调的 B 槽页索引。 */
    int (*erase)(uint32_t addr, uint16_t page_index); /**< 擦除整个配置页，成功返回 0。 */
    int (*write)(uint32_t addr, const void *data, uint16_t len); /**< 写入连续 Flash 数据，成功返回 0。 */
    int (*read)(uint32_t addr, void *buf, uint16_t len); /**< 读取连续数据；NULL 时按 XIP 地址复制。 */
    int (*unlock)(uint16_t page_index); /**< 写入前解锁配置页；NULL 表示无需解锁。 */
    int (*lock)(uint16_t page_index);   /**< 写后保护；记录回读有效时，锁失败不否定提交结果。 */
} mos_cfg_ab_port_t;

typedef struct
{
    void *record;         /**< RAM 中完整记录缓冲区，包含记录头和 payload。 */
    uint16_t record_size; /**< 完整记录类型的字节数。 */
    uint16_t header_size; /**< 记录起点到 payload 的字节偏移。 */
    uint16_t payload_size; /**< save 操作实际复制的 payload 字节数。 */
    uint16_t format_version; /**< 应用 payload 格式版本。 */
    void (*set_default)(void *payload); /**< 填充 payload 出厂默认值的回调。 */
    int (*check)(const void *payload); /**< 应用数据校验回调；0 合法，NULL 表示跳过。 */
} mos_cfg_ab_desc_t;

/* 配置存储 API：
 * - 调用者：应用配置任务；上下文：禁止在 ISR 中执行读写/提交
 * - init 绑定调用方持有的 port/desc/record，并加载最新有效记录或默认值；返回 MOS_CFG_AB_* 状态
 * - read/begin_edit 返回 RAM payload 借用指针/可修改视图，均不转移所有权；
 *   begin_edit 后、commit 成功前 read 可见未校验的修改（commit 失败不回滚，
 *   由调用方修正后重提；save 拷入外部数据，失败自动回滚）
 * - commit 原子写入非活动页；save 先复制外部 payload 再提交；成功返回 MOS_CFG_AB_OK
 * - sequence 返回当前序号；active_slot 为 0=A、1=B、0xFF=未落盘
 * - from_flash 为非零表示当前配置来自有效 Flash；load_status 给出最近一次加载来源
 */
int mos_cfg_ab_init(const mos_cfg_ab_port_t *port, const mos_cfg_ab_desc_t *desc);
const void *mos_cfg_ab_read(void);
void *mos_cfg_ab_begin_edit(void);
int mos_cfg_ab_commit(void);
int mos_cfg_ab_save(const void *payload);
uint32_t mos_cfg_ab_sequence(void);
uint8_t mos_cfg_ab_active_slot(void);
uint8_t mos_cfg_ab_from_flash(void);
mos_cfg_ab_load_status_t mos_cfg_ab_load_status(void);

#ifdef __cplusplus
}
#endif

#endif /* MOS_CFG_AB_H */
