/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖 HSM 组件启动、独立迁移、嵌套派发和活动 HSM 上下文；COOP、PREEMPT 共用。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT  *       mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/tests/mos_hsm_comp_selftest.c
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

enum
{
    SIG_MOVE = 1u,
    SIG_STOP,
    SIG_GRIP,
    SIG_RELEASE,
    SIG_HOT,
    SIG_ARRIVED,
    SIG_NEST
};

enum
{
    M_ROOT,
    M_IDLE,
    M_MOVING,
    M_COUNT
};

enum
{
    G_ROOT,
    G_OPEN,
    G_GRIPPED,
    G_COUNT
};

typedef struct
{
    mos_ao_t ao;
    mos_hsm_t motion;
    mos_hsm_t grip;
    uint8_t top_context_ok;
    uint8_t top_after_motion_ok;
    uint8_t top_after_grip_ok;
    uint8_t motion_context_ok;
    uint8_t grip_context_ok;
    uint8_t nested_context_ok;
    uint8_t container_entry_seen;
    uint8_t motion_entry_moving;
    uint8_t motion_exit_moving;
    uint8_t grip_entry_gripped;
    uint8_t grip_exit_gripped;
    uint8_t grip_entry_open;
    uint8_t arrived_seen;
} hand_t;

static hand_t s_hand;
static mos_evt_t s_queue[8];
static uint32_t s_assert_count;

/* 断言钩子：统计断言触发次数，用于验证重复启动等非法操作被断言。 */
void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    ++s_assert_count;
}

/* 校验 mos_current_hsm() 是否为期望的组件 HSM，不符则清除 ok 标志。 */
static void note_hsm(mos_hsm_t *expected, uint8_t *ok)
{
    if(mos_current_hsm() != expected)
    {
        *ok = 0u;
    }
}

/* 运动组件的根状态：INIT 迁移到 IDLE，SIG_HOT 也回到 IDLE。 */
static mos_evt_rc_t m_root(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    if(evt->sig == MOS_SIG_INIT)
    {
        MOS_TRAN(ao, M_IDLE);
    }
    if(evt->sig == SIG_HOT)
    {
        MOS_TRAN(ao, M_IDLE);
    }
    return MOS_EVT_IGNORED;
}

/* 运动组件的 IDLE 状态：验证组件上下文，SIG_MOVE 迁移到 MOVING。 */
static mos_evt_rc_t m_idle(mos_ao_t *ao, const mos_evt_t *evt)
{
    hand_t *h = (hand_t *)ao;

    if(evt->sig == MOS_SIG_ENTRY || evt->sig == SIG_MOVE)
    {
        note_hsm(&h->motion, &h->motion_context_ok);
    }
    if(evt->sig == SIG_MOVE)
    {
        MOS_TRAN(ao, M_MOVING);
    }
    return MOS_EVT_SUPER;
}

/* 运动组件的 MOVING 状态：ENTRY 自投 SIG_ARRIVED，SIG_STOP 回 IDLE，
 * SIG_NEST 时嵌套派发兄弟组件并校验嵌套上下文。 */
static mos_evt_rc_t m_moving(mos_ao_t *ao, const mos_evt_t *evt)
{
    hand_t *h = (hand_t *)ao;

    if(evt->sig == MOS_SIG_ENTRY)
    {
        note_hsm(&h->motion, &h->motion_context_ok);
        ++h->motion_entry_moving;
        (void)mos_post(ao, SIG_ARRIVED, 0u, NULL);
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_EXIT)
    {
        ++h->motion_exit_moving;
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_STOP)
    {
        note_hsm(&h->motion, &h->motion_context_ok);
        MOS_TRAN(ao, M_IDLE);
    }
    if(evt->sig == SIG_NEST)
    {
        mos_evt_t sibling_evt = *evt;

        note_hsm(&h->motion, &h->motion_context_ok);
        sibling_evt.sig = SIG_RELEASE;
        mos_hsm_dispatch(ao, &h->grip, &sibling_evt);
        note_hsm(&h->motion, &h->nested_context_ok);
        MOS_TRAN(ao, M_IDLE);
    }
    return MOS_EVT_SUPER;
}

static const mos_state_t s_motion_table[M_COUNT] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, m_root),
    MOS_STATE(M_ROOT, m_idle),
    MOS_STATE(M_ROOT, m_moving)
};

/* 夹爪组件的根状态：INIT 迁移到 OPEN，SIG_HOT 也回到 OPEN。 */
static mos_evt_rc_t g_root(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    if(evt->sig == MOS_SIG_INIT)
    {
        MOS_TRAN(ao, G_OPEN);
    }
    if(evt->sig == SIG_HOT)
    {
        MOS_TRAN(ao, G_OPEN);
    }
    return MOS_EVT_IGNORED;
}

