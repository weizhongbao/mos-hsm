/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * ============================================================
 * MOS 分层状态机引擎（mos_hsm.c）
 * ============================================================
 *
 * 提供 HSM 的状态表校验、ENTRY/EXIT/INIT 链、LCA 迁移与事件冒泡派发。
 * AO 的主 HSM 内嵌在 mos_ao_t 里；正交组件是应用自持的 mos_hsm_t，
 * 由容器状态的 handler 通过 mos_hsm_dispatch(ao, hsm, evt) 逐个派发。
 * ============================================================
 */
#include "mos.h"
#include "mos_internal.h"

#include <string.h>

/* HSM 生命周期阶段，存放在 flags 的 PHASE 位段，用来拒绝回调中的非法迁移。 */
enum
{
    MOS_HSM_LIFE_NONE = 0u, /* 普通事件处理期 */
    MOS_HSM_LIFE_ENTRY,     /* 正在执行 ENTRY 回调 */
    MOS_HSM_LIFE_EXIT,      /* 正在执行 EXIT 回调 */
    MOS_HSM_LIFE_INIT       /* 正在执行 INIT 回调 */
};

static mos_ao_t  *s_current_ao;   /* 正在执行 on_event 的 AO；空闲为 NULL */
static mos_hsm_t *s_dispatch_hsm; /* 当前 AO 正在执行的 HSM（容器或组件）；空闲为 NULL */

/* 读取 HSM 标志位：置位返回 true。 */
static bool hsm_flag(const mos_hsm_t *hsm, uint8_t flag)
{
    return (hsm->flags & flag) != 0u;
}

/* 置位 HSM 标志。 */
static void hsm_set_flag(mos_hsm_t *hsm, uint8_t flag)
{
    hsm->flags = (uint8_t)(hsm->flags | flag);
}

/* 清除 HSM 标志。 */
static void hsm_clear_flag(mos_hsm_t *hsm, uint8_t flag)
{
    hsm->flags = (uint8_t)(hsm->flags & (uint8_t)~flag);
}

/* 读取生命周期阶段（NONE/ENTRY/EXIT/INIT）。 */
static uint8_t hsm_phase(const mos_hsm_t *hsm)
{
    return (uint8_t)((hsm->flags & MOS_HSM_F_PHASE_MASK) >> MOS_HSM_F_PHASE_SHIFT);
}

/* 写入生命周期阶段，不影响其它标志位。 */
static void hsm_set_phase(mos_hsm_t *hsm, uint8_t phase)
{
    hsm->flags = (uint8_t)((hsm->flags & (uint8_t)~MOS_HSM_F_PHASE_MASK) |
                           (uint8_t)((phase << MOS_HSM_F_PHASE_SHIFT) & MOS_HSM_F_PHASE_MASK));
}

/* 见 mos_internal.h：清空当前 AO/HSM 上下文。 */
void mos_priv_hsm_reset(void)
{
    s_current_ao = NULL;
    s_dispatch_hsm = NULL;
}

/* 见 mos.h：当前正在执行回调的 AO，空闲为 NULL。 */
mos_ao_t *mos_current_ao(void)
{
    return s_current_ao;
}

/* 见 mos.h：当前正在执行回调的 HSM（容器或组件），空闲为 NULL。 */
mos_hsm_t *mos_current_hsm(void)
{
    return s_dispatch_hsm;
}

/* ao 当前正在执行的 HSM：组件派发期间是该组件，否则是 AO 主 HSM。 */
static mos_hsm_t *priv_ao_hsm(mos_ao_t *ao)
{
    return (ao == s_current_ao) ? s_dispatch_hsm : &ao->hsm;
}

/* 持临界区成对切换当前 AO/HSM 上下文，避免抢占或中断窗口读到错配组合。 */
static void priv_ctx_enter(mos_ao_t *ao, mos_hsm_t *hsm, mos_ao_t **ao_saved, mos_hsm_t **hsm_saved)
{
    mos_crit_token_t key = mos_critical_enter_save();

    *ao_saved = s_current_ao;
    *hsm_saved = s_dispatch_hsm;
    s_current_ao = ao;
    s_dispatch_hsm = hsm;
    mos_critical_exit_restore(key);
}

/* 持临界区成对恢复进入前保存的 AO/HSM 上下文。 */
static void priv_ctx_leave(mos_ao_t *ao_saved, mos_hsm_t *hsm_saved)
{
    mos_crit_token_t key = mos_critical_enter_save();

    s_current_ao = ao_saved;
    s_dispatch_hsm = hsm_saved;
    mos_critical_exit_restore(key);
}

