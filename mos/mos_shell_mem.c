/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_shell_mem.h"
#include "mos_port.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>

/* 严格解析无符号 32 位整数（base 0），拒绝空串、空白、正负号与溢出。 */
static bool shell_mem_parse_u32(const char *str, uint32_t *value)
{
    char *end = NULL;
    unsigned long v;

    if(str == NULL || value == NULL || str[0] == '\0' ||
       isspace((unsigned char)str[0]) || str[0] == '+' || str[0] == '-')
    {
        return false;
    }
    errno = 0;
    v = strtoul(str, &end, 0);
    if(errno == ERANGE || end == NULL || end == str ||
       *end != '\0' || v > (unsigned long)UINT32_MAX)
    {
        return false;
    }
    *value = (uint32_t)v;
    return true;
}

/** @brief 输出已绑定内存池的容量和空闲块统计。 */
static int shell_cmd_pool(mos_shell_t *shell, int argc, char **argv)
{
    const mos_shell_pool_set_t *ctx = (const mos_shell_pool_set_t *)mos_shell_cmd_ctx(shell);
    uint32_t index = 0u;
    uint8_t begin = 0u;
    uint8_t end;
    uint8_t i;

    if(ctx == NULL || ctx->pools == NULL || ctx->count == 0u)
    {
        mos_shell_write_str(shell, "no pool registered\r\n");
        return -1;
    }
    end = ctx->count;

    if(argc > 1)
    {
        if(!shell_mem_parse_u32(argv[1], &index) || index >= end)
        {
            mos_shell_write_str(shell, "pool [index]\r\n");
            return -1;
        }
        begin = (uint8_t)index;
        end = (uint8_t)(index + 1u);
    }

    for(i = begin; i < end; i++)
    {
        const mos_shell_pool_diag_t *p = &ctx->pools[i];
        const mos_pool_t *pool = p->pool;

        mos_shell_printf(shell,
                         "[%u] name=%s block=%u free=%u cap=%u\r\n",
                         (unsigned)i,
                         (p->name != NULL) ? p->name : "-",
                         (unsigned)((pool != NULL) ? mos_pool_block_size(pool) : 0u),
                         (unsigned)((pool != NULL) ? mos_pool_free_count(pool) : 0u),
                         (unsigned)((pool != NULL) ? mos_pool_capacity(pool) : 0u));
    }
    return 0;
}

/** @brief 查看某个 AO 队列头事件携带对象的引用计数，便于排查零拷贝对象泄漏。 */
static int shell_cmd_ref(mos_shell_t *shell, int argc, char **argv)
{
    const mos_shell_ref_diag_t *diag = (const mos_shell_ref_diag_t *)mos_shell_cmd_ctx(shell);
    mos_ao_snapshot_t info;
    uint32_t index;
    mos_evt_t evt;
    uint16_t refs;

    if(argc != 2 || !shell_mem_parse_u32(argv[1], &index) || index >= mos_ao_count())
    {
        mos_shell_write_str(shell, "ref ao_index\r\n");
        return -1;
    }

    {
        mos_crit_token_t key;
        bool has_evt;
        mos_shell_ref_count_fn_t fn = (diag != NULL) ? diag->ref_count_fn : NULL;

        key = mos_critical_enter_save();
        has_evt = mos_ao_snapshot((uint8_t)index, &info) &&
                  mos_ao_peek_front((uint8_t)index, &evt);
        if(has_evt && (fn != NULL))
        {
            refs = (evt.ptr != NULL) ? fn(evt.ptr) : 0u;
        }
        else
        {
            refs = 0u;
        }
        mos_critical_exit_restore(key);

        if(!has_evt)
        {
            mos_shell_write_str(shell, "ao queue empty\r\n");
            return -1;
        }
        if(fn == NULL)
        {
            mos_shell_write_str(shell, "ref query not bound\r\n");
            return -1;
        }
    }
    mos_shell_printf(shell, "ao=%s ptr=%p refs=%u\r\n",
                     (info.name != NULL) ? info.name : "-", evt.ptr, (unsigned)refs);
    return 0;
}

static const mos_shell_cmd_t s_pool_cmds[1] =
{
    { "pool", "pool [index]", "Print registered pool usage", shell_cmd_pool }
};

static const mos_shell_cmd_t s_ref_cmds[1] =
{
    { "ref", "ref ao_index", "Print ref count for AO queue front", shell_cmd_ref }
};

/* 注册 pool 命令组：诊断集合 set 存入 grp->ctx，grp 由调用方长期持有。 */
bool mos_shell_mem_add_pool_cmd(mos_shell_t *shell, mos_shell_cmd_group_t *grp,
                                mos_shell_pool_set_t *set)
{
    mos_shell_cmd_group_t prev;

    if(shell == NULL || grp == NULL || set == NULL)
    {
        return false;
    }

    prev = *grp;
    grp->cmds = s_pool_cmds;
    grp->cmd_count = 1u;
    grp->ctx = set;
    if(!mos_shell_add_cmds(shell, grp))
    {
        *grp = prev;
        return false;
    }
    return true;
}

/* 注册 ref 命令组：diag 提供引用计数查询适配器，只对应用确认的引用对象调用。 */
bool mos_shell_mem_add_ref_cmd(mos_shell_t *shell, mos_shell_cmd_group_t *grp,
                               mos_shell_ref_diag_t *diag)
{
    mos_shell_cmd_group_t prev;

    if(shell == NULL || grp == NULL || diag == NULL)
    {
        return false;
    }

    prev = *grp;
    grp->cmds = s_ref_cmds;
    grp->cmd_count = 1u;
    grp->ctx = diag;
    if(!mos_shell_add_cmds(shell, grp))
    {
        *grp = prev;
        return false;
    }
    return true;
}