/* 夹爪组件的 OPEN 状态：SIG_GRIP 仅在运动组件空闲时迁移到 GRIPPED。 */
static mos_evt_rc_t g_open(mos_ao_t *ao, const mos_evt_t *evt)
{
    hand_t *h = (hand_t *)ao;

    if(evt->sig == MOS_SIG_ENTRY || evt->sig == SIG_GRIP)
    {
        note_hsm(&h->grip, &h->grip_context_ok);
    }
    if(evt->sig == MOS_SIG_ENTRY)
    {
        ++h->grip_entry_open;
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_GRIP && mos_hsm_state(&h->motion) == M_IDLE)
    {
        MOS_TRAN(ao, G_GRIPPED);
    }
    return MOS_EVT_SUPER;
}

/* 夹爪组件的 GRIPPED 状态：SIG_RELEASE 迁移回 OPEN。 */
static mos_evt_rc_t g_gripped(mos_ao_t *ao, const mos_evt_t *evt)
{
    hand_t *h = (hand_t *)ao;

    if(evt->sig == MOS_SIG_ENTRY)
    {
        note_hsm(&h->grip, &h->grip_context_ok);
        ++h->grip_entry_gripped;
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_EXIT)
    {
        ++h->grip_exit_gripped;
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_RELEASE)
    {
        note_hsm(&h->grip, &h->grip_context_ok);
        MOS_TRAN(ao, G_OPEN);
    }
    return MOS_EVT_SUPER;
}

static const mos_state_t s_grip_table[G_COUNT] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, g_root),
    MOS_STATE(G_ROOT, g_open),
    MOS_STATE(G_ROOT, g_gripped)
};

/* 容器 AO 的根状态：把每个事件依次转发给运动、夹爪两个组件 HSM，
 * 并在转发前后校验 mos_current_hsm() 上下文正确恢复。 */
static mos_evt_rc_t top_root(mos_ao_t *ao, const mos_evt_t *evt)
{
    hand_t *h = (hand_t *)ao;

    if(mos_current_hsm() != &h->ao.hsm)
    {
        h->top_context_ok = 0u;
    }
    if(evt->sig == MOS_SIG_ENTRY)
    {
        ++h->container_entry_seen;
        return MOS_EVT_OK;
    }
    if(evt->sig == MOS_SIG_EXIT || evt->sig == MOS_SIG_INIT)
    {
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_ARRIVED)
    {
        ++h->arrived_seen;
    }

    mos_hsm_dispatch(ao, &h->motion, evt);
    if(mos_current_hsm() != &h->ao.hsm)
    {
        h->top_after_motion_ok = 0u;
    }
    mos_hsm_dispatch(ao, &h->grip, evt);
    if(mos_current_hsm() != &h->ao.hsm)
    {
        h->top_after_grip_ok = 0u;
    }
    return MOS_EVT_OK;
}

static const mos_state_t s_container_table[1] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, top_root)
};

/* 主测试：覆盖组件 HSM 启动参数校验、双组件独立迁移、事件转发、
 * 嵌套派发时上下文切换，以及 mos_hsm_dispatch 非法参数的防护分支。 */
