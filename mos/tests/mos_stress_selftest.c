/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 随机压力测试：确定性 xorshift32 种子 1..STRESS_SEEDS，每个种子执行 STRESS_OPS 次随机操作，
 * 用独立的事件模型核对内核行为；COOP、PREEMPT 共用。构建：
 *   gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT \
 *       内核四个 .c mos/tests/mos_stress_selftest.c
 * 变体：-DMOS_PORT_MSB32_SOFT。定时器到期遇满队直接丢弃，允许定时器掉事件但必须计入 timer_drop_count。
 *
 * 校验的不变量（失败时打印 种子/操作序号/原因 并以非零退出）：
 *   1 恰好一次：被接受的事件恰好分发一次（经 defer/recall 的多一次），取消成功/被拒绝的零次，
 *     publish 失败零份、成功时每个订阅者恰好一份；notify_isr_once 合并（返回 true 但未入队）单独建模。
 *   2 FIFO：除 AO3 外，task/isr/handler 类事件按 id 递增分发。
 *   3 优先级：COOP 分发时没有更高优先级 AO 有排队事件；PREEMPT 有则必须被锁 ceiling 或外层帧阈值挡住。
 *   4 PREEMPT 静止：控制权回到顶层且无锁无 ISR 嵌套时没有任何 AO 有排队事件。
 *   5 RTC：AO 活动期间不会再次被分发；handler 内 mos_current_ao() 正确；
 *     组件级派发的 trace（目标非主 HSM）由钩子忽略——模型只核对 AO 级事件帧。
 *   6 定时器：分发不早于 装载时刻+延时（模型时间）。
 *   7 定时器满队直接丢弃：定时器事件分发 ≤ 1 次，且 分发数 + timer_drop_count == 装载数 - 取消成功数。
 *   8 就绪位恒等式：每次操作结束（下一次分发之前）对每个已注册 AO 核对
 *     “主 HSM 已启动且队列非空 ⇔ mos_priv_ready_set 对应位置位”。
 * “有排队事件”用 mos_ao_peek_front() 观察真实队列（只有仍装载的定时器可取消，
 * 已到期入队的事件保留在队列中），这样不必在模型里复刻到期入队与满队丢弃时机。
 */
#include "mos.h"
#include "mos_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef STRESS_SEEDS
#define STRESS_SEEDS 200u
#endif
#ifndef STRESS_FIRST
#define STRESS_FIRST 1u
#endif
#ifndef STRESS_OPS
#define STRESS_OPS 2000u
#endif

#if MOS_MAX_AO < 6u
#error "stress test needs MOS_MAX_AO >= 6"
#endif

#define N_AO       6u
#define MAX_EV     30000u
#define DQ_CAP     3u
#define HANDLER_BUDGET 500u

enum { SIG_EV = 1, SIG_TOG, SIG_DEF, SIG_NOTE };
enum { ST_ROOT = 0, ST_A, ST_B, ST_COUNT };
enum { K_TASK = 1, K_ISR, K_TIMER, K_PUB, K_HANDLER };

/* 事件模型：每个注入的事件一条记录，id 即数组下标，同时放进事件的 arg。 */
typedef struct {
    uint8_t  kind;           /* K_* */
    uint8_t  dst;            /* 目标 AO（publish 时无意义） */
    uint8_t  accepted;       /* 投递/装载被接受 */
    uint8_t  cancelled;      /* mos_time_cancel 返回过 true */
    uint8_t  recalled;       /* 经 AO3 defer 后被 recall 的次数 */
    uint8_t  disp[N_AO + 1u];/* 按目标 AO 的分发次数 */
    uint8_t  sub_mask;       /* publish：发布时的订阅者位图（bit p-1） */
    uint32_t due;            /* 定时器：模型到期时刻 */
    mos_timer_id_t handle;   /* 定时器句柄 */
} ev_t;

static ev_t g_ev[MAX_EV];
static uint32_t g_next_id;
static uint32_t g_seed;
static uint32_t g_op;
static uint32_t g_rng;
static uint32_t g_model_now;
static uint32_t g_handler_budget;
static uint8_t  g_subs[2];            /* 模型订阅表：topic -> AO 位图 */
static uint8_t  g_pending_note[N_AO + 1u];
static uint32_t g_last_fifo[N_AO + 1u];
static uint8_t  g_active[N_AO + 1u];
static uint8_t  g_frame_prio[N_AO + 2u];
static uint8_t  g_frame_pthre[N_AO + 2u];
static uint8_t  g_frame_depth;
static uint8_t  g_isr_depth;
static uint8_t  g_isr_exiting;        /* 正在执行最外层 isr_exit：此时允许激活 */
static uint8_t  g_in_run_once;
static uint8_t  g_lock_ceil;
static uint8_t  g_lock_prev[3];
static uint8_t  g_lock_depth;
static uint32_t g_dispatch_total;
static uint32_t g_dq_ids[DQ_CAP];
static uint8_t  g_dq_head;
static uint8_t  g_dq_cnt;
static uint32_t g_timer_handles[MAX_EV];
static uint32_t g_timer_handle_cnt;
static uint64_t g_events_checked;
static mos_defer_t g_dq;
static mos_evt_t g_dq_buf[DQ_CAP];
static mos_hsm_t g_comp;