/* 生成“状态 -> 顶层状态”的父链路径：path[0] 为该状态，后续逐级向上；
 * 用于 entry/exit/LCA 计算。超过 MOS_MAX_HSM_DEPTH 视为表损坏。 */
static void priv_hsm_build_path(const mos_hsm_t *hsm, uint8_t state, uint8_t *path, uint8_t *len)
{
    uint8_t count = 0u;
    uint8_t cur = state;

    while((cur != MOS_STATE_NONE) && (count < MOS_MAX_HSM_DEPTH))
    {
        path[count++] = cur;
        cur = hsm->states[cur].parent;
    }

    if(cur != MOS_STATE_NONE)
    {
        MOS_ASSERT(false);
        *len = 0u;
        return;
    }

    *len = count;
}

/* 向某个状态的 on_event 投递 ENTRY/EXIT/INIT，并在回调期间标记生命周期阶段。 */
static void priv_hsm_life_evt(mos_ao_t *ao, const mos_state_t *s, mos_sig_t sig)
{
    mos_evt_t evt;
    mos_hsm_t *hsm;
    uint8_t previous_phase;

    if(s->on_event == NULL)
    {
        return;
    }

    evt.sig = sig;
    evt.src = ao->prio;
    evt.dst = ao->prio;
    evt.arg = 0u;
    evt.ptr = NULL;
    hsm = priv_ao_hsm(ao);
    previous_phase = hsm_phase(hsm);
    if(sig == MOS_SIG_ENTRY)
    {
        hsm_set_phase(hsm, MOS_HSM_LIFE_ENTRY);
    }
    else if(sig == MOS_SIG_EXIT)
    {
        hsm_set_phase(hsm, MOS_HSM_LIFE_EXIT);
    }
    else
    {
        hsm_set_phase(hsm, MOS_HSM_LIFE_INIT);
    }
    (void)s->on_event(ao, &evt);
    hsm_set_phase(hsm, previous_phase);
}

/* 进入单个状态：先 trace，再投递 ENTRY。 */
static void priv_hsm_enter_one(mos_ao_t *ao, const mos_state_t *s, uint8_t state)
{
    MOS_TRACE_ENTRY(ao, state);
    priv_hsm_life_evt(ao, s, MOS_SIG_ENTRY);
}

/* 退出单个状态：先 trace，再投递 EXIT。 */
static void priv_hsm_exit_one(mos_ao_t *ao, const mos_state_t *s, uint8_t state)
{
    MOS_TRACE_EXIT(ao, state);
    priv_hsm_life_evt(ao, s, MOS_SIG_EXIT);
}

/* 按“从高层到低层”的顺序执行 ENTRY 链，例如 TOP -> SUB -> LEAF。 */
static void priv_hsm_enter_chain(mos_ao_t *ao, mos_hsm_t *hsm, uint8_t state)
{
    uint8_t path[MOS_MAX_HSM_DEPTH];
    uint8_t len = 0u;
    uint8_t i;

    priv_hsm_build_path(hsm, state, path, &len);
    for(i = len; i > 0u; i--)
    {
        priv_hsm_enter_one(ao, &hsm->states[path[i - 1u]], path[i - 1u]);
    }
}

/* INIT 只能迁移到当前状态的严格子孙，避免跳出层级导致重复 ENTRY/EXIT。 */
static bool priv_hsm_is_descendant(const mos_hsm_t *hsm, uint8_t next, uint8_t ancestor)
{
    uint8_t cur = next;

    if(next == ancestor)
    {
        return false;
    }
    while(cur != MOS_STATE_NONE)
    {
        cur = hsm->states[cur].parent;
        if(cur == ancestor)
        {
            return true;
        }
    }
    return false;
}

/* 执行 INIT 下钻：允许某个状态在 ENTRY 完成后自动迁移到更具体的默认子状态；
 * INIT_GUARD 标志防止 INIT 重入造成死循环。 */
static void priv_hsm_init_chain(mos_ao_t *ao, mos_hsm_t *hsm)
{
    if(hsm_flag(hsm, MOS_HSM_F_INIT_GUARD))
    {
        return;
    }

    hsm_set_flag(hsm, MOS_HSM_F_INIT_GUARD);
    for(;;)
    {
        const mos_state_t *state = &hsm->states[hsm->current];
        uint8_t before = hsm->current;

        if(state->on_event == NULL)
        {
            break;
        }
        priv_hsm_life_evt(ao, state, MOS_SIG_INIT);
        if(hsm->current == before)
        {
            break;
        }
    }
    hsm_clear_flag(hsm, MOS_HSM_F_INIT_GUARD);
}

