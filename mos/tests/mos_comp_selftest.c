/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖 AO 正交组件注册表：注册校验（参数/重复/槽满）、mos_start 自动启动顺序、
 * mos_ao_comp_dispatch 扇出顺序与未启动跳过、mos_ao_comp_count、
 * 以及“已启动 AO 上注册立即启动 / 容器 ENTRY 内注册”两条路径；COOP、PREEMPT 共用。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT \
 *       mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/tests/mos_comp_selftest.c
 */
#include <stdio.h>

#include "mos.h"
#include "mos_internal.h"
#include "mos_test_util.h"

#include <stdlib.h>
#include <string.h>

#define CHECK(c_) do { if(!(c_)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c_); \
    exit(1); \
} } while(0)

#if MOS_AO_MAX_COMP == 0u
/* 组件注册表整体裁剪后本测试无可测内容：空跑 PASS，仅验证该配置可编译链接。 */
int main(void)
{
    puts("mos_comp_selftest PASS (MOS_AO_MAX_COMP=0)");
    return 0;
}
#else

enum
{
    SIG_TICK = 1u,
    SIG_FORCE      /* 容器 handler 中显式迁移组件 0（MOS_TRAN_HSM 用例） */
};

enum
{
    C_ROOT,
    C_COUNT
};

enum
{
    P_ROOT,
    P_LEAF,
    P_COUNT
};

/* 故障注入专用组件的状态编号。 */
enum
{
    I_ROOT,
    I_LEAF,
    I_COUNT
};

static mos_ao_t  s_ao;
static mos_ao_t  s_late_ao;
static mos_ao_t  s_inj_ao;                /* 故障注入用 AO */
static mos_evt_t s_queue[8];
static mos_evt_t s_late_queue[4];
static mos_evt_t s_inj_queue[4];
static mos_hsm_t s_comp[MOS_AO_MAX_COMP]; /* 槽表按注册顺序排满 */
static mos_hsm_t s_extra;                 /* 第 N+1 个组件，验证槽满 */
static mos_hsm_t s_late;                  /* late_ao 的组件：容器 ENTRY 内注册 */
static mos_hsm_t s_late2;                 /* late_ao 的组件：AO 已启动后注册 */
static mos_hsm_t s_inj;                   /* 故障注入用组件 */
static uint32_t  s_assert_count;          /* mos_on_assert 命中计数 */
static uint8_t   s_inj_mask;              /* 注入使能位：0x01 ENTRY内断言对、
                                         * 0x02 INIT合法下钻、0x04 叶INIT非法迁移、
                                         * 0x08 派发中同组件重入 */

/* 断言钩子：覆盖内核弱默认实现，只计数并返回。
 * 注意：返回型断言钩子只适用于“断言失败即安全返回”的路径——本测试注入的
 * 全是这类路径（mos_hsm_dispatch 重入即返回、mos_hsm_transition 非法即
 * 返回 false、mos_hsm_start 重复启动即返回 false）；对断言后继续执行
 * 会破坏状态的兜底路径不做注入。 */
void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    s_assert_count++;
}

/* 回调事件顺序流水：0x0100=容器 ENTRY，0x1000|tag=组件根 ENTRY，
 * 0x2000|tag=组件根 INIT，0x3000|tag=组件叶 ENTRY，0x4000|tag=组件收到 SIG_TICK；
 * 0x6000/0x6100/0x6200=注入组件根 ENTRY/叶 ENTRY/叶 SIG_TICK。 */
static uint16_t s_seq[32u + 4u * MOS_AO_MAX_COMP];
static uint16_t s_seq_len;

/* 当前正在派发的组件对应的序号：主表内组件返回下标，late/late2 用 0xF0/0xF1。 */
static uint16_t comp_tag(void)
{
    mos_hsm_t *h = mos_current_hsm();
    uint8_t i;

    for(i = 0u; i < MOS_AO_MAX_COMP; i++)
    {
        if(h == &s_comp[i])
        {
            return (uint16_t)i;
        }
    }
    if(h == &s_late)
    {
        return 0xF0u;
    }
    if(h == &s_late2)
    {
        return 0xF1u;
    }
    return 0xFFu;
}

/* 追加一条流水记录；缓冲区足够覆盖本测试全部回调，越界说明测试设计错误。 */
static void seq_push(uint16_t code)
{
    CHECK(s_seq_len < (uint16_t)(sizeof(s_seq) / sizeof(s_seq[0])));
    s_seq[s_seq_len++] = code;
}