typedef struct { mos_ao_t ao; } ctx_t;
static ctx_t g_ctx[N_AO + 1u];
static mos_evt_t g_queues[N_AO + 1u][4];

static void fail(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
#include <stdarg.h>
/* 打印 种子/操作序号/失败原因 并以非零退出，标记一次不变量违例。 */
static void fail(const char *fmt, ...)
{
    va_list ap;

    fprintf(stderr, "STRESS FAIL seed=%u op=%u: ", (unsigned)g_seed, (unsigned)g_op);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

/* xorshift32 伪随机数发生器，由种子驱动，保证压力序列可复现。 */
static uint32_t rnd(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

/* 取一个 [0, n) 的伪随机数（除 7 降低低位相关性）。 */
static uint32_t rnd_n(uint32_t n)
{
    return rnd() / 7u % n;
}

/* 新建一条事件模型记录，返回 id。 */
static uint32_t ev_new(uint8_t kind, uint8_t dst)
{
    uint32_t id = g_next_id++;

    if(id >= MAX_EV)
    {
        fail("event model overflow");
    }
    memset(&g_ev[id], 0, sizeof(g_ev[id]));
    g_ev[id].kind = kind;
    g_ev[id].dst = dst;
    return id;
}

/* AO p 的队列里是否有（未取消）事件：按优先级降序枚举，prio p 对应下标 N_AO - p。 */
static bool has_live(uint8_t p)
{
    mos_evt_t e;

    return mos_ao_peek_front((uint8_t)(N_AO - p), &e);
}

#if MOS_KERNEL == MOS_KERNEL_PREEMPT
/* 计算当前阻塞上限：调度锁上限与调用栈帧上各 AO 抢占阈值的最大值。 */
static uint8_t blocked_ceiling(void)
{
    uint8_t c = g_lock_ceil;
    uint8_t i;

    for(i = 0u; i < g_frame_depth; i++)
    {
        if(g_frame_pthre[i] > c)
        {
            c = g_frame_pthre[i];
        }
    }
    return c;
}
#endif

/* ---- 钩子：模型核对都在这里 ---- */

/* 断言钩子：压力测试中任何 MOS_ASSERT 都视为失败。 */
void mos_on_assert(const char *expr, const char *file, int line)
{
    fail("unexpected MOS_ASSERT %s at %s:%d", expr, file, line);
}

/* 分发追踪钩子：模型核对核心——按事件 id 记录分发次数，并校验
 * dst 匹配、RTC 不重叠、FIFO 递增、定时器不早到、publish 只到订阅者、
 * 优先级约束以及 COOP/PREEMPT 的激活时机约束，最后压入调用栈帧。 */
void mos_trace_dispatch(const mos_ao_t *ao, const mos_evt_t *evt)
{
    uint32_t id = evt->arg;
    uint8_t p = ao->prio;
    ev_t *e;
    uint8_t q;

    /* 组件级派发（目标非容器主 HSM）是内核 trace 的可观察量；本模型核对的是
     * AO 级事件帧——容器派发已对同一事件记录过一次，这里直接忽略重复观测。 */
    if(mos_current_hsm() != &ao->hsm)
    {
        return;
    }
    if(id >= g_next_id)
    {
        fail("dispatch of unknown id %u", (unsigned)id);
    }
    e = &g_ev[id];
    g_dispatch_total++;
#ifdef STRESS_TRACE
    if(id == STRESS_TRACE) { fprintf(stderr, "[op %u] dispatch id %u ao %u sig %u\n", (unsigned)g_op, (unsigned)id, p, evt->sig); }
#endif
    if(evt->dst != p)
    {
        fail("evt dst %u != ao prio %u (id %u)", evt->dst, p, (unsigned)id);
    }
    if(g_active[p] != 0u)
    {
        fail("RTC violated: ao %u dispatched while active (id %u)", p, (unsigned)id);
    }
    g_active[p] = 1u;
    if(g_frame_depth >= N_AO)
    {
        fail("frame stack overflow");
    }
    e->disp[p]++;

    /* 2 FIFO */
    if(p != 3u && (e->kind == K_TASK || e->kind == K_ISR || e->kind == K_HANDLER))
    {
        if(g_last_fifo[p] != 0u && id <= g_last_fifo[p] - 1u)
        {
            fail("FIFO violated at ao %u: id %u after %u", p, (unsigned)id, (unsigned)(g_last_fifo[p] - 1u));
        }
        g_last_fifo[p] = id + 1u;
    }
    /* 6 timer due */
    if(e->kind == K_TIMER && g_model_now < e->due)
    {
        fail("timer id %u dispatched early: now=%u due=%u", (unsigned)id, (unsigned)g_model_now, (unsigned)e->due);
    }
    if(e->kind == K_PUB && (e->sub_mask & (1u << (p - 1u))) == 0u)
    {
        fail("publish copy id %u delivered to non-subscriber %u", (unsigned)id, p);
    }
    if(evt->sig == SIG_NOTE)
    {
        if(g_pending_note[p] == 0u)
        {
            fail("NOTE dispatched with no pending note at ao %u", p);
        }
        g_pending_note[p]--;
    }

    /* 3 priority */
    for(q = (uint8_t)(p + 1u); q <= N_AO; q++)
    {
        if(!has_live(q))
        {
            continue;
        }
#if MOS_KERNEL == MOS_KERNEL_COOP
        fail("COOP priority: ao %u has pending events while ao %u dispatched (id %u)", q, p, (unsigned)id);
#else
        if(q > blocked_ceiling())
        {
            fail("PREEMPT priority: ao %u pending, not blocked (ceil=%u) while ao %u dispatched (id %u)",
                 q, blocked_ceiling(), p, (unsigned)id);
        }
#endif
    }
#if MOS_KERNEL == MOS_KERNEL_COOP
    if(g_in_run_once == 0u || g_frame_depth != 0u)
    {
        fail("COOP dispatch outside run_once or nested");
    }
#else
    if(g_isr_depth != 0u && g_isr_exiting == 0u)
    {
        fail("PREEMPT dispatch before outermost isr_exit (id %u)", (unsigned)id);
    }
#endif
    g_frame_prio[g_frame_depth] = p;
    g_frame_pthre[g_frame_depth] = ao->pthre;
    g_frame_depth++;
}

/* 进度钩子：每次分发返回后调用，校验栈帧匹配并弹帧、解除 AO 活动标志。 */
void mos_progress_hook(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)evt;
    if(g_frame_depth == 0u || g_frame_prio[g_frame_depth - 1u] != ao->prio || g_active[ao->prio] == 0u)
    {
        fail("progress hook frame mismatch for ao %u", ao->prio);
    }
    g_frame_depth--;
    g_active[ao->prio] = 0u;
}

/* ---- handler ---- */

static void do_post(uint8_t kind, uint8_t isr, uint8_t dst, uint8_t sig);

/* 装载一个延时事件（0..20ms），记录模型到期时刻与句柄。 */
static void do_arm(uint8_t dst, uint8_t sig)
{
    uint32_t id = ev_new(K_TIMER, dst);
    uint32_t delay = rnd_n(21u);

    g_ev[id].due = g_model_now + delay;
    g_ev[id].handle = mos_post_later(&g_ctx[dst].ao, delay, sig, id, NULL);
    g_ev[id].accepted = (g_ev[id].handle != 0u) ? 1u : 0u;
    g_timer_handles[g_timer_handle_cnt++] = id;
#ifdef STRESS_TRACE
    if(id == STRESS_TRACE) { fprintf(stderr, "[op %u] arm id %u dst %u sig %u delay %u handle %u\n", (unsigned)g_op, (unsigned)id, dst, sig, (unsigned)delay, (unsigned)g_ev[id].handle); }
#endif
}

/* handler 内随机投递 0..2 个事件，受全局预算限制。 */
static void spawn(void)
{
    uint32_t n = rnd_n(3u);
    uint32_t i;

    for(i = 0u; i < n && g_handler_budget != 0u && g_next_id + 8u < MAX_EV; i++)
    {
        uint8_t dst = (uint8_t)(1u + rnd_n(N_AO));
        uint8_t sig = (uint8_t)(1u + rnd_n(3u));
        uint32_t r = rnd_n(10u);

        g_handler_budget--;
        if(r < 7u)
        {
            do_post(K_HANDLER, 0u, dst, sig);
        }
        else if(r < 9u)
        {
            do_arm(dst, sig);
        }
        else
        {
            uint32_t id = ev_new(K_PUB, 0u);
            uint8_t topic = (uint8_t)rnd_n(2u);

            g_ev[id].sub_mask = g_subs[topic];
            g_ev[id].accepted = mos_publish(topic, sig, id, NULL) ? 1u : 0u;
        }
    }
}

/* AO 叶状态的公共处理：AO3 叶 B 进入时回收全部 defer 事件，
 * 叶 A 把 SIG_DEF 事件存入 defer 队列；校验 mos_current_ao()，
 * 随机派生新事件，SIG_TOG 在两叶间迁移。 */
static mos_evt_rc_t on_evt(mos_ao_t *ao, const mos_evt_t *evt, bool is_a)
{
    if(evt->sig >= MOS_SIG_CANCELLED)
    {
        if(evt->sig == MOS_SIG_ENTRY && !is_a && ao->prio == 3u)
        {
            /* 进入叶 B 时回收全部 defer 事件；回收的事件头插，立刻在叶 B 下被处理。 */
            while(g_dq_cnt != 0u && mos_recall(ao, &g_dq))
            {
                g_ev[g_dq_ids[g_dq_head]].recalled++;
                if(++g_dq_head == DQ_CAP)
                {
                    g_dq_head = 0u;
                }
                g_dq_cnt--;
            }
        }
        return MOS_EVT_OK;
    }
    if(mos_current_ao() != ao)
    {
        fail("mos_current_ao() mismatch in handler");
    }
    if(ao->prio == 3u && is_a && evt->sig == SIG_DEF)
    {
        if(mos_defer(ao, &g_dq, evt))
        {
            uint8_t slot = (uint8_t)(g_dq_head + g_dq_cnt);

            if(slot >= DQ_CAP)
            {
                slot = (uint8_t)(slot - DQ_CAP);
            }
            g_dq_ids[slot] = evt->arg;
            g_dq_cnt++;
            return MOS_EVT_OK;
        }
    }
    spawn();
    if(evt->sig == SIG_TOG)
    {
        MOS_TRAN(ao, is_a ? ST_B : ST_A);
    }
    return (ao->prio == N_AO) ? MOS_EVT_SUPER : MOS_EVT_OK;
}

/* 叶 A 状态：转调 on_evt 公共处理（is_a=true）。 */
static mos_evt_rc_t leaf_a(mos_ao_t *ao, const mos_evt_t *evt)
{
    return on_evt(ao, evt, true);
}

/* 叶 B 状态：转调 on_evt 公共处理（is_a=false）。 */
static mos_evt_rc_t leaf_b(mos_ao_t *ao, const mos_evt_t *evt)
{
    return on_evt(ao, evt, false);
}

/* 根状态：AO6 在这里把未被叶处理完的事件转发给正交组件。 */
static mos_evt_rc_t root_h(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(ao->prio == N_AO && evt->sig < MOS_SIG_CANCELLED)
    {
        mos_hsm_dispatch(ao, &g_comp, evt);
        if(mos_current_hsm() != &ao->hsm)
        {
            fail("current hsm not restored after component dispatch");
        }
    }
    return MOS_EVT_OK;
}

/* 正交组件的叶状态：校验 mos_current_hsm() 指向组件 HSM，
 * arg 为奇数时在组件内部两状态间迁移。 */
static mos_evt_rc_t comp_leaf(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig < MOS_SIG_CANCELLED)
    {
        if(mos_current_hsm() != &g_comp)
        {
            fail("current hsm is not the component inside component handler");
        }
        if((evt->arg & 1u) != 0u)
        {
            MOS_TRAN(ao, (mos_hsm_state(&g_comp) == ST_A) ? ST_B : ST_A);
        }
    }
    return MOS_EVT_OK;
}

/* 正交组件的根状态：忽略所有事件，仅作为组件状态表根。 */
static mos_evt_rc_t comp_root(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

static const mos_state_t g_states[ST_COUNT] = {
    [ST_ROOT] = MOS_STATE(MOS_HSM_ROOT_PARENT, root_h),
    [ST_A] = MOS_STATE(ST_ROOT, leaf_a),
    [ST_B] = MOS_STATE(ST_ROOT, leaf_b)
};

static const mos_state_t g_comp_states[ST_COUNT] = {
    [ST_ROOT] = MOS_STATE(MOS_HSM_ROOT_PARENT, comp_root),
    [ST_A] = MOS_STATE(ST_ROOT, comp_leaf),
    [ST_B] = MOS_STATE(ST_ROOT, comp_leaf)
};

/* ---- 顶层操作 ---- */

/* 8 就绪位恒等式：遍历 AO 注册表，核对每个已注册 AO 的就绪位与
 * “已启动且队列非空”一致。必须在分发前的静止点调用（见 one_op 末尾）。 */
static void check_ready_invariant(void)
{
    uint8_t p;

    for(p = 1u; p <= MOS_MAX_AO; p++)
    {
        const mos_ao_t *ao = mos_priv_aos[p];
        bool want;
        bool got;

        if(ao == NULL)
        {
            continue;
        }
        want = ((ao->hsm.flags & MOS_HSM_F_STARTED) != 0u) &&
               (ao->queue.count != 0u);
        got = (mos_priv_ready_set & ((uint32_t)1u << (p - 1u))) != 0u;
        if(want != got)
        {
            fail("ready-bit invariant broken at ao %u: started=%u count=%u ready=%u",
                 (unsigned)p, (unsigned)((ao->hsm.flags & MOS_HSM_F_STARTED) != 0u),
                 (unsigned)ao->queue.count, (unsigned)got);
        }
    }
}

/* 4 PREEMPT 静止：顶层、无锁、无 ISR 嵌套时不得残留可运行事件。 */
static void check_quiescent(void)
{
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    uint8_t p;

    if(g_lock_depth != 0u || g_isr_depth != 0u || g_frame_depth != 0u)
    {
        return;
    }
    for(p = 1u; p <= N_AO; p++)
    {
        if(has_live(p))
        {
            fail("PREEMPT not quiescent: ao %u still has pending events at top level", p);
        }
    }
#endif
}

/* 投递一个事件并建模型记录：isr 非 0 走 post_isr，否则走 post。 */
static void do_post(uint8_t kind, uint8_t isr, uint8_t dst, uint8_t sig)
{
    uint32_t id = ev_new(kind, dst);
    bool ok;

    if(isr == 0u)
    {
        ok = mos_post(&g_ctx[dst].ao, sig, id, NULL);
    }
    else
    {
        ok = mos_post_isr(&g_ctx[dst].ao, sig, id, NULL);
    }
    g_ev[id].accepted = ok ? 1u : 0u;
}

/* 执行一次 notify_isr_once：同信号已有挂起时验证其返回 true 合并
 * （不入队、模型标记未接受），否则按返回值记录接受。 */
static void do_notify(uint8_t dst)
{
    bool coalesce = (g_pending_note[dst] != 0u);
    uint32_t id;
    bool ok;

    id = ev_new(K_ISR, dst);
    ok = mos_notify_isr_once(&g_ctx[dst].ao, SIG_NOTE, id, NULL);
    if(coalesce)
    {
        if(!ok)
        {
            fail("notify_isr_once must coalesce (return true) when a note is pending at ao %u", dst);
        }
        g_ev[id].accepted = 0u;
    }
    else if(ok)
    {
        g_ev[id].accepted = 1u;
        g_pending_note[dst]++;
    }
}

/* 推进模型时间并驱动内核 tick，触发定时器到期投递。 */
static void do_tick(uint32_t n)
{
    g_model_now += n;
    mos_tick_advance(n);
#ifdef STRESS_TRACE
    if(g_op > 0u) { fprintf(stderr, "[op %u] tick %u now %u active_timers %u live4 %d\n", (unsigned)g_op, (unsigned)n, (unsigned)g_model_now, mos_timer_active_count(), (int)has_live(4u)); }
#endif
}

/* 进入一层模拟 ISR 嵌套并加深模型 ISR 深度。 */
static void isr_enter(void)
{
    mos_isr_enter();
    g_isr_depth++;
}

/* 退出一层模拟 ISR 嵌套；最外层退出前标记 isr_exiting 供模型核对激活时机。 */
static void isr_exit(void)
{
    if(g_isr_depth == 1u)
    {
        g_isr_exiting = 1u;
    }
    mos_isr_exit();
    g_isr_exiting = 0u;
    g_isr_depth--;
}

/* 随机 ISR 场景：嵌套 1~2 层 ISR，期间随机 post/notify/tick，
 * PREEMPT 下验证 ISR 窗口内不发生分发、仅最外层 exit 时激活。 */
static void op_isr(void)
{
    uint32_t nest = 1u + rnd_n(2u);
    uint32_t n = 1u + rnd_n(3u);
    uint32_t i;
    uint32_t before = g_dispatch_total;

    for(i = 0u; i < nest; i++)
    {
        isr_enter();
    }
    for(i = 0u; i < n; i++)
    {
        uint32_t r = rnd_n(6u);

        if(r < 3u)
        {
            do_post(K_ISR, 1u, (uint8_t)(1u + rnd_n(N_AO)), (uint8_t)(1u + rnd_n(3u)));
        }
        else if(r < 5u)
        {
            do_notify((uint8_t)(1u + rnd_n(N_AO)));
        }
        else
        {
            do_tick(rnd_n(6u));
        }
    }
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    if(g_dispatch_total != before)
    {
        fail("PREEMPT dispatched inside ISR window");
    }
#else
    (void)before;
#endif
    for(i = 0u; i < nest; i++)
    {
        if(i + 1u < nest)
        {
            isr_exit();
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
            if(g_dispatch_total != before)
            {
                fail("PREEMPT dispatched at inner isr_exit");
            }
#endif
        }
        else
        {
            isr_exit();
        }
    }
}

/* 随机调度锁操作（PREEMPT）：嵌套最多两层，随机上锁/解锁并维护
 * 模型的锁上限 ceiling，拒绝发生在 ceiling 之下属正常。 */
static void op_lock(void)
{
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    if(g_lock_depth != 0u && rnd_n(2u) == 0u)
    {
        uint8_t prev = g_lock_prev[--g_lock_depth];

        g_lock_ceil = prev;
        mos_sched_unlock(prev);
        return;
    }
    if(g_lock_depth < 2u)
    {
        uint8_t c = (uint8_t)(1u + rnd_n(N_AO));
        mos_sched_status_t prev = mos_sched_lock(c);

        if(prev != 0xFFu)
        {
            g_lock_prev[g_lock_depth++] = prev;
            g_lock_ceil = c;
        }
        else if(c > g_lock_ceil)
        {
            fail("sched_lock(%u) refused although above ceiling %u", c, g_lock_ceil);
        }
    }
#endif
}

/* 随机取消一个已装载的定时器：取消成功时校验其尚未分发且未重复取消。 */
static void op_cancel(void)
{
    uint32_t pick;
    uint32_t id;
    uint32_t total = 0u;
    uint8_t p;

    if(g_timer_handle_cnt == 0u)
    {
        return;
    }
    pick = rnd_n(g_timer_handle_cnt);
    id = g_timer_handles[pick];
    if(g_ev[id].handle == 0u)
    {
        return;
    }
    for(p = 1u; p <= N_AO; p++)
    {
        total = total + g_ev[id].disp[p];
    }
    if(mos_time_cancel(g_ev[id].handle))
    {
#ifdef STRESS_TRACE
        if(id == STRESS_TRACE) { fprintf(stderr, "[op %u] cancel ok id %u\n", (unsigned)g_op, (unsigned)id); }
#endif
        if(g_ev[id].cancelled != 0u)
        {
            fail("timer id %u cancelled twice", (unsigned)id);
        }
        if(total != 0u)
        {
            fail("cancel returned true for already dispatched timer id %u", (unsigned)id);
        }
        g_ev[id].cancelled = 1u;
    }
}

/* 随机发布一个事件：记录发布时刻的订阅位图供分发与终核比对。 */
static void op_publish(void)
{
    uint32_t id = ev_new(K_PUB, 0u);
    uint8_t topic = (uint8_t)rnd_n(2u);
    uint8_t sig = (uint8_t)(1u + rnd_n(3u));

    g_ev[id].sub_mask = g_subs[topic];
    g_ev[id].accepted = mos_publish(topic, sig, id, NULL) ? 1u : 0u;
}

/* 随机订阅/退订一个主题，同步模型订阅表并核对 mos_topic_is_subscribed。 */
static void op_subscribe(void)
{
    uint8_t p = (uint8_t)(1u + rnd_n(N_AO));
    uint8_t topic = (uint8_t)rnd_n(2u);

    if(rnd_n(2u) == 0u)
    {
        if(!mos_subscribe(&g_ctx[p].ao, topic))
        {
            fail("subscribe failed");
        }
        g_subs[topic] = (uint8_t)(g_subs[topic] | (1u << (p - 1u)));
    }
    else
    {
        if(!mos_unsubscribe(&g_ctx[p].ao, topic))
        {
            fail("unsubscribe failed");
        }
        g_subs[topic] = (uint8_t)(g_subs[topic] & ~(1u << (p - 1u)));
    }
    if(mos_topic_is_subscribed(topic, p) != ((g_subs[topic] >> (p - 1u)) & 1u))
    {
        fail("topic_is_subscribed disagrees with model");
    }
}

/* 按权重随机执行一步操作：任务投递、ISR 场景、装载定时器、取消、
 * tick 推进、ISR 内 tick、publish、调度锁、run_once 或订退，
 * 随后检查 PREEMPT 静止不变量。 */
static void one_op(void)
{
    uint32_t r = rnd_n(100u);

    if(r < 24u)
    {
        do_post(K_TASK, 0u, (uint8_t)(1u + rnd_n(N_AO)), (uint8_t)(1u + rnd_n(3u)));
    }
    else if(r < 36u)
    {
        op_isr();
    }
    else if(r < 48u)
    {
        do_arm((uint8_t)(1u + rnd_n(N_AO)), (uint8_t)(1u + rnd_n(3u)));
    }
    else if(r < 56u)
    {
        op_cancel();
    }
    else if(r < 66u)
    {
        do_tick(rnd_n(6u));
    }
    else if(r < 70u)
    {
        isr_enter();
        do_tick(rnd_n(6u));
        isr_exit();
    }
    else if(r < 78u)
    {
        op_publish();
    }
    else if(r < 84u)
    {
        op_lock();
    }
    else if(r < 92u)
    {
        g_in_run_once = 1u;
        (void)mos_run_once();
        g_in_run_once = 0u;
    }
    else
    {
        op_subscribe();
    }
    /* 就绪位恒等式必须在每次操作结束、下一次分发发生前成立。 */
    check_ready_invariant();
    check_quiescent();
}

/* COOP 下事件只入队：用 run_once 排空；PREEMPT 下也调用一次兜底。 */
static void drain(void)
{
    g_in_run_once = 1u;
    while(mos_run_once())
    {
    }
    g_in_run_once = 0u;
}

/* 结束阶段：放开锁与预算，推进时间并排空，保证 defer 队列清空。 */
static void final_drain(void)
{
    uint32_t i;
    uint32_t tries;

    g_handler_budget = 0u;
    while(g_lock_depth != 0u)
    {
        uint8_t prev = g_lock_prev[--g_lock_depth];

        g_lock_ceil = prev;
        mos_sched_unlock(prev);
    }
    drain();
    for(tries = 0u; tries < 400u; tries++)
    {
        for(i = 0u; i < 8u; i++)
        {
            do_tick(5u);
            drain();
        }
        if(mos_timer_active_count() == 0u && g_dq_cnt == 0u)
        {
            break;
        }
        if(g_dq_cnt != 0u)
        {
            /* 还有未回收的 defer 事件：让 AO3 经叶 A 再回叶 B，触发回收。 */
            do_post(K_TASK, 0u, 3u, SIG_TOG);
            drain();
            if(mos_ao_state(&g_ctx[3].ao) == ST_A)
            {
                do_post(K_TASK, 0u, 3u, SIG_TOG);
                drain();
            }
        }
    }
    if(mos_timer_active_count() != 0u)
    {
        fail("timers still armed after final drain");
    }
    if(g_dq_cnt != 0u || mos_defer_count(&g_dq) != 0u)
    {
        fail("defer queue not emptied after final drain");
    }
    for(i = 1u; i <= N_AO; i++)
    {
        if(has_live(i))
        {
            fail("ao %u still has pending events after final drain", (unsigned)i);
        }
    }
}

/* 1/7 最终核对。 */
static void final_check(void)
{
    uint32_t id;
    uint32_t timers_dispatched = 0u;
    uint32_t timers_armed = 0u;
    uint32_t timers_cancelled = 0u;
    mos_stats_t st;

    for(id = 0u; id < g_next_id; id++)
    {
        const ev_t *e = &g_ev[id];
        uint8_t p;
        uint8_t expect[N_AO + 1u];

        memset(expect, 0, sizeof(expect));
        if(e->kind == K_PUB)
        {
            if(e->accepted != 0u)
            {
                for(p = 1u; p <= N_AO; p++)
                {
                    if((e->sub_mask & (1u << (p - 1u))) != 0u)
                    {
                        expect[p] = 1u;
                    }
                }
            }
        }
        else if(e->accepted != 0u && e->cancelled == 0u)
        {
            expect[e->dst] = 1u;
        }
        for(p = 1u; p <= N_AO; p++)
        {
            uint8_t want = expect[p];

            if(want != 0u && p == 3u)
            {
                want = (uint8_t)(want + e->recalled);
            }
            if(e->kind == K_TIMER && (e->accepted != 0u))
            {
                if(e->cancelled == 0u && e->disp[p] != 0u && e->disp[p] != want)
                {
                    fail("timer id %u dispatched %u times (expected 0 or %u)", (unsigned)id, e->disp[p], want);
                }
                if(e->cancelled != 0u && e->disp[p] != 0u)
                {
                    fail("cancelled timer id %u was dispatched", (unsigned)id);
                }
                continue;
            }
            if(e->disp[p] != want)
            {
                fail("exactly-once violated: id %u kind %u dst %u ao %u dispatched %u times, expected %u "
                     "(accepted=%u cancelled=%u recalled=%u)",
                     (unsigned)id, e->kind, e->dst, p, e->disp[p], want, e->accepted, e->cancelled, e->recalled);
            }
        }
        if(e->kind == K_TIMER && e->accepted != 0u)
        {
            timers_armed++;
            if(e->cancelled != 0u)
            {
                timers_cancelled++;
            }
            else if(e->disp[e->dst] != 0u)
            {
                timers_dispatched++;
            }
        }
        g_events_checked++;
    }
    mos_stats_snapshot(&st);
    if(timers_dispatched + st.timer_drop_count != timers_armed - timers_cancelled)
    {
        fail("timer accounting: dispatched %u + dropped %u != armed %u - cancelled %u",
             (unsigned)timers_dispatched, (unsigned)st.timer_drop_count,
             (unsigned)timers_armed, (unsigned)timers_cancelled);
    }
}

/* 每个种子前的环境重建：复位模型状态，初始化内核/defer/组件 HSM，
 * 注册 6 个测试 AO（PREEMPT 下给部分 AO 不同抢占阈值）并启动，随机订阅。 */
static void setup(void)
{
    mos_ao_cfg_t cfg;
    uint8_t p;

    memset(g_ev, 0, sizeof(g_ev[0]) * (g_next_id < MAX_EV ? g_next_id : MAX_EV));
    g_next_id = 0u;
    g_model_now = 0u;
    g_handler_budget = HANDLER_BUDGET;
    memset(g_subs, 0, sizeof(g_subs));
    memset(g_pending_note, 0, sizeof(g_pending_note));
    memset(g_last_fifo, 0, sizeof(g_last_fifo));
    memset(g_active, 0, sizeof(g_active));
    g_frame_depth = 0u;
    g_isr_depth = 0u;
    g_isr_exiting = 0u;
    g_in_run_once = 0u;
    g_lock_ceil = 0u;
    g_lock_depth = 0u;
    g_dq_head = 0u;
    g_dq_cnt = 0u;
    g_timer_handle_cnt = 0u;
    g_dispatch_total = 0u;
    memset(&g_ctx, 0, sizeof(g_ctx));

    if(!mos_init() || !mos_defer_init(&g_dq, g_dq_buf, DQ_CAP) ||
       !mos_hsm_init(&g_comp, g_comp_states, ST_COUNT, ST_A))
    {
        fail("setup init failed");
    }
    for(p = 1u; p <= N_AO; p++)
    {
        memset(&cfg, 0, sizeof(cfg));
        cfg.name = "stress";
        cfg.queue_buf = g_queues[p];
        cfg.queue_size = (uint8_t)(3u + (p & 1u ? 0u : 1u));
        cfg.states = g_states;
        cfg.state_count = ST_COUNT;
        cfg.initial = ST_A;
        cfg.prio = p;
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
        if(p == 2u)
        {
            cfg.pthre = 4u;
        }
        else if(p == 5u)
        {
            cfg.pthre = 6u;
        }
#endif
        if(!mos_ao_init(&g_ctx[p].ao, &cfg))
        {
            fail("ao init failed");
        }
        mos_priv_ao_accept(&g_ctx[p].ao);
    }
    if(!mos_start() || !mos_hsm_start(&g_ctx[N_AO].ao, &g_comp))
    {
        fail("start failed");
    }
    for(p = 1u; p <= N_AO; p++)
    {
        uint8_t t;

        for(t = 0u; t < 2u; t++)
        {
            if(rnd_n(2u) == 0u)
            {
                (void)mos_subscribe(&g_ctx[p].ao, t);
                g_subs[t] = (uint8_t)(g_subs[t] | (1u << (p - 1u)));
            }
        }
    }
}

/* 主测试：对每个确定性种子执行 STRESS_OPS 次随机操作，
 * 结束后最终排空并核对"恰好一次"与定时器账目等不变量。 */
int main(void)
{
    uint32_t seed;
    uint32_t op;
    uint64_t total_ops = 0u;

    for(seed = STRESS_FIRST; seed <= STRESS_SEEDS; seed++)
    {
        g_seed = seed;
        g_op = 0u;
        g_rng = seed * 2654435761u + 1u;
        setup();
        for(op = 0u; op < STRESS_OPS; op++)
        {
            g_op = op;
            one_op();
            total_ops++;
        }
        g_op = STRESS_OPS;
        final_drain();
        final_check();
    }
    printf("mos stress selftest ok: seeds=%u ops/seed=%u events_checked=%llu kernel=%u\n",
           (unsigned)STRESS_SEEDS, (unsigned)STRESS_OPS, (unsigned long long)g_events_checked,
           (unsigned)MOS_KERNEL);
    (void)total_ops;
    return 0;
}