/* 在一条路径里找 key 的位置，找不到返回 -1。 */
static int priv_path_index(const uint8_t *path, uint8_t len, uint8_t key)
{
    uint8_t i;

    for(i = 0u; i < len; i++)
    {
        if(path[i] == key)
        {
            return (int)i;
        }
    }
    return -1;
}

/* 计算两条路径的最低公共祖先：返回其在 src_path 中的位置，无公共祖先返回 -1。 */
static int priv_hsm_find_lca_index(const uint8_t *src_path, uint8_t src_len,
                                   const uint8_t *dst_path, uint8_t dst_len)
{
    uint8_t i;

    /* 校验过的状态表只有一个根，两条路径必在根处相交；
     * 仍按 src_len 定界：mos_on_assert 返回时 build_path 可能给出长 0 的
     * 截断路径，无界扫描会越界，此时返回 -1 由调用方断言拒绝。 */
    for(i = 0u; i < src_len; i++)
    {
        if(priv_path_index(dst_path, dst_len, src_path[i]) >= 0)
        {
            return (int)i;
        }
    }
    return -1;
}

/* 每个状态的 parent 链必须能走到唯一根，且中途不能成环。 */
static bool priv_hsm_chain_reaches_root(const mos_state_t *states, uint8_t start)
{
    uint8_t seen[32];
    uint8_t cur = start;
    uint8_t steps = 0u;

    memset(seen, 0, sizeof(seen));
    while(cur != MOS_HSM_ROOT_PARENT)
    {
        if(steps >= MOS_MAX_HSM_DEPTH)
        {
            return false;
        }
        if((seen[cur >> 3] & (uint8_t)(1u << (cur & 7u))) != 0u)
        {
            return false;
        }
        seen[cur >> 3] |= (uint8_t)(1u << (cur & 7u));
        cur = states[cur].parent;
        steps++;
    }
    return true;
}

/* 检查已通过校验的状态表是否显式使用了 MOS_STATE_F_COMPOSITE 标注。 */
bool mos_priv_hsm_table_has_comp_hint(const mos_state_t *states, uint8_t state_count)
{
    uint8_t i;

    if(states == NULL)
    {
        return false;
    }
    for(i = 0u; i < state_count; i++)
    {
        if((states[i].flags & MOS_STATE_F_COMPOSITE) != 0u)
        {
            return true;
        }
    }
    return false;
}

/* HSM 表必须有且仅有一个根：parent == MOS_HSM_ROOT_PARENT，且强制放在下标 0。
 * 同时校验：flags 未定义位与 reserved 均为 0；若任意状态标注了 MOS_STATE_F_COMPOSITE，
 * 则要求标注集合与实际拥有子状态的复合态集合完全一致；所有 parent 落在表内、可达根且无环。 */
bool mos_priv_hsm_table_valid(const mos_state_t *states, uint8_t state_count)
{
    uint8_t has_child[32];
    uint8_t i;
    uint8_t root_count = 0u;
    bool any_comp_flag = false;

    if((states == NULL) || (state_count == 0u))
    {
        return false;
    }

    memset(has_child, 0, sizeof(has_child));
    for(i = 0u; i < state_count; i++)
    {
        if(((states[i].flags & (uint8_t)~MOS_STATE_F_ALL) != 0u) ||
           (states[i].reserved != 0u))
        {
            return false;
        }
        if((states[i].flags & MOS_STATE_F_COMPOSITE) != 0u)
        {
            any_comp_flag = true;
        }
        if(states[i].parent == MOS_HSM_ROOT_PARENT)
        {
            root_count++;
            if(i != 0u)
            {
                return false;
            }
        }
        else if(states[i].parent >= state_count)
        {
            return false;
        }
        else
        {
            uint8_t p = states[i].parent;
            has_child[p >> 3] = (uint8_t)(has_child[p >> 3] | (uint8_t)(1u << (p & 7u)));
        }
    }
    if(root_count != 1u)
    {
        return false;
    }
    if(any_comp_flag)
    {
        for(i = 0u; i < state_count; i++)
        {
            bool marked = (states[i].flags & MOS_STATE_F_COMPOSITE) != 0u;
            bool actual = (has_child[i >> 3] & (uint8_t)(1u << (i & 7u))) != 0u;
            if(marked != actual)
            {
                return false;
            }
        }
    }

    for(i = 0u; i < state_count; i++)
    {
        if(!priv_hsm_chain_reaches_root(states, i))
        {
            return false;
        }
    }
    return true;
}

