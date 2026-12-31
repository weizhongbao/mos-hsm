/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖 HSM 深/浅历史：记录、回迁、回退、stop 清空、bind 时机；COOP、PREEMPT 共用。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests \
 *       -DMOS_ENABLE_HSM_HISTORY=1 -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT \
 *       mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c \
 *       mos/tests/mos_hsm_hist_selftest.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mos.h"
#include "mos_internal.h"
#include "mos_test_util.h"

#define CHECK(c_) do { if(!(c_)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c_); \
    exit(1); \
} } while(0)

#if !MOS_ENABLE_HSM_HISTORY
int main(void)
{
    puts("mos_hsm_hist_selftest PASS (MOS_ENABLE_HSM_HISTORY=0)");
    return 0;
}
#else

enum
{
    SIG_GO_ACTIVE = 1u,
    SIG_TO_RIGHT,
    SIG_TO_RB,
    SIG_TO_IDLE,
    SIG_HIST_DEEP,
    SIG_HIST_SHALLOW
};

enum
{
    S_ROOT,
    S_IDLE,
    S_ACTIVE, /* 复合：LEFT | RIGHT */
    S_LEFT,
    S_RIGHT,  /* 复合：RA | RB */
    S_RA,
    S_RB,
    S_COUNT
};

typedef struct
{
    mos_ao_t ao;
} hist_ao_t;

static hist_ao_t s_ao;
static mos_evt_t s_queue[8];
static uint8_t s_hist[S_COUNT];
static uint32_t s_assert_count;

void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    ++s_assert_count;
}

static mos_evt_rc_t s_root(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    if(evt->sig == MOS_SIG_INIT)
    {
        MOS_TRAN(ao, S_IDLE);
    }
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t s_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == SIG_GO_ACTIVE)
    {
        MOS_TRAN(ao, S_ACTIVE);
    }
    if(evt->sig == SIG_HIST_DEEP)
    {
        MOS_TRAN_HIST(ao, S_ACTIVE);
    }
    if(evt->sig == SIG_HIST_SHALLOW)
    {
        MOS_TRAN_HIST_SHALLOW(ao, S_ACTIVE);
    }
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t s_active(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == MOS_SIG_INIT)
    {
        MOS_TRAN(ao, S_LEFT);
    }
    if(evt->sig == SIG_TO_IDLE)
    {
        MOS_TRAN(ao, S_IDLE);
    }
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t s_left(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == SIG_TO_RIGHT)
    {
        MOS_TRAN(ao, S_RIGHT);
    }
    if(evt->sig == SIG_TO_IDLE)
    {
        MOS_TRAN(ao, S_IDLE);
    }
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t s_right(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == MOS_SIG_INIT)
    {
        MOS_TRAN(ao, S_RA);
    }
    if(evt->sig == SIG_TO_IDLE)
    {
        MOS_TRAN(ao, S_IDLE);
    }
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t s_ra(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == SIG_TO_RB)
    {
        MOS_TRAN(ao, S_RB);
    }
    if(evt->sig == SIG_TO_IDLE)
    {
        MOS_TRAN(ao, S_IDLE);
    }
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t s_rb(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == SIG_TO_IDLE)
    {
        MOS_TRAN(ao, S_IDLE);
    }
    return MOS_EVT_IGNORED;
}

static const mos_state_t s_states[S_COUNT] =
{
    MOS_STATE(MOS_HSM_ROOT_PARENT, s_root),
    MOS_STATE(S_ROOT, s_idle),
    MOS_STATE(S_ROOT, s_active),
    MOS_STATE(S_ACTIVE, s_left),
    MOS_STATE(S_ACTIVE, s_right),
    MOS_STATE(S_RIGHT, s_ra),
    MOS_STATE(S_RIGHT, s_rb)
};

static void post_drain(mos_sig_t sig)
{
    CHECK(mos_post(&s_ao.ao, sig, 0u, NULL));
    test_drain();
}

static void dispatch_to_hsm(mos_hsm_t *hsm, mos_sig_t sig)
{
    mos_evt_t evt;

    memset(&evt, 0, sizeof(evt));
    evt.sig = sig;
    mos_hsm_dispatch(&s_ao.ao, hsm, &evt);
}