int main(void)
{
    mos_ao_t unregistered;
    mos_hsm_t uninitialized;
    mos_evt_t evt;
    mos_ao_cfg_t cfg;
    uint32_t asserts_before;

    memset(&s_hand, 0, sizeof(s_hand));
    memset(&unregistered, 0, sizeof(unregistered));
    memset(&uninitialized, 0, sizeof(uninitialized));
    s_hand.top_context_ok = 1u;
    s_hand.top_after_motion_ok = 1u;
    s_hand.top_after_grip_ok = 1u;
    s_hand.motion_context_ok = 1u;
    s_hand.grip_context_ok = 1u;
    s_hand.nested_context_ok = 1u;

    CHECK(mos_init());
    memset(&cfg, 0, sizeof(cfg));
    cfg.name = "hand";
    cfg.queue_buf = s_queue;
    cfg.queue_size = 8u;
    cfg.states = s_container_table;
    cfg.state_count = 1u;
    cfg.prio = 1u;
    CHECK(mos_ao_init(&s_hand.ao, &cfg));
    mos_priv_ao_accept(&s_hand.ao);
    CHECK(mos_hsm_init(&s_hand.motion, s_motion_table, M_COUNT, M_ROOT));
    CHECK(mos_hsm_init(&s_hand.grip, s_grip_table, G_COUNT, G_ROOT));

    CHECK(!mos_hsm_start(&s_hand.ao, NULL));
    CHECK(!mos_hsm_start(&unregistered, &s_hand.motion));
    CHECK(!mos_hsm_start(&s_hand.ao, &uninitialized));

    CHECK(mos_start());
    CHECK(mos_hsm_start(&s_hand.ao, &s_hand.motion));
    CHECK(mos_hsm_start(&s_hand.ao, &s_hand.grip));
    CHECK(mos_current_hsm() == NULL);
    CHECK(s_hand.container_entry_seen == 1u);
    CHECK(mos_current_hsm() == NULL);
    CHECK(mos_hsm_state(&s_hand.motion) == M_IDLE);
    CHECK(mos_hsm_state(&s_hand.grip) == G_OPEN);

    asserts_before = s_assert_count;
    CHECK(!mos_hsm_start(&s_hand.ao, &s_hand.motion));
    CHECK(s_assert_count == asserts_before + 1u);

    CHECK(mos_post(&s_hand.ao, SIG_GRIP, 0u, NULL));
    test_drain();
    CHECK(mos_hsm_state(&s_hand.grip) == G_GRIPPED);
    CHECK(mos_hsm_state(&s_hand.motion) == M_IDLE);

    CHECK(mos_post(&s_hand.ao, SIG_MOVE, 0u, NULL));
    test_drain();
    CHECK(mos_hsm_state(&s_hand.motion) == M_MOVING);
    CHECK(mos_hsm_state(&s_hand.grip) == G_GRIPPED);
    CHECK(s_hand.motion_entry_moving == 1u);
    CHECK(s_hand.arrived_seen == 1u);

    CHECK(mos_post(&s_hand.ao, SIG_RELEASE, 0u, NULL));
    test_drain();
    CHECK(mos_post(&s_hand.ao, SIG_GRIP, 0u, NULL));
    test_drain();
    CHECK(mos_hsm_state(&s_hand.grip) == G_OPEN);

    CHECK(mos_post(&s_hand.ao, SIG_STOP, 0u, NULL));
    test_drain();
    CHECK(mos_hsm_state(&s_hand.motion) == M_IDLE);
    CHECK(mos_post(&s_hand.ao, SIG_GRIP, 0u, NULL));
    test_drain();
    CHECK(mos_hsm_state(&s_hand.grip) == G_GRIPPED);
    CHECK(mos_post(&s_hand.ao, SIG_MOVE, 0u, NULL));
    test_drain();
    CHECK(mos_hsm_state(&s_hand.motion) == M_MOVING);
    CHECK(s_hand.arrived_seen == 2u);

    CHECK(mos_post(&s_hand.ao, SIG_HOT, 0u, NULL));
    test_drain();
    CHECK(mos_hsm_state(&s_hand.motion) == M_IDLE);
    CHECK(mos_hsm_state(&s_hand.grip) == G_OPEN);
    CHECK(s_hand.motion_exit_moving == 2u);
    CHECK(s_hand.grip_exit_gripped == 2u);
    CHECK(s_hand.grip_entry_open == 3u);

    CHECK(mos_post(&s_hand.ao, SIG_GRIP, 0u, NULL));
    test_drain();
    CHECK(mos_post(&s_hand.ao, SIG_MOVE, 0u, NULL));
    test_drain();
    CHECK(mos_post(&s_hand.ao, SIG_NEST, 0u, NULL));
    test_drain();
    CHECK(mos_hsm_state(&s_hand.motion) == M_IDLE);
    CHECK(mos_hsm_state(&s_hand.grip) == G_OPEN);
    CHECK(s_hand.nested_context_ok != 0u);
    CHECK(s_hand.grip_exit_gripped == 3u);

    evt.sig = SIG_STOP;
    evt.src = MOS_AO_INVALID;
    evt.dst = s_hand.ao.prio;
    evt.arg = 0u;
    evt.ptr = NULL;
    mos_hsm_dispatch(&s_hand.ao, &s_hand.ao.hsm, &evt);
    CHECK(mos_current_hsm() == NULL);
    CHECK(s_hand.top_context_ok != 0u);
    CHECK(s_hand.top_after_motion_ok != 0u);
    CHECK(s_hand.top_after_grip_ok != 0u);
    CHECK(s_hand.motion_context_ok != 0u);
    CHECK(s_hand.grip_context_ok != 0u);
    CHECK(mos_current_hsm() == NULL);
    CHECK(mos_ao_state(&s_hand.ao) == 0u);
    CHECK(s_assert_count == asserts_before + 1u);

    /* mos_hsm_dispatch 的防护分支：非法参数与非法 HSM 状态一律静默忽略，不触发断言。 */
    {
        mos_hsm_t broken;

        mos_hsm_dispatch(NULL, &s_hand.motion, &evt);
        mos_hsm_dispatch(&s_hand.ao, NULL, &evt);
        mos_hsm_dispatch(&s_hand.ao, &s_hand.motion, NULL);
        mos_hsm_dispatch(&s_hand.ao, &uninitialized, &evt); /* table 为 NULL */
        CHECK(mos_hsm_init(&uninitialized, s_motion_table, M_COUNT, M_IDLE));
        uninitialized.current = M_COUNT;                  /* current 越界 */
        mos_hsm_dispatch(&s_hand.ao, &uninitialized, &evt);
        uninitialized.current = M_IDLE;                   /* 未启动 */
        mos_hsm_dispatch(&s_hand.ao, &uninitialized, &evt);
        memset(&broken, 0, sizeof(broken));
        CHECK(s_assert_count == asserts_before + 1u);
    }

    puts("mos_hsm_comp_selftest PASS");
    return 0;
}