/*====================================================================
 *  公开接口
 *==================================================================== */

#if MOS_ENABLE_HSM_HISTORY
/* 见 mos_internal.h：校验历史缓冲指针与长度是否匹配。 */
bool mos_priv_hsm_hist_args_valid(uint8_t state_count, const uint8_t *hist, uint8_t hist_len)
{
    if(hist == NULL)
    {
        return hist_len == 0u;
    }
    return (state_count > 0u) && (hist_len >= state_count);
}

/* 是否存在以 s 为 parent 的状态（复合态）：表启用了显式标注时走 O(1) 位测试。 */
static bool priv_hsm_is_composite(const mos_hsm_t *hsm, uint8_t s)
{
    uint8_t i;

    if(hsm_flag(hsm, MOS_HSM_F_COMPOSITE_HINT))
    {
        return (hsm->states[s].flags & MOS_STATE_F_COMPOSITE) != 0u;
    }
    for(i = 0u; i < hsm->state_count; i++)
    {
        if(hsm->states[i].parent == s)
        {
            return true;
        }
    }
    return false;
}

/* state 是否为 ancestor 自身或其子孙。 */
static bool priv_hsm_is_under(const mos_hsm_t *hsm, uint8_t state, uint8_t ancestor)
{
    uint8_t cur = state;

    while(cur != MOS_STATE_NONE)
    {
        if(cur == ancestor)
        {
            return true;
        }
        cur = hsm->states[cur].parent;
    }
    return false;
}

static void priv_hsm_hist_clear(mos_hsm_t *hsm)
{
    uint8_t i;

    if((hsm == NULL) || (hsm->hist == NULL))
    {
        return;
    }
    for(i = 0u; i < hsm->state_count; i++)
    {
        hsm->hist[i] = MOS_STATE_NONE;
    }
}

/* 退出复合态 s 时记录深历史为当前叶子。 */
static void priv_hsm_hist_note_exit(mos_hsm_t *hsm, uint8_t s)
{
    if((hsm->hist == NULL) || (hsm->current >= hsm->state_count) ||
       !priv_hsm_is_composite(hsm, s))
    {
        return;
    }
    hsm->hist[s] = hsm->current;
}

/* 解析历史目标；失败返回 MOS_STATE_NONE。composite=复合态，非正交组件。 */
static uint8_t priv_hsm_hist_resolve(const mos_hsm_t *hsm, uint8_t composite,
                                     bool deep)
{
    uint8_t leaf = MOS_STATE_NONE;
    uint8_t i;
    uint8_t cur;

    if((hsm == NULL) || (composite >= hsm->state_count) ||
       !priv_hsm_is_composite(hsm, composite))
    {
        return MOS_STATE_NONE;
    }

    if(hsm->hist != NULL)
    {
        leaf = hsm->hist[composite];
    }
    if((leaf >= hsm->state_count) || (leaf == composite) ||
       !priv_hsm_is_under(hsm, leaf, composite))
    {
        if((hsm->initial < hsm->state_count) && (hsm->initial != composite) &&
           priv_hsm_is_under(hsm, hsm->initial, composite))
        {
            leaf = hsm->initial;
        }
        else
        {
            leaf = MOS_STATE_NONE;
            for(i = 0u; i < hsm->state_count; i++)
            {
                if(hsm->states[i].parent == composite)
                {
                    leaf = i;
                    break;
                }
            }
            if(leaf == MOS_STATE_NONE)
            {
                return MOS_STATE_NONE;
            }
        }
    }

    if(deep)
    {
        return leaf;
    }

    /* 浅历史：回到 composite 的直接子态，再交 INIT 下钻。 */
    cur = leaf;
    while((cur != MOS_STATE_NONE) && (hsm->states[cur].parent != composite))
    {
        cur = hsm->states[cur].parent;
    }
    return ((cur != MOS_STATE_NONE) && (hsm->states[cur].parent == composite))
               ? cur
               : MOS_STATE_NONE;
}
#endif /* MOS_ENABLE_HSM_HISTORY */