int main(void)
{
    mos_ao_cfg_t cfg;
    uint8_t local_hist[S_COUNT];
    uint8_t comp_hist[S_COUNT];
    uint8_t plain_hist[S_COUNT];
    uint8_t prestart_hist[S_COUNT];
    mos_hsm_t orphan;
    mos_hsm_t comp_with_hist;
    mos_hsm_t comp_without_hist;
    mos_hsm_t prestart_comp;
#if MOS_AO_MAX_COMP > 2
    mos_hsm_t extra_comp[MOS_AO_MAX_COMP];
    uint8_t extra_hist[MOS_AO_MAX_COMP][S_COUNT];
    mos_hsm_t full_comp;
    uint8_t comp_count = 0u;
    uint8_t i;
#endif

    memset(&s_ao, 0, sizeof(s_ao));
    memset(s_hist, 0xA5, sizeof(s_hist));
    CHECK(mos_init());

    memset(&cfg, 0, sizeof(cfg));
    cfg.name = "hist";
    cfg.queue_buf = s_queue;
    cfg.queue_size = 8u;
    cfg.states = s_states;
    cfg.state_count = S_COUNT;
    cfg.initial = S_ROOT;
    cfg.prio = 1u;
    /* 非法 hist/hist_len 组合须被 mos_ao_init 拒绝且不破坏注册表。 */
    cfg.hist = s_hist;
    cfg.hist_len = (uint8_t)(S_COUNT - 1u);
    CHECK(!mos_ao_init(&s_ao.ao, &cfg));
    cfg.hist = NULL;
    cfg.hist_len = S_COUNT;
    CHECK(!mos_ao_init(&s_ao.ao, &cfg));
    cfg.hist = s_hist;
    cfg.hist_len = S_COUNT;
    CHECK(mos_ao_init(&s_ao.ao, &cfg));
    /* bind 须把槽清成 NONE。 */
    CHECK(s_hist[S_ACTIVE] == MOS_STATE_NONE);
    CHECK(s_hist[S_RIGHT] == MOS_STATE_NONE);

    /* 已注册未启动时校验长度并支持解绑/重绑；未初始化或长度非法拒绝。 */
    {
        mos_hsm_t uninit_hsm;
        uint8_t oversize_hist[S_COUNT + 2u];
        memset(&uninit_hsm, 0, sizeof(uninit_hsm));
        CHECK(!mos_hsm_hist_bind(&uninit_hsm, local_hist, S_COUNT));
        CHECK(!mos_hsm_hist_bind(&uninit_hsm, NULL, 0u));
        CHECK(!mos_hsm_hist_bind(&s_ao.ao.hsm, NULL, 1u));
        CHECK(!mos_hsm_hist_bind(&s_ao.ao.hsm, s_hist, (uint8_t)(S_COUNT - 1u)));
        CHECK(mos_hsm_hist_bind(&s_ao.ao.hsm, oversize_hist, (uint8_t)sizeof(oversize_hist)));
    }
    CHECK(mos_hsm_hist_bind(&s_ao.ao.hsm, NULL, 0u));
    CHECK(s_ao.ao.hsm.hist == NULL);
    CHECK(MOS_HSM_HIST_BIND_ARR(&s_ao.ao.hsm, s_hist));
    CHECK(s_ao.ao.hsm.hist == s_hist);

    memset(&prestart_comp, 0, sizeof(prestart_comp));
    memset(prestart_hist, 0xA5, sizeof(prestart_hist));
    /* 历史长度不足时组件注册失败且不得占用 ao->comps[] 槽位。 */
    CHECK(!mos_ao_comp_init_hist(&s_ao.ao, &prestart_comp, s_states,
                                 S_COUNT, S_ROOT, prestart_hist,
                                 (uint8_t)(S_COUNT - 1u)));
    CHECK(mos_ao_comp_count(&s_ao.ao) == 0u);
    CHECK(!mos_ao_comp_init_hist(&s_ao.ao, &prestart_comp, s_states,
                                 S_COUNT, S_ROOT, NULL, 1u));
    CHECK(mos_ao_comp_count(&s_ao.ao) == 0u);
    CHECK(mos_ao_comp_init_hist(&s_ao.ao, &prestart_comp, s_states,
                                S_COUNT, S_ROOT, prestart_hist, S_COUNT));
    CHECK(prestart_comp.hist == prestart_hist);
    CHECK(mos_hsm_state(&prestart_comp) == MOS_STATE_NONE);
#if MOS_AO_MAX_COMP > 2
    ++comp_count;
#endif

    CHECK(mos_start());
    CHECK(mos_ao_state(&s_ao.ao) == S_IDLE);
    CHECK(mos_hsm_state(&prestart_comp) == S_IDLE);
    CHECK(!mos_hsm_hist_bind(&s_ao.ao.hsm, local_hist, S_COUNT));

    CHECK(!mos_ao_comp_init_hist(NULL, &comp_with_hist, s_states, S_COUNT,
                                 S_ROOT, comp_hist, S_COUNT));
    CHECK(!mos_ao_comp_init_hist(&s_ao.ao, NULL, s_states, S_COUNT,
                                 S_ROOT, comp_hist, S_COUNT));
    CHECK(!mos_ao_comp_init_hist(&s_ao.ao, &s_ao.ao.hsm, s_states, S_COUNT,
                                 S_ROOT, comp_hist, S_COUNT));

    memset(&comp_with_hist, 0, sizeof(comp_with_hist));
    memset(comp_hist, 0xA5, sizeof(comp_hist));
    CHECK(mos_ao_comp_init_hist(&s_ao.ao, &comp_with_hist, s_states,
                                S_COUNT, S_ROOT, comp_hist, S_COUNT));
    CHECK(comp_with_hist.hist == comp_hist);
    CHECK(comp_hist[S_ACTIVE] == MOS_STATE_NONE);
    CHECK(mos_hsm_state(&comp_with_hist) == S_IDLE);
#if MOS_AO_MAX_COMP > 2
    ++comp_count;
#endif
    dispatch_to_hsm(&comp_with_hist, SIG_GO_ACTIVE);
    CHECK(mos_hsm_state(&comp_with_hist) == S_LEFT);
    dispatch_to_hsm(&comp_with_hist, SIG_TO_RIGHT);
    CHECK(mos_hsm_state(&comp_with_hist) == S_RA);
    dispatch_to_hsm(&comp_with_hist, SIG_TO_RB);
    CHECK(mos_hsm_state(&comp_with_hist) == S_RB);
    dispatch_to_hsm(&comp_with_hist, SIG_TO_IDLE);
    CHECK(mos_hsm_state(&comp_with_hist) == S_IDLE);
    CHECK(mos_hsm_hist_get(&comp_with_hist, S_ACTIVE) == S_RB);
    CHECK(mos_hsm_transition_hist_to(&s_ao.ao, &comp_with_hist,
                                     S_ACTIVE, true));
    CHECK(mos_hsm_state(&comp_with_hist) == S_RB);
    CHECK(!mos_ao_comp_init_hist(&s_ao.ao, &comp_with_hist, s_states,
                                 S_COUNT, S_ROOT, comp_hist, S_COUNT));

    memset(&comp_without_hist, 0, sizeof(comp_without_hist));
    memset(plain_hist, 0x5A, sizeof(plain_hist));
    CHECK(mos_ao_comp_init(&s_ao.ao, &comp_without_hist, s_states,
                           S_COUNT, S_ROOT));
    CHECK(mos_hsm_state(&comp_without_hist) == S_IDLE);
#if MOS_AO_MAX_COMP > 2
    ++comp_count;
#endif
    CHECK(!mos_hsm_hist_bind(&comp_without_hist, plain_hist, S_COUNT));
    CHECK(mos_hsm_hist_get(&comp_without_hist, S_ACTIVE) == MOS_STATE_NONE);

    {
        mos_hsm_t invalid_comp;

        memset(&invalid_comp, 0, sizeof(invalid_comp));
        CHECK(!mos_ao_comp_init_hist(&s_ao.ao, &invalid_comp, NULL, 0u,
                                     0u, comp_hist, S_COUNT));
    }

#if MOS_AO_MAX_COMP > 2
    for(i = comp_count; i < MOS_AO_MAX_COMP; ++i)
    {
        memset(&extra_comp[i], 0, sizeof(extra_comp[i]));
        memset(extra_hist[i], 0xA5, sizeof(extra_hist[i]));
        CHECK(mos_ao_comp_init_hist(&s_ao.ao, &extra_comp[i], s_states,
                                    S_COUNT, S_ROOT, extra_hist[i], S_COUNT));
    }
    memset(&full_comp, 0, sizeof(full_comp));
    CHECK(!mos_ao_comp_init_hist(&s_ao.ao, &full_comp, s_states,
                                 S_COUNT, S_ROOT, comp_hist, S_COUNT));
#endif

    post_drain(SIG_GO_ACTIVE);
    CHECK(mos_ao_state(&s_ao.ao) == S_LEFT);
    post_drain(SIG_TO_RIGHT);
    CHECK(mos_ao_state(&s_ao.ao) == S_RA);
    post_drain(SIG_TO_RB);
    CHECK(mos_ao_state(&s_ao.ao) == S_RB);

    post_drain(SIG_TO_IDLE);
    CHECK(mos_ao_state(&s_ao.ao) == S_IDLE);
    CHECK(mos_hsm_hist_get(&s_ao.ao.hsm, S_ACTIVE) == S_RB);
    CHECK(mos_hsm_hist_get(&s_ao.ao.hsm, S_RIGHT) == S_RB);
    CHECK(mos_hsm_hist_get(&s_ao.ao.hsm, S_IDLE) == MOS_STATE_NONE);

    /* 深历史：直接回到上次叶子 RB。 */
    post_drain(SIG_HIST_DEEP);
    CHECK(mos_ao_state(&s_ao.ao) == S_RB);

    post_drain(SIG_TO_IDLE);
    /* 浅历史：回到 ACTIVE 下曾活动的直接子态 RIGHT，再经 INIT 落到 RA。 */
    post_drain(SIG_HIST_SHALLOW);
    CHECK(mos_ao_state(&s_ao.ao) == S_RA);

    /* 无历史记录时：深历史回退到 initial（若在复合态下）或首个子态。
     * 须先回到 IDLE 再 clear：EXIT 路径会再次写入 hist。 */
    post_drain(SIG_TO_IDLE);
    mos_hsm_hist_clear(&s_ao.ao.hsm);
    CHECK(mos_hsm_hist_get(&s_ao.ao.hsm, S_ACTIVE) == MOS_STATE_NONE);
    post_drain(SIG_HIST_DEEP);
    /* initial=S_ROOT 不在 ACTIVE 下；回退为表中 ACTIVE 的第一个直接子态 LEFT。 */
    CHECK(mos_ao_state(&s_ao.ao) == S_LEFT);

    /* stop 清空历史：先离开 ACTIVE 以写入 hist，再 stop。 */
    post_drain(SIG_TO_RIGHT);
    post_drain(SIG_TO_RB);
    post_drain(SIG_TO_IDLE);
    CHECK(mos_hsm_hist_get(&s_ao.ao.hsm, S_ACTIVE) == S_RB);
    CHECK(mos_ao_stop(&s_ao.ao));
    CHECK(mos_ao_state(&s_ao.ao) == MOS_STATE_NONE);
    CHECK(mos_hsm_hist_get(&s_ao.ao.hsm, S_ACTIVE) == MOS_STATE_NONE);

    /* 组件式：独立 HSM bind + transition_hist_to。 */
    memset(&orphan, 0, sizeof(orphan));
    memset(local_hist, 0x5A, sizeof(local_hist));
    CHECK(mos_hsm_init(&orphan, s_states, S_COUNT, S_ROOT));
    CHECK(mos_hsm_hist_bind(&orphan, local_hist, S_COUNT));
    CHECK(local_hist[0] == MOS_STATE_NONE);
    CHECK(mos_ao_start(&s_ao.ao));
    CHECK(mos_hsm_start(&s_ao.ao, &orphan));
    CHECK(mos_hsm_state(&orphan) == S_IDLE);
    {
        mos_evt_t evt;
        memset(&evt, 0, sizeof(evt));
        evt.sig = SIG_GO_ACTIVE;
        mos_hsm_dispatch(&s_ao.ao, &orphan, &evt);
        CHECK(mos_hsm_state(&orphan) == S_LEFT);
        evt.sig = SIG_TO_RIGHT;
        mos_hsm_dispatch(&s_ao.ao, &orphan, &evt);
        evt.sig = SIG_TO_RB;
        mos_hsm_dispatch(&s_ao.ao, &orphan, &evt);
        CHECK(mos_hsm_state(&orphan) == S_RB);
        evt.sig = SIG_TO_IDLE;
        mos_hsm_dispatch(&s_ao.ao, &orphan, &evt);
        CHECK(mos_hsm_hist_get(&orphan, S_ACTIVE) == S_RB);
        CHECK(mos_hsm_transition_hist_to(&s_ao.ao, &orphan, S_ACTIVE, true));
        CHECK(mos_hsm_state(&orphan) == S_RB);
    }

    /* 非法：对叶态做历史迁移。 */
    CHECK(!mos_hsm_transition_hist_to(&s_ao.ao, &orphan, S_IDLE, true));
    CHECK(!mos_hsm_transition_hist(NULL, S_ACTIVE, true));
    CHECK(mos_hsm_hist_get(NULL, S_ACTIVE) == MOS_STATE_NONE);

    /* 显式 MOS_STATE_F_COMPOSITE 双向校验与 O(1) 提示位（含 stop/restart 保留）。 */
    {
        static const mos_state_t hint_states[S_COUNT] = {
            MOS_STATE_EX(MOS_HSM_ROOT_PARENT, MOS_STATE_F_COMPOSITE, s_root),
            MOS_STATE(S_ROOT, s_idle),
            MOS_STATE_EX(S_ROOT, MOS_STATE_F_COMPOSITE, s_active),
            MOS_STATE(S_ACTIVE, s_left),
            MOS_STATE_EX(S_ACTIVE, MOS_STATE_F_COMPOSITE, s_right),
            MOS_STATE(S_RIGHT, s_ra),
            MOS_STATE(S_RIGHT, s_rb)
        };
        static const mos_state_t missing_comp[S_COUNT] = {
            MOS_STATE_EX(MOS_HSM_ROOT_PARENT, MOS_STATE_F_COMPOSITE, s_root),
            MOS_STATE(S_ROOT, s_idle),
            MOS_STATE_EX(S_ROOT, MOS_STATE_F_COMPOSITE, s_active),
            MOS_STATE(S_ACTIVE, s_left),
            MOS_STATE(S_ACTIVE, s_right), /* 漏标复合态 */
            MOS_STATE(S_RIGHT, s_ra),
            MOS_STATE(S_RIGHT, s_rb)
        };
        static const mos_state_t leaf_marked[2] = {
            MOS_STATE_EX(MOS_HSM_ROOT_PARENT, MOS_STATE_F_COMPOSITE, s_root),
            MOS_STATE_EX(0u, MOS_STATE_F_COMPOSITE, s_idle)
        };
        static const mos_state_t bad_flag[1] = {
            MOS_STATE_EX(MOS_HSM_ROOT_PARENT, 0x80u, s_root)
        };
        static const mos_state_t bad_reserved[1] = {
            { MOS_HSM_ROOT_PARENT, 0u, 1u, s_root }
        };
        mos_hsm_t hinted;
        uint8_t hinted_hist[S_COUNT];

        CHECK(!mos_hsm_init(&hinted, missing_comp, S_COUNT, S_ROOT));
        CHECK(!mos_hsm_init(&hinted, leaf_marked, 2u, 0u));
        CHECK(!mos_hsm_init(&hinted, bad_flag, 1u, 0u));
        CHECK(!mos_hsm_init(&hinted, bad_reserved, 1u, 0u));

        CHECK(mos_hsm_init(&hinted, hint_states, S_COUNT, S_ROOT));
        CHECK((hinted.flags & MOS_HSM_F_COMPOSITE_HINT) != 0u);
        CHECK(MOS_HSM_HIST_BIND_ARR(&hinted, hinted_hist));
        CHECK(mos_hsm_start(&s_ao.ao, &hinted));
        dispatch_to_hsm(&hinted, SIG_GO_ACTIVE);
        dispatch_to_hsm(&hinted, SIG_TO_RIGHT);
        dispatch_to_hsm(&hinted, SIG_TO_RB);
        dispatch_to_hsm(&hinted, SIG_TO_IDLE);
        CHECK(mos_hsm_hist_get(&hinted, S_ACTIVE) == S_RB);
        CHECK(mos_hsm_hist_get(&hinted, S_IDLE) == MOS_STATE_NONE);
        CHECK(mos_hsm_transition_hist_to(&s_ao.ao, &hinted, S_ACTIVE, true));
        CHECK(mos_hsm_state(&hinted) == S_RB);
        CHECK(mos_hsm_stop(&s_ao.ao, &hinted));
        CHECK(mos_hsm_state(&hinted) == MOS_STATE_NONE);
        CHECK(hinted.hist == hinted_hist);
        CHECK(mos_hsm_hist_get(&hinted, S_ACTIVE) == MOS_STATE_NONE);
        CHECK((hinted.flags & MOS_HSM_F_COMPOSITE_HINT) != 0u);
        CHECK(!mos_hsm_stop(&s_ao.ao, &hinted));
        CHECK(mos_hsm_start(&s_ao.ao, &hinted));
        CHECK(mos_hsm_state(&hinted) == S_IDLE);
    }

    puts("mos_hsm_hist_selftest PASS");
    return 0;
}
#endif /* MOS_ENABLE_HSM_HISTORY */