/* 组件根状态：记录 ENTRY/INIT 后下钻到叶状态。 */
static mos_evt_rc_t p_root(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == MOS_SIG_ENTRY)
    {
        seq_push((uint16_t)(0x1000u | comp_tag()));
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_INIT)
    {
        seq_push((uint16_t)(0x2000u | comp_tag()));
        MOS_TRAN(ao, P_LEAF);
    }
    return MOS_EVT_IGNORED;
}

/* 组件叶状态：记录 ENTRY 与业务事件 SIG_TICK。 */
static mos_evt_rc_t p_leaf(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    if(evt->sig == MOS_SIG_ENTRY)
    {
        seq_push((uint16_t)(0x3000u | comp_tag()));
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_TICK)
    {
        seq_push((uint16_t)(0x4000u | comp_tag()));
        return MOS_EVT_OK;
    }
    return MOS_EVT_SUPER;
}

static const mos_state_t s_comp_table[P_COUNT] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, p_root),
    MOS_STATE(P_ROOT, p_leaf)
};

/* 容器根状态：记录 ENTRY；s_late_ao 在自身 ENTRY 内注册组件，
 * 其余业务事件经 mos_ao_comp_dispatch 扇出到全部组件。 */
static mos_evt_rc_t c_root(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == MOS_SIG_ENTRY)
    {
        seq_push(0x0100u);
        /* 容器 ENTRY 内注册组件：AO 已置 STARTED，组件立即执行 ENTRY/INIT，
         * 随后 mos_start 的组件循环按 STARTED 标志跳过它，不会二次启动。 */
        if(ao == &s_late_ao)
        {
            CHECK(mos_ao_comp_init(ao, &s_late, s_comp_table, P_COUNT, P_ROOT));
        }
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_EXIT || evt->sig == MOS_SIG_INIT)
    {
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_FORCE)
    {
        /* 容器派发上下文里 s_dispatch_hsm 指向容器主 HSM，隐式 MOS_TRAN
         * 会迁移容器自身；这里用 MOS_TRAN_HSM 显式迁移组件 0。 */
        if(ao == &s_ao)
        {
            MOS_TRAN_HSM(ao, &s_comp[0], P_ROOT);
        }
        return MOS_EVT_OK;
    }
    mos_ao_comp_dispatch(ao, evt);
    return MOS_EVT_OK;
}

static const mos_state_t s_cont_table[C_COUNT] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, c_root)
};

/* 注入组件根状态：ENTRY 阶段按掩码注入“同组件重入派发 + ENTRY 期非法迁移”
 * 两类断言，INIT 阶段合法下钻到叶状态。 */
static mos_evt_rc_t inj_root(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == MOS_SIG_ENTRY)
    {
        seq_push(0x6000u);
        if((s_inj_mask & 0x01u) != 0u)
        {
            /* 启动期间组件已置 STARTED+DISPATCHING：对同一组件重入派发
             * 命中 DISPATCHING 断言；断言钩子返回后本调用立即返回。 */
            mos_hsm_dispatch(ao, mos_current_hsm(), evt);
            /* ENTRY 生命周期阶段禁止迁移：断言后返回 false。 */
            CHECK(!mos_hsm_transition(ao, I_LEAF));
        }
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_INIT)
    {
        if((s_inj_mask & 0x02u) != 0u)
        {
            MOS_TRAN(ao, I_LEAF); /* 合法下钻：INIT 允许迁到当前状态的子孙 */
        }
        return MOS_EVT_IGNORED;
    }
    return MOS_EVT_IGNORED;
}

/* 注入组件叶状态：INIT 阶段按掩码尝试迁往非子孙（断言）；
 * 业务事件内按掩码对同一组件重入派发（断言）。 */
static mos_evt_rc_t inj_leaf(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == MOS_SIG_ENTRY)
    {
        seq_push(0x6100u);
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_INIT)
    {
        if((s_inj_mask & 0x04u) != 0u)
        {
            /* INIT 只允许迁到当前状态的子孙：I_ROOT 不是 I_LEAF 的子孙，
             * 断言后返回 false，当前状态不变。 */
            CHECK(!mos_hsm_transition(ao, I_ROOT));
        }
        return MOS_EVT_IGNORED;
    }
    if(evt->sig == SIG_TICK)
    {
        seq_push(0x6200u);
        if((s_inj_mask & 0x08u) != 0u)
        {
            /* 组件派发中对同一组件再派发：命中 DISPATCHING 断言，
             * 外层派发不受其影响正常收尾。 */
            mos_hsm_dispatch(ao, mos_current_hsm(), evt);
        }
        return MOS_EVT_OK;
    }
    return MOS_EVT_IGNORED;
}