/* 初始化正交组件 HSM：校验状态表并记录 initial，不启动（current=NONE）；
 * 组件须由 mos_hsm_start() 显式启动，AO 主 HSM 由内核经 mos_ao_init() 内部初始化。 */
bool mos_hsm_init(mos_hsm_t *hsm, const mos_state_t *states, uint8_t state_count, uint8_t initial)
{
    if(hsm == NULL)
    {
        return false;
    }

    if((initial >= state_count) || !mos_priv_hsm_table_valid(states, state_count))
    {
        memset(hsm, 0, sizeof(*hsm));
        hsm->current = MOS_STATE_NONE;
        hsm->initial = MOS_STATE_NONE;
        hsm->source = MOS_STATE_NONE;
        return false;
    }

    hsm->states = states;
    hsm->state_count = state_count;
    /* 未启动：current 为 NONE；start 时再写入 initial 并跑 ENTRY。 */
    hsm->current = MOS_STATE_NONE;
    hsm->initial = initial;
    hsm->flags = mos_priv_hsm_table_has_comp_hint(states, state_count)
                     ? MOS_HSM_F_COMPOSITE_HINT
                     : 0u;
    hsm->source = MOS_STATE_NONE;
#if MOS_ENABLE_HSM_HISTORY
    hsm->hist = NULL;
#endif
    return true;
}

/* 启动 HSM：执行 ENTRY 链与 INIT 下钻；主 HSM 启动后补置就绪位。 */
bool mos_hsm_start(mos_ao_t *ao, mos_hsm_t *hsm)
{
    mos_ao_t *ao_saved;
    mos_hsm_t *hsm_saved;

    if(!mos_priv_ao_registered(ao) || (hsm == NULL) || (hsm->states == NULL) ||
       (hsm->state_count == 0u) || (hsm->initial >= hsm->state_count))
    {
        return false;
    }
    if(hsm_flag(hsm, MOS_HSM_F_STARTED))
    {
        MOS_ASSERT(false);
        return false;
    }

    /* 先置 DISPATCHING 再置 STARTED：ENTRY/INIT 链执行期间，并发的
     * mos_hsm_dispatch 要么看到未启动直接返回，要么命中 DISPATCHING 断言
     * 后返回，不会把事件派进半启动的 HSM。 */
    hsm->current = hsm->initial;
    hsm_set_flag(hsm, MOS_HSM_F_DISPATCHING);
    hsm_set_flag(hsm, MOS_HSM_F_STARTED);
    priv_ctx_enter(ao, hsm, &ao_saved, &hsm_saved);
    priv_hsm_enter_chain(ao, hsm, hsm->current);
    priv_hsm_init_chain(ao, hsm);
    priv_ctx_leave(ao_saved, hsm_saved);
    hsm_clear_flag(hsm, MOS_HSM_F_DISPATCHING);

    if(hsm == &ao->hsm)
    {
        mos_priv_ao_started(ao);
    }
    return true;
}

/* 见 mos.h：单独停止一个正交组件（或独立）HSM；保留 ao->comps[] 槽位与 hist 绑定。 */
bool mos_hsm_stop(mos_ao_t *ao, mos_hsm_t *hsm)
{
    mos_sched_status_t lock;

    if((ao == NULL) || (hsm == NULL) || !mos_priv_ao_registered(ao))
    {
        return false;
    }
    if((hsm == &ao->hsm) || mos_priv_in_isr() ||
       ((s_current_ao != NULL) && (s_current_ao != ao)))
    {
        MOS_ASSERT(false);
        return false;
    }

    lock = mos_sched_lock(MOS_MAX_AO);
    if(hsm_flag(hsm, MOS_HSM_F_DISPATCHING))
    {
        mos_sched_unlock(lock);
        MOS_ASSERT(false);
        return false;
    }
    if(!hsm_flag(hsm, MOS_HSM_F_STARTED))
    {
        mos_sched_unlock(lock);
        return false;
    }

    mos_priv_hsm_stop(ao, hsm);
    mos_sched_unlock(lock);
    return true;
}

/* 按当前叶到根退出 HSM；生命周期回调期间置 DISPATCHING，避免重入派发。
 * 清除运行期标志时保留 MOS_HSM_F_COMPOSITE_HINT，使重启后仍维持 O(1) 判定。 */
