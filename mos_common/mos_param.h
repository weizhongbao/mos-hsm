/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_PARAM_H
#define MOS_PARAM_H

/*
 * ============================================================
 * MOS Common — 固定描述表参数与事务式整包存储
 * ============================================================
 *
 * 应用提供一份 C struct 作为当前镜像（image），再提供同大小、
 * 不重叠的 scratch。描述表用 offsetof 标出可配置字段。set /
 * defaults / load 都先在 scratch 上改完整包并做范围 + 跨字段校验，
 * 通过后才 memcpy 回 image。失败时当前镜像和 dirty 不变。
 *
 * 不是 TLV、不是 KV、不自动格式迁移。未出现在表里的 struct 字节
 * 在 set/defaults 中原样保留，save/load 仍按整个 struct 读写。
 *
 * 存储回调约定：
 *   save:  0=成功；正数=已写入但有告警（仍清 dirty，把正数传回）；
 *          负数=失败，保留 dirty。
 *   load:  只有 0 表示读到真实有效持久化镜像；其它返回值都不应用。
 *          适配器不得在“Flash 空/损坏”时静默填默认值再返回 0。
 *   回调同步执行，禁止重入本模块。
 *
 * init() 校验当前 image，不合格则失败，不会偷偷写成默认值。
 * readonly 只挡住普通 set；load/defaults 仍可改这些字段。
 *
 * 无锁、无堆。单个 AO 独占；check 若按 struct 解引用，image 与
 * scratch 都要对齐到该 struct。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MOS_PARAM_U8,    /* uint8_t 字段 */
    MOS_PARAM_U16,   /* uint16_t 字段 */
    MOS_PARAM_I32,   /* int32_t 字段 */
    MOS_PARAM_BOOL   /* uint8_t 布尔，取值只能 0/1；不依赖编译器 bool 布局 */
} mos_param_type_t;

enum {
    MOS_PARAM_OK = 0,
    MOS_PARAM_ERR_ARG = -1,       /* 空指针、下标/表结构/缓冲区无效 */
    MOS_PARAM_ERR_RANGE = -2,     /* 值超出该字段 [minimum, maximum] */
    MOS_PARAM_ERR_READONLY = -3,  /* 普通 set 不允许修改 */
    MOS_PARAM_ERR_STORE = -4,     /* 未绑定存储回调，或此处检测到缺失 */
    MOS_PARAM_ERR_CHECK = -5,     /* 整包范围或业务校验拒绝 */
    MOS_PARAM_ERR_TEXT = -6       /* 十进制文本格式错误或 int32 溢出 */
};

typedef struct {
    const char      *name;          /* 非空，表内唯一，供 Shell/查找 */
    size_t           offset;        /* 字段在持久化 struct 内的偏移 */
    mos_param_type_t type;          /* 必须与真实 C 类型一致 */
    int32_t          minimum;       /* 含下限 */
    int32_t          maximum;       /* 含上限 */
    int32_t          default_value; /* defaults() 写入的值，必须落在范围内 */
    bool             readonly;      /* 只禁止 set；load/defaults 仍可更新 */
} mos_param_desc_t;

/* 按成员名生成一条描述；name 字符串等于成员标识符。 */
#define MOS_PARAM_FIELD(struct_, member_, type_, min_, max_, default_, ro_) \
    { #member_, offsetof(struct_, member_), type_, min_, max_, default_, ro_ }

/*
 * save/load 的 size 永远是完整应用 struct 大小。
 * save 正数表示“已经持久化，但有告警”；load 非 0 一律不采用。
 */
typedef int (*mos_param_save_fn)(void *context, const void *image, size_t size);
typedef int (*mos_param_load_fn)(void *context, void *image, size_t size);

/* 跨字段规则。不得修改 image。返回 false 则整包事务失败。 */
typedef bool (*mos_param_check_fn)(const void *image, size_t size);

typedef struct {
    const mos_param_desc_t *table;   /* 只读描述表，生命周期覆盖对象 */
    uint16_t                count;   /* 参数条数 */
    uint8_t                *image;   /* 当前完整配置 struct */
    uint8_t                *scratch; /* 同大小、不重叠的事务缓冲 */
    size_t                  size;    /* 整个配置字节数，含表外字段 */
    mos_param_check_fn      check;   /* 可选；NULL 表示只做范围校验 */
    mos_param_save_fn       save;     /* save/load 存储回调；可为 NULL */
    mos_param_load_fn       load;     /* load 返回 0 且校验通过才应用镜像 */
    void                   *context; /* 每次调用存储回调时传入；生命周期由调用方保证 */
    bool                    dirty;   /* 当前镜像尚未被成功 save/load 确认 */
} mos_param_t;

#if MOS_COMMON_ENABLE_PARAM

/*
 * 校验表（类型、范围、重叠、重名）和当前 image。
 * 失败不修改 *p。image 与 scratch 的地址区间不得相交。
 */
bool mos_param_init(mos_param_t *p, const mos_param_desc_t *table, uint16_t count,
                    void *image, void *scratch, size_t size, mos_param_check_fn check);

/* 按名查找，返回表下标；未找到或参数无效返回 MOS_PARAM_ERR_ARG。 */
int mos_param_find(const mos_param_t *p, const char *name);

/* 成功才写 *value。 */
int mos_param_get(const mos_param_t *p, uint16_t index, int32_t *value);

/* 在 scratch 上改一字段并整包校验，通过后一次写回 image。 */
int mos_param_set(mos_param_t *p, uint16_t index, int32_t value);

/*
 * 严格十进制：可选前导 +/-，其后必须全是数字。
 * 拒绝空白、后缀、空串、多余符号和 int32 溢出。
 */
int mos_param_set_text(mos_param_t *p, const char *name, const char *text);

/* 表内字段全部写成 default_value；校验失败则整包不变，表外字节保留。 */
int mos_param_defaults(mos_param_t *p);

/* 绑定可选整包存储回调及上下文；save/load 同步调用，指针所有权归调用方。 */
void mos_param_bind_store(mos_param_t *p, mos_param_save_fn save,
                          mos_param_load_fn load, void *context);

/* 负数失败保留 dirty；>=0 视为已提交，清 dirty 并把返回值原样传出。 */
int mos_param_save(mos_param_t *p);

/* 读入 scratch。仅返回 0 且校验通过才覆盖 image 并清 dirty。 */
int mos_param_load(mos_param_t *p);

#endif /* MOS_COMMON_ENABLE_PARAM */

#ifdef __cplusplus
}
#endif

#endif /* MOS_PARAM_H */