static const mos_state_t s_inj_table[I_COUNT] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, inj_root),
    MOS_STATE(I_ROOT, inj_leaf)
};

/* 主测试：注册校验 -> 启动顺序 -> 扇出顺序 -> 后注册组件的两条启动路径
 * -> mos_on_assert 故障注入。 */
int main(void)
{
    static const mos_evt_t tick = { SIG_TICK, MOS_AO_INVALID, 0u, 0u, NULL };
    mos_ao_cfg_t cfg;
    uint8_t i;
    uint16_t base;
    uint32_t abase;

    memset(&s_ao, 0, sizeof(s_ao));
    memset(&s_late_ao, 0, sizeof(s_late_ao));
    memset(&s_late, 0, sizeof(s_late));
    memset(&s_late2, 0, sizeof(s_late2));
    memset(&s_extra, 0, sizeof(s_extra));

    CHECK(mos_init());

    /* 参数校验：AO 未注册 / NULL 参数 / 组件与主 HSM 同体 / 状态表非法。 */
    CHECK(!mos_ao_comp_init(&s_ao, &s_comp[0], s_comp_table, P_COUNT, P_ROOT));
    memset(&cfg, 0, sizeof(cfg));
    cfg.name = "cont";
    cfg.queue_buf = s_queue;
    cfg.queue_size = 8u;
    cfg.states = s_cont_table;
    cfg.state_count = C_COUNT;
    cfg.prio = 1u;
    CHECK(mos_ao_init(&s_ao, &cfg));
    mos_priv_ao_accept(&s_ao);
    CHECK(mos_ao_comp_count(&s_ao) == 0u);
    CHECK(mos_ao_comp_count(NULL) == 0u);
    CHECK(!mos_ao_comp_init(NULL, &s_comp[0], s_comp_table, P_COUNT, P_ROOT));
    CHECK(!mos_ao_comp_init(&s_ao, NULL, s_comp_table, P_COUNT, P_ROOT));
    CHECK(!mos_ao_comp_init(&s_ao, &s_ao.hsm, s_cont_table, C_COUNT, C_ROOT));
    CHECK(!mos_ao_comp_init(&s_ao, &s_comp[0], NULL, P_COUNT, P_ROOT));
    CHECK(!mos_ao_comp_init(&s_ao, &s_comp[0], s_comp_table, P_COUNT, P_COUNT));
    CHECK(mos_ao_comp_count(&s_ao) == 0u);

    /* 注册至槽满：每注册一个计数加一。 */
    for(i = 0u; i < MOS_AO_MAX_COMP; i++)
    {
        CHECK(mos_ao_comp_init(&s_ao, &s_comp[i], s_comp_table, P_COUNT, P_ROOT));
        CHECK(mos_ao_comp_count(&s_ao) == (uint8_t)(i + 1u));
    }
    CHECK(!mos_ao_comp_init(&s_ao, &s_extra, s_comp_table, P_COUNT, P_ROOT)); /* 槽满 */
    CHECK(!mos_ao_comp_init(&s_ao, &s_comp[0], s_comp_table, P_COUNT, P_ROOT)); /* 重复 */
    CHECK(mos_ao_comp_count(&s_ao) == (uint8_t)MOS_AO_MAX_COMP);

    /* mos_start 前手动扇出：组件均未启动，事件被静默跳过。 */
    mos_ao_comp_dispatch(&s_ao, &tick);
    mos_ao_comp_dispatch(NULL, &tick);   /* 非法参数：静默返回 */
    mos_ao_comp_dispatch(&s_ao, NULL);
    CHECK(s_seq_len == 0u);

    /* mos_start：容器 ENTRY 最先，其后各组件按注册顺序执行 根ENTRY->根INIT->叶ENTRY。
     * 注意 PREEMPT 下 mos_start 的解锁会立即激活已排队事件，故启动顺序须在投递前校验。 */
    CHECK(mos_start());
    CHECK(s_seq_len == (uint16_t)(1u + 3u * MOS_AO_MAX_COMP));
    CHECK(s_seq[0] == 0x0100u);
    for(i = 0u; i < MOS_AO_MAX_COMP; i++)
    {
        base = (uint16_t)(1u + 3u * i);
        CHECK(s_seq[base] == (uint16_t)(0x1000u | i));
        CHECK(s_seq[base + 1u] == (uint16_t)(0x2000u | i));
        CHECK(s_seq[base + 2u] == (uint16_t)(0x3000u | i));
        CHECK(mos_hsm_state(&s_comp[i]) == P_LEAF);
    }

    /* 扇出顺序 = 注册顺序：TICK 依次送达全部组件。 */
    CHECK(mos_post(&s_ao, SIG_TICK, 0u, NULL));
    test_drain();
    base = (uint16_t)(1u + 3u * MOS_AO_MAX_COMP);
    CHECK(s_seq_len == (uint16_t)(base + MOS_AO_MAX_COMP));
    for(i = 0u; i < MOS_AO_MAX_COMP; i++)
    {
        CHECK(s_seq[base + i] == (uint16_t)(0x4000u | i));
    }

    /* 第二个 AO：mos_start 期间容器 ENTRY 内注册 s_late，立即启动；
     * 组件循环按 STARTED 跳过，之后追加注册 s_late2 也立即启动。 */
    memset(&cfg, 0, sizeof(cfg));
    cfg.name = "late";
    cfg.queue_buf = s_late_queue;
    cfg.queue_size = 4u;
    cfg.states = s_cont_table;
    cfg.state_count = C_COUNT;
    cfg.prio = 2u;
    CHECK(mos_ao_init(&s_late_ao, &cfg));
    mos_priv_ao_accept(&s_late_ao);
    CHECK(mos_start()); /* 可重复调用：s_ao 与其组件均已启动，只启动 late_ao */
    base = s_seq_len;
    CHECK(s_seq[base - 4u] == 0x0100u);              /* late_ao 容器 ENTRY */
    CHECK(s_seq[base - 3u] == 0x10F0u);              /* s_late 根 ENTRY（在容器 ENTRY 内） */
    CHECK(s_seq[base - 2u] == 0x20F0u);              /* s_late 根 INIT */
    CHECK(s_seq[base - 1u] == 0x30F0u);              /* s_late 叶 ENTRY */
    CHECK(mos_ao_comp_count(&s_late_ao) == 1u);
    CHECK(mos_hsm_state(&s_late) == P_LEAF);

    CHECK(mos_ao_comp_init(&s_late_ao, &s_late2, s_comp_table, P_COUNT, P_ROOT));
    base = s_seq_len;
    CHECK(s_seq[base - 3u] == 0x10F1u);              /* 已启动 AO：注册即启动 */
    CHECK(s_seq[base - 2u] == 0x20F1u);
    CHECK(s_seq[base - 1u] == 0x30F1u);
    CHECK(mos_ao_comp_count(&s_late_ao) == 2u);
    CHECK(mos_hsm_state(&s_late2) == P_LEAF);

    /* late_ao 扇出：注册顺序为 s_late 先于 s_late2。 */
    mos_ao_comp_dispatch(&s_late_ao, &tick);
    base = s_seq_len;
    CHECK(s_seq[base - 2u] == 0x40F0u);
    CHECK(s_seq[base - 1u] == 0x40F1u);

    /* s_ao 的组件不受其它 AO 的注册与派发影响，再扇出一次次序不变。 */
    mos_ao_comp_dispatch(&s_ao, &tick);
    base = s_seq_len;
    for(i = 0u; i < MOS_AO_MAX_COMP; i++)
    {
        CHECK(s_seq[base - MOS_AO_MAX_COMP + i] == (uint16_t)(0x4000u | i));
    }
    /* MOS_TRAN_HSM：容器派发上下文中显式迁移组件 0（P_LEAF -> P_ROOT）。
     * 组件执行 叶EXIT -> 根ENTRY -> 根INIT -> 叶ENTRY 共 3 条流水记录，
     * INIT 内部的隐式 MOS_TRAN 也必须解析到组件而非容器；
     * 容器主 HSM 全程不动（序列里不得新增容器 ENTRY 0x0100）。 */
    base = s_seq_len;
    CHECK(mos_post(&s_ao, SIG_FORCE, 0u, NULL));
    test_drain();
    CHECK(s_seq_len == (uint16_t)(base + 3u));
    CHECK(s_seq[base] == 0x1000u);
    CHECK(s_seq[base + 1u] == 0x2000u);
    CHECK(s_seq[base + 2u] == 0x3000u);
    CHECK(mos_hsm_state(&s_comp[0]) == P_LEAF);
    CHECK(mos_ao_state(&s_ao) == C_ROOT);
#if MOS_AO_MAX_COMP > 1u
    CHECK(mos_hsm_state(&s_comp[1]) == P_LEAF); /* 兄弟组件不受影响 */
#endif

    CHECK(mos_ao_comp_count(&s_ao) == (uint8_t)MOS_AO_MAX_COMP);
    CHECK(mos_ao_comp_count(&s_late_ao) == 2u);
    CHECK(mos_current_hsm() == NULL);

    /* ---- mos_on_assert 故障注入 ----
     * 之前的正常路径不得触发任何断言；随后用注入组件依次制造：
     *   a) 组件启动期 ENTRY 内的同组件重入派发（DISPATCHING 断言）；
     *   b) ENTRY 生命周期阶段的非法迁移（断言 + 返回 false）；
     *   c) 叶状态 INIT 内向非子孙的非法迁移（断言 + 返回 false）；
     *   d) 组件派发中的同组件重入派发（DISPATCHING 断言）；
     *   e) 已启动组件的重复启动（断言 + 返回 false）。 */
    CHECK(s_assert_count == 0u);
    s_inj_mask = 0x07u; /* ENTRY 断言对 + INIT 合法下钻 + 叶 INIT 非法迁移 */
    memset(&s_inj_ao, 0, sizeof(s_inj_ao));
    memset(&s_inj, 0, sizeof(s_inj));
    memset(&cfg, 0, sizeof(cfg));
    cfg.name = "inj";
    cfg.queue_buf = s_inj_queue;
    cfg.queue_size = 4u;
    cfg.states = s_cont_table;
    cfg.state_count = C_COUNT;
    cfg.prio = 3u;
    CHECK(mos_ao_init(&s_inj_ao, &cfg));
    mos_priv_ao_accept(&s_inj_ao);
    CHECK(mos_ao_comp_init(&s_inj_ao, &s_inj, s_inj_table, I_COUNT, I_ROOT));
    CHECK(mos_start());
    /* 启动链恰好命中 3 次断言：ENTRY 内重入派发、ENTRY 期迁移、叶 INIT 非法迁移；
     * 断言钩子返回后启动链照常完成，组件落到叶状态且标志清理干净。 */
    CHECK(s_assert_count == 3u);
    CHECK(mos_hsm_state(&s_inj) == I_LEAF);
    CHECK((s_inj.flags & MOS_HSM_F_DISPATCHING) == 0u);
    CHECK((s_inj_ao.hsm.flags & MOS_HSM_F_DISPATCHING) == 0u);
    CHECK(mos_current_hsm() == NULL);
    CHECK(mos_current_ao() == NULL);

    /* 组件正常派发中重入派发自身：断言一次，外层派发不受影响。 */
    s_inj_mask = 0x08u;
    abase = s_assert_count;
    CHECK(mos_post(&s_inj_ao, SIG_TICK, 0u, NULL));
    test_drain();
    CHECK(s_assert_count == abase + 1u);
    CHECK(s_seq[s_seq_len - 1u] == 0x6200u);
    CHECK((s_inj.flags & MOS_HSM_F_DISPATCHING) == 0u);
    CHECK(mos_hsm_state(&s_inj) == I_LEAF);

    /* 已启动组件的重复启动：断言一次并返回 false。 */
    CHECK(!mos_hsm_start(&s_inj_ao, &s_inj));
    CHECK(s_assert_count == abase + 2u);

    /* 断言注入后内核未受损：正常事件仍可按 FIFO 入队并分发到组件，
     * 其它 AO 与调度器也不受影响。 */
    s_inj_mask = 0u;
    CHECK(mos_post(&s_inj_ao, SIG_TICK, 0u, NULL));
    test_drain();
    CHECK(s_seq[s_seq_len - 1u] == 0x6200u);
    CHECK(mos_post(&s_ao, SIG_TICK, 0u, NULL));
    test_drain();
    for(i = 0u; i < MOS_AO_MAX_COMP; i++)
    {
        CHECK(s_seq[s_seq_len - (uint16_t)MOS_AO_MAX_COMP + i] == (uint16_t)(0x4000u | i));
    }
    CHECK(s_assert_count == abase + 2u);
    CHECK(!mos_run_once());
    CHECK(mos_current_ao() == NULL);
    CHECK(mos_current_hsm() == NULL);

    puts("mos_comp_selftest PASS");
    return 0;
}
#endif /* MOS_AO_MAX_COMP */