void mos_priv_hsm_stop(mos_ao_t *ao, mos_hsm_t *hsm)
{
    mos_ao_t *ao_saved;
    mos_hsm_t *hsm_saved;

    if((ao == NULL) || (hsm == NULL))
    {
        return;
    }
    if(hsm_flag(hsm, MOS_HSM_F_STARTED) && (hsm->states != NULL) &&
       (hsm->current < hsm->state_count))
    {
        uint8_t path[MOS_MAX_HSM_DEPTH];
        uint8_t len = 0u;
        uint8_t i;

        hsm_set_flag(hsm, MOS_HSM_F_DISPATCHING);
        priv_ctx_enter(ao, hsm, &ao_saved, &hsm_saved);
        priv_hsm_build_path(hsm, hsm->current, path, &len);
        for(i = 0u; i < len; i++)
        {
            priv_hsm_exit_one(ao, &hsm->states[path[i]], path[i]);
        }
        priv_ctx_leave(ao_saved, hsm_saved);
    }

    /* 停后不再处于任何态；再次 start 才从 initial 进入。 */
    hsm->current = MOS_STATE_NONE;
    hsm->source = MOS_STATE_NONE;
    hsm->flags = (uint8_t)(hsm->flags &
                           (uint8_t)~(MOS_HSM_F_STARTED | MOS_HSM_F_DISPATCHING |
                                      MOS_HSM_F_TRAN_TAKEN | MOS_HSM_F_INIT_GUARD |
                                      MOS_HSM_F_PHASE_MASK));
#if MOS_ENABLE_HSM_HISTORY
    priv_hsm_hist_clear(hsm);
#endif
}

/* 向 hsm 派发事件：当前状态若返回 SUPER 则继续向父状态冒泡；
 * 若 on_event 内部触发了 transition，则本次派发立即结束。 */
void mos_hsm_dispatch(mos_ao_t *ao, mos_hsm_t *hsm, const mos_evt_t *evt)
{
    mos_ao_t *ao_saved;
    mos_hsm_t *hsm_saved;
    uint8_t source_saved;
    uint8_t cur;

    if((ao == NULL) || (hsm == NULL) || (evt == NULL))
    {
        return;
    }
    if((hsm->states == NULL) || (hsm->current >= hsm->state_count) ||
       !hsm_flag(hsm, MOS_HSM_F_STARTED))
    {
        return;
    }
    if(hsm_flag(hsm, MOS_HSM_F_DISPATCHING))
    {
        MOS_ASSERT(false);
        return;
    }

    hsm_set_flag(hsm, MOS_HSM_F_DISPATCHING);
    source_saved = hsm->source;
    priv_ctx_enter(ao, hsm, &ao_saved, &hsm_saved);
    /* trace 放在守卫与上下文切换之后、handler 之前：回调里可用 mos_current_hsm()
     * 区分本次派发落在哪个 HSM（容器或组件）。此时 DISPATCHING 已置位，
     * 钩子必须只读——再派发/迁移同一 HSM 会被断言拒绝。 */
    MOS_TRACE_DISPATCH(ao, evt);
    {
        bool prof_main = (hsm == &ao->hsm);
        uint32_t prof_ep = prof_main ? MOS_PROF_EPOCH() : 0u;
        uint32_t prof_t0 = prof_main ? MOS_PROF_BEGIN() : 0u;

        for(cur = hsm->current; cur != MOS_STATE_NONE; )
        {
            const mos_state_t *state = &hsm->states[cur];
            mos_evt_rc_t rc;

            if(state->on_event == NULL)
            {
                cur = state->parent;
                continue;
            }

            /* 不能只比较 current：自迁移以及 A->B->A 都会回到原编号。 */
            hsm_clear_flag(hsm, MOS_HSM_F_TRAN_TAKEN);
            hsm->source = cur;
            rc = state->on_event(ao, evt);
            if(hsm_flag(hsm, MOS_HSM_F_TRAN_TAKEN) || (rc != MOS_EVT_SUPER))
            {
                break;
            }
            cur = state->parent;
        }

        /* leave 前仅对 AO 主 HSM 记账，避免正交子组件重复计入 ao->prio。 */
        if(prof_main)
        {
            MOS_PROF_END(ao, evt, prof_t0, prof_ep);
        }
    }

    hsm->source = source_saved;
    priv_ctx_leave(ao_saved, hsm_saved);
    hsm_clear_flag(hsm, MOS_HSM_F_DISPATCHING);
}

