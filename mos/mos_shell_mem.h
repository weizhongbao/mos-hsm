/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_SHELL_MEM_H
#define MOS_SHELL_MEM_H

/*
 * MOS Shell 内存诊断命令（pool / ref）
 *
 * 从 Shell 核心拆出：只有工程加入本模块（及 mos_pool.c / mos_ref.c）才会有这两条命令，
 * Shell 核心不再依赖 pool/ref。命令通过命令组链挂到 Shell，见 mos_shell_add_cmds()。
 */

#include <stdbool.h>
#include <stdint.h>

#include "mos_pool.h"
#include "mos_shell.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 安全查询引用计数的应用适配器（在 MOS 临界区内同步调用，必须非阻塞且短小）；
 * 普通事件指针应返回 0，只对应用确认的引用对象指针调用 mos_ref_count。 */
typedef uint16_t (*mos_shell_ref_count_fn_t)(const void *payload);

/* pool 命令的一项诊断记录。 */
typedef struct mos_shell_pool_diag_s {
    const char       *name;  /* NUL 结尾显示名；调用方保持字符串有效 */
    const mos_pool_t *pool;  /* pool 命令读取的池对象；调用方保持对象有效 */
} mos_shell_pool_diag_t;

/* pool 命令的诊断集合：由调用方持有，地址存入命令组的 ctx。 */
typedef struct mos_shell_pool_set_s {
    const mos_shell_pool_diag_t *pools; /* 诊断表；为 NULL 时命令提示 "no pool registered" */
    uint8_t                      count; /* 表项数；为 0 时同样提示未注册 */
} mos_shell_pool_set_t;

/* ref 命令的诊断配置。 */
typedef struct mos_shell_ref_diag_s {
    mos_shell_ref_count_fn_t ref_count_fn; /* 引用计数查询适配器；为 NULL 时命令提示未绑定 */
} mos_shell_ref_diag_t;

/* 注册 pool 命令：set 及其 pools 表、池对象由调用方长期持有；grp 由调用方静态持有，本函数填写其内容。
 * 成功返回 true；同一个 grp 重复挂载返回 false。 */
bool mos_shell_mem_add_pool_cmd(mos_shell_t *shell, mos_shell_cmd_group_t *grp,
                                mos_shell_pool_set_t *set);

/* 注册 ref 命令：diag 与 grp 由调用方静态持有；成功返回 true。 */
bool mos_shell_mem_add_ref_cmd(mos_shell_t *shell, mos_shell_cmd_group_t *grp,
                               mos_shell_ref_diag_t *diag);

#ifdef __cplusplus
}
#endif

#endif /* MOS_SHELL_MEM_H */