/* 在上下文守卫与（空闲顶层调用时的）调度锁保护下执行一次显式迁移。 */
static bool priv_hsm_transition_body(mos_ao_t *ao, mos_hsm_t *hsm, uint8_t next)
{
    mos_ao_t *ao_saved;
    mos_hsm_t *hsm_saved;
    uint8_t src_path[MOS_MAX_HSM_DEPTH];
    uint8_t current_path[MOS_MAX_HSM_DEPTH];
    uint8_t dst_path[MOS_MAX_HSM_DEPTH];
    uint8_t src_len = 0u;
    uint8_t current_len = 0u;
    uint8_t dst_len = 0u;
    uint8_t source;
    uint8_t lca;
    uint8_t was_dispatching;
    int lca_dst_idx = -1;
    int exit_count;
    int i;

    if((hsm->states == NULL) || (next >= hsm->state_count) || (hsm->current >= hsm->state_count) ||
       ((hsm->source != MOS_STATE_NONE) && (hsm->source >= hsm->state_count)) ||
       !hsm_flag(hsm, MOS_HSM_F_STARTED) ||
       (hsm_phase(hsm) == MOS_HSM_LIFE_ENTRY) || (hsm_phase(hsm) == MOS_HSM_LIFE_EXIT) ||
       ((hsm_phase(hsm) == MOS_HSM_LIFE_INIT) &&
        !priv_hsm_is_descendant(hsm, next, hsm->current)))
    {
        MOS_ASSERT(false);
        return false;
    }

    source = (hsm->source != MOS_STATE_NONE) ? hsm->source : hsm->current;
    priv_hsm_build_path(hsm, source, src_path, &src_len);
    priv_hsm_build_path(hsm, hsm->current, current_path, &current_len);
    priv_hsm_build_path(hsm, next, dst_path, &dst_len);

    if((next == source) || priv_hsm_is_descendant(hsm, source, next))
    {
        lca = hsm->states[next].parent;
    }
    else
    {
        int lca_src_idx = priv_hsm_find_lca_index(src_path, src_len,
                                                dst_path, dst_len);
        if(lca_src_idx < 0)
        {
            /* 正常模型不可达；断言返回导致路径被截断时防御性拒绝。 */
            MOS_ASSERT(false);
            return false;
        }
        lca = src_path[lca_src_idx];
    }

    if(lca != MOS_STATE_NONE)
    {
        exit_count = priv_path_index(current_path, current_len, lca);
        lca_dst_idx = priv_path_index(dst_path, dst_len, lca);
        if((exit_count < 0) || (lca_dst_idx < 0))
        {
            MOS_ASSERT(false);
            return false;
        }
    }
    else
    {
        exit_count = (int)current_len;
        lca_dst_idx = (int)dst_len;
    }

    hsm_set_flag(hsm, MOS_HSM_F_TRAN_TAKEN);
#if MOS_ENABLE_STATS
    {
        mos_crit_token_t key = mos_critical_enter_save();
        MOS_STATS_INC(hsm_transition_count);
        mos_critical_exit_restore(key);
    }
#endif
    MOS_TRACE_TRANSITION(ao, hsm->current, next);

    /* 执行链期间把派发上下文切到目标 hsm：显式迁移的 hsm 可能不是
     * s_dispatch_hsm（容器派发中迁移组件，或反之），此时生命周期阶段标记
     * 与 mos_current_hsm()/MOS_TRAN 的解析都必须落在目标上；
     * hsm 本就是派发中 HSM 时，enter/leave 只是多保存恢复一次。 */
    /* 目标 hsm 未在派发中才临时置 DISPATCHING：防止本迁移的 EXIT/ENTRY/INIT
     * 回调里再对它 mos_hsm_dispatch 造成派发重入；本就派发中的路径不碰标志，
     * 结束仅清除自己置上的位（外层派发的标志不能动）。 */
    was_dispatching = hsm_flag(hsm, MOS_HSM_F_DISPATCHING) ? 1u : 0u;
    if(was_dispatching == 0u)
    {
        hsm_set_flag(hsm, MOS_HSM_F_DISPATCHING);
    }
    priv_ctx_enter(ao, hsm, &ao_saved, &hsm_saved);

    /* 从当前叶子一路退出到公共祖先的下一层。 */
    for(i = 0; i < exit_count; i++)
    {
#if MOS_ENABLE_HSM_HISTORY
        /* 退出前 current 仍是叶子，给被退出的复合态记深历史。 */
        priv_hsm_hist_note_exit(hsm, current_path[i]);
#endif
        priv_hsm_exit_one(ao, &hsm->states[current_path[i]], current_path[i]);
    }

    hsm->current = next;

    /* 从公共祖先的下一层一路进入到目标叶子；无公共祖先时从根开始。 */
    for(i = lca_dst_idx - 1; i >= 0; i--)
    {
        priv_hsm_enter_one(ao, &hsm->states[dst_path[i]], dst_path[i]);
    }

    hsm->source = MOS_STATE_NONE;
    priv_hsm_init_chain(ao, hsm);
    priv_ctx_leave(ao_saved, hsm_saved);
    if(was_dispatching == 0u)
    {
        hsm_clear_flag(hsm, MOS_HSM_F_DISPATCHING);
    }
    return true;
}

/* 见 mos.h：强制迁移指定 HSM。禁止 ISR 与跨 AO 调用；无活跃派发上下文的顶层调用
 * 自动持调度锁，防止 PREEMPT 下在迁移半途被高优先级 AO 抢占观察到中间态。 */
bool mos_hsm_transition_to(mos_ao_t *ao, mos_hsm_t *hsm, uint8_t next)
{
    bool ok;

    if((ao == NULL) || (hsm == NULL))
    {
        return false;
    }
    if(mos_priv_in_isr() || ((s_current_ao != NULL) && (s_current_ao != ao)))
    {
        MOS_ASSERT(false);
        return false;
    }
    if(s_current_ao == NULL)
    {
        mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);
        ok = priv_hsm_transition_body(ao, hsm, next);
        mos_sched_unlock(lock);
        return ok;
    }
    return priv_hsm_transition_body(ao, hsm, next);
}

/* 见 mos.h：目标 HSM 取“当前派发中的 HSM”（组件派发中是组件，否则是 AO 主 HSM）。 */
bool mos_hsm_transition(mos_ao_t *ao, uint8_t next)
{
    if(ao == NULL)
    {
        return false;
    }
    return mos_hsm_transition_to(ao, priv_ao_hsm(ao), next);
}

#if MOS_ENABLE_HSM_HISTORY
bool mos_hsm_hist_bind(mos_hsm_t *hsm, uint8_t *hist, uint8_t hist_len)
{
    uint8_t i;

    if((hsm == NULL) || (hsm->states == NULL) || (hsm->state_count == 0u) ||
       hsm_flag(hsm, MOS_HSM_F_STARTED) ||
       !mos_priv_hsm_hist_args_valid(hsm->state_count, hist, hist_len))
    {
        return false;
    }
    hsm->hist = hist;
    if(hist != NULL)
    {
        for(i = 0u; i < hsm->state_count; i++)
        {
            hist[i] = MOS_STATE_NONE;
        }
    }
    return true;
}

uint8_t mos_hsm_hist_get(const mos_hsm_t *hsm, uint8_t composite)
{
    if((hsm == NULL) || (hsm->hist == NULL) || (composite >= hsm->state_count) ||
       !priv_hsm_is_composite(hsm, composite))
    {
        return MOS_STATE_NONE;
    }
    return hsm->hist[composite];
}

void mos_hsm_hist_clear(mos_hsm_t *hsm)
{
    priv_hsm_hist_clear(hsm);
}

bool mos_hsm_transition_hist_to(mos_ao_t *ao, mos_hsm_t *hsm, uint8_t composite,
                                bool deep)
{
    uint8_t target;

    if((ao == NULL) || (hsm == NULL))
    {
        return false;
    }
    target = priv_hsm_hist_resolve(hsm, composite, deep);
    if(target == MOS_STATE_NONE)
    {
        return false;
    }
    return mos_hsm_transition_to(ao, hsm, target);
}

bool mos_hsm_transition_hist(mos_ao_t *ao, uint8_t composite, bool deep)
{
    if(ao == NULL)
    {
        return false;
    }
    return mos_hsm_transition_hist_to(ao, priv_ao_hsm(ao), composite, deep);
}
#endif /* MOS_ENABLE_HSM_HISTORY */

/* 读取 AO 主 HSM 当前叶子；未启动/已停止为 MOS_STATE_NONE。 */
uint8_t mos_ao_state(const mos_ao_t *ao)
{
    return (ao != NULL) ? ao->hsm.current : MOS_STATE_NONE;
}

/* 读取任意 HSM 当前叶子；未启动/已停止为 MOS_STATE_NONE。 */
uint8_t mos_hsm_state(const mos_hsm_t *hsm)
{
    return (hsm != NULL) ? hsm->current : MOS_STATE_NONE;
}
