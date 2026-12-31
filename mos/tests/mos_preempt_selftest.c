/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* PREEMPT 专属：抢占、抢占阈值、调度锁、ISR 嵌套与延迟激活、publish/recall/start 的激活时机。
 * 通用的 AO/HSM/定时器语义见 mos_selftest.c，这里只覆盖 PREEMPT 与 COOP 行为不同的部分。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests -DMOS_KERNEL=MOS_KERNEL_PREEMPT \
 *       mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/tests/mos_preempt_selftest.c
 * 附加变体 -DMOS_MAX_ACT_NEST=1：嵌套激活被拒绝，高优先级 AO 改在当前 handler 返回后运行。
 */
#include "mos.h"
#include "mos_internal.h"

#include <stdio.h>
#include <string.h>

#if MOS_KERNEL != MOS_KERNEL_PREEMPT
#error "mos_preempt_selftest.c only supports MOS_KERNEL_PREEMPT"
#endif
#if MOS_MAX_AO != 8u
#error "this test assumes MOS_MAX_AO == 8"
#endif

enum {
    EVT_GO = 1,
    EVT_LOW,
    EVT_HIGH,
    EVT_PUB,
    EVT_PTHRE,
    EVT_PREEMPT,
    EVT_SRC
};

enum {
    TOPIC_SAMPLE = 0u
};

enum {
    PRIO_MID = 2,
    PRIO_TARGET = 3,
    PRIO_LO = 4,
    PRIO_LATE = 6,
    PRIO_HI = 8
};

#define LOG_SIZE 128u

typedef struct {
    mos_ao_t ao;
    char     tag;            /* 日志里标识该 AO 的字符 */
    mos_ao_id_t last_src;    /* 最近一次 EVT_SRC 的 src */
    uint32_t last_arg;       /* 最近一次 EVT_SRC 的 arg */
} test_ctx_t;

static char g_log[LOG_SIZE];     /* handler 执行轨迹：<tag><sig 数字>，以及 B/A/b/a 标记 */
static uint8_t g_log_len;
static uint8_t g_log_life;       /* 非 0 时 ENTRY 也记入日志：e<tag> */
static unsigned g_overflow_count;
static unsigned g_assert_count;
static uint8_t g_entry_prio[16]; /* ENTRY 回调的 AO 优先级顺序，验证 mos_start 的启动顺序 */
static uint8_t g_entry_count;
static test_ctx_t *g_hi;
static test_ctx_t *g_target;
static uint8_t g_managed_acquire_count;
static uint8_t g_managed_release_count;

#define CHECK(expr_) do { if(!(expr_)) { \
    fprintf(stderr, "FAIL %s:%d: %s (log=%s)\n", __FILE__, __LINE__, #expr_, g_log); \
    return 1; \
} } while(0)

/* 受管事件 acquire 回调：第二次调用返回 false，用于覆盖获取失败分支。 */
static bool managed_acquire_fail_second(void *payload)
{
    (void)payload;
    g_managed_acquire_count++;
    return g_managed_acquire_count < 2u;
}

/* 受管事件 release 回调：仅计数调用次数以验证释放配对。 */
static void managed_release(void *payload)
{
    (void)payload;
    g_managed_release_count++;
}

/* 队列溢出钩子：统计溢出次数，用于验证队列满时 post 的丢弃行为。 */
void mos_on_overflow(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    g_overflow_count++;
}

/* 断言钩子：统计断言次数，用于验证非法调用被断言拦截。 */
void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    g_assert_count++;
}

/* 状态进入追踪钩子：记录 ENTRY 回调的 AO 优先级，验证 mos_start 启动顺序。 */
void mos_trace_entry(const mos_ao_t *ao, uint8_t state)
{
    (void)state;
    if(g_entry_count < sizeof(g_entry_prio))
    {
        g_entry_prio[g_entry_count++] = ao->prio;
    }
}

/* 清空执行轨迹日志，开始下一段断言。 */
static void log_reset(void)
{
    g_log_len = 0u;
    g_log[0] = '\0';
}

/* 向执行轨迹日志追加一个字符，容量满时丢弃。 */
static void log_add(char ch)
{
    if(g_log_len + 1u < LOG_SIZE)
    {
        g_log[g_log_len++] = ch;
        g_log[g_log_len] = '\0';
    }
}

/* 比较执行轨迹日志与期望串是否完全一致。 */
static bool log_is(const char *expected)
{
    return strcmp(g_log, expected) == 0;
}

/* ISR 投递封装：PREEMPT 要求 post_isr 处于 isr_enter/exit 之间。 */
static bool test_post_isr(mos_ao_t *ao, mos_sig_t sig, uint32_t arg)
{
    bool ok;

    mos_isr_enter();
    ok = mos_post_isr(ao, sig, arg, NULL);
    mos_isr_exit();
    return ok;
}

/* 测试状态处理：把事件记入执行轨迹日志；EVT_PTHRE/EVT_PREEMPT 中向
 * 其他优先级 AO 投递以观察抢占时机，EVT_SRC 记录 src/arg。 */
static mos_evt_rc_t handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    test_ctx_t *ctx = (test_ctx_t *)ao->user;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            if(g_log_life != 0u)
            {
                log_add('e');
                log_add(ctx->tag);
            }
            return MOS_EVT_OK;
        case MOS_SIG_EXIT:
        case MOS_SIG_INIT:
            return MOS_EVT_OK;
        case EVT_PTHRE:
            /* 本 AO 阈值高于 target：post 之后 target 不得抢占，只能在返回后运行。 */
            log_add('B');
            (void)mos_post(&g_target->ao, EVT_HIGH, 0u, NULL);
            log_add('A');
            return MOS_EVT_OK;
        case EVT_PREEMPT:
            /* 向更高优先级 AO 投递：PREEMPT 下对方在 post 返回前就已运行完毕。 */
            log_add('b');
            (void)mos_post(&g_hi->ao, EVT_HIGH, 0u, NULL);
            log_add('a');
            return MOS_EVT_OK;
        case EVT_SRC:
            ctx->last_src = evt->src;
            ctx->last_arg = evt->arg;
            return MOS_EVT_OK;
        default:
            log_add(ctx->tag);
            log_add((char)('0' + evt->sig));
            return MOS_EVT_OK;
    }
}

static const mos_state_t g_states[1] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, handler)
};

/* 用指定优先级/抢占阈值注册一个测试 AO，并把 ctx 存入 user 字段。 */
static bool add_ao(test_ctx_t *ctx, char tag, uint8_t prio, uint8_t pthre,
                   mos_evt_t *queue, uint8_t qsize)
{
    mos_ao_cfg_t cfg;

    memset(&cfg, 0, sizeof(cfg));
    ctx->tag = tag;
    cfg.name = "preempt";
    cfg.user = ctx;
    cfg.queue_buf = queue;
    cfg.states = g_states;
    cfg.queue_size = qsize;
    cfg.state_count = 1u;
    cfg.prio = prio;
    cfg.pthre = pthre;
    if(!mos_ao_init(&ctx->ao, &cfg))
    {
        return false;
    }
    mos_priv_ao_accept(&ctx->ao);
    return true;
}

/* 通过 AO 快照枚举查询指定 AO 当前队列中的事件数，找不到返回 0xFF。 */
static uint8_t queued(const mos_ao_t *ao)
{
    mos_ao_snapshot_t snap;
    uint8_t i;

    for(i = 0u; mos_ao_snapshot(i, &snap); i++)
    {
        if(snap.prio == ao->prio)
        {
            return snap.queue_count;
        }
    }
    return 0xFFu;
}

/* 主测试（PREEMPT）：覆盖抢占与抢占阈值、调度锁延迟激活、ISR 投递时机、
 * publish/recall、mos_start 启动顺序、受管事件 acquire/release 配对、
 * 队列溢出钩子与 MOS_MAX_ACT_NEST=1 变体下的嵌套激活限制。 */
int main(void)
{
    test_ctx_t hi;
    test_ctx_t lo;
    test_ctx_t mid;
    test_ctx_t target;
    test_ctx_t late;
    mos_evt_t hi_q[4];
    mos_evt_t lo_q[4];
    mos_evt_t mid_q[2];
    mos_evt_t target_q[2];
    mos_evt_t late_q[2];
    mos_evt_t defer_q[2];
    mos_defer_t defer_box;
    mos_ao_snapshot_t snap;
    mos_stats_t stats_before;
    mos_stats_t stats_after;
    mos_sched_status_t prev;
    mos_sched_status_t prev2;
    unsigned assert_before;
    unsigned overflow_before;
    uint8_t i;

    memset(&hi, 0, sizeof(hi));
    memset(&lo, 0, sizeof(lo));
    memset(&mid, 0, sizeof(mid));
    memset(&target, 0, sizeof(target));
    memset(&late, 0, sizeof(late));
    memset(&defer_box, 0, sizeof(defer_box));
    g_hi = &hi;
    g_target = &target;

    CHECK(mos_init());
    CHECK(add_ao(&hi, 'h', PRIO_HI, PRIO_HI, hi_q, 4u));
    CHECK(add_ao(&lo, 'l', PRIO_LO, PRIO_LO, lo_q, 4u));
    CHECK(add_ao(&mid, 'm', PRIO_MID, PRIO_LO, mid_q, 2u));
    CHECK(add_ao(&target, 't', PRIO_TARGET, PRIO_TARGET, target_q, 2u));
    CHECK(mos_defer_init(&defer_box, defer_q, 2u));

    /* 阈值非法：低于 prio 或超出 MOS_MAX_AO 都必须拒绝。 */
    {
        test_ctx_t bad;
        mos_evt_t bad_q[1];

        memset(&bad, 0, sizeof(bad));
        CHECK(!add_ao(&bad, 'x', 5u, 2u, bad_q, 1u));
        CHECK(!add_ao(&bad, 'x', 5u, (uint8_t)(MOS_MAX_AO + 1u), bad_q, 1u));
    }

    /* mos_start：高优先级先启动；启动前排队的事件在启动完成后才分发。 */
    CHECK(mos_post(&lo.ao, EVT_LOW, 0u, NULL));
    CHECK(queued(&lo.ao) == 1u);
    CHECK(log_is(""));
    g_log_life = 1u;
    CHECK(mos_start());
    g_log_life = 0u;
    CHECK(g_entry_count == 4u);
    CHECK(g_entry_prio[0] == PRIO_HI && g_entry_prio[1] == PRIO_LO &&
          g_entry_prio[2] == PRIO_TARGET && g_entry_prio[3] == PRIO_MID);
    CHECK(log_is("eheletem" "l2"));
    CHECK(queued(&lo.ao) == 0u);
    CHECK(mos_ao_snapshot(0u, &snap) && snap.prio == PRIO_HI && snap.pthre == PRIO_HI &&
          snap.started != 0u && snap.queue_count == 0u && snap.state == 0u);
    CHECK(mos_ao_snapshot(3u, &snap) && snap.prio == PRIO_MID && snap.pthre == PRIO_LO);
    log_reset();

    /* 抢占阈值：mid(prio 2, pthre 4) 运行时 target(3) 不能抢占，只能在 mid 返回后运行。 */
    CHECK(mos_post(&mid.ao, EVT_PTHRE, 0u, NULL));
    CHECK(log_is("BAt3"));
    log_reset();

    /* 抢占：lo(4) 的 handler 里向 hi(8) 投递，hi 在 post 返回前就运行完。 */
    CHECK(mos_post(&lo.ao, EVT_PREEMPT, 0u, NULL));
#if MOS_MAX_ACT_NEST == 1u
    /* 激活嵌套被限制为 1 层：嵌套激活被拒绝并断言，hi 保持就绪，待 lo 返回后由外层循环运行。 */
    CHECK(log_is("bah3"));
    CHECK(g_assert_count == 1u);
    g_assert_count = 0u;
#else
    CHECK(log_is("bh3a"));
    CHECK(g_assert_count == 0u);
#endif
    CHECK(mos_current_ao() == NULL);
    log_reset();

    /* 同一次激活链内：低优先级 AO 先排队，高优先级随后投递时先运行。 */
    CHECK(mos_post(&hi.ao, EVT_HIGH, 0u, NULL));
    CHECK(log_is("h3"));
    log_reset();

    /* 调度锁：ceiling 为 hi 的优先级时所有 AO 都被挡住，事件只入队。 */
    prev = mos_sched_lock(PRIO_HI);
    CHECK(prev == 0u);
    CHECK(mos_post(&hi.ao, EVT_LOW, 0u, NULL) && mos_post(&hi.ao, EVT_LOW, 0u, NULL) &&
          mos_post(&hi.ao, EVT_LOW, 0u, NULL) && mos_post(&hi.ao, EVT_LOW, 0u, NULL));
    overflow_before = g_overflow_count;
    CHECK(!mos_post(&hi.ao, EVT_LOW, 0u, NULL));
    CHECK(g_overflow_count == overflow_before + 1u);
    CHECK(log_is(""));
    CHECK(queued(&hi.ao) == 4u);
    CHECK(!mos_run_once());
    mos_sched_unlock(prev);
    CHECK(log_is("h2h2h2h2"));
    CHECK(queued(&hi.ao) == 0u);
    log_reset();

    /* ceiling 只挡住优先级不高于它的 AO；重复/更低的 lock 不生效并返回 0xFF。 */
    mos_stats_snapshot(&stats_before);
    prev = mos_sched_lock(PRIO_LO);
    CHECK(prev == 0u);
    prev2 = mos_sched_lock(PRIO_TARGET);
    CHECK(prev2 == 0xFFu);
    mos_sched_unlock(prev2);
    CHECK(mos_post(&lo.ao, EVT_LOW, 0u, NULL));
    CHECK(mos_post(&target.ao, EVT_HIGH, 0u, NULL));
    CHECK(log_is(""));
    CHECK(mos_post(&hi.ao, EVT_HIGH, 0u, NULL));
    CHECK(log_is("h3"));
    mos_sched_unlock(prev);
    /* 解锁后按优先级从高到低：lo(4) 先于 target(3)。 */
    CHECK(log_is("h3l2t3"));
    mos_stats_snapshot(&stats_after);
    CHECK(stats_after.sched_lock_count == stats_before.sched_lock_count + 1u);
    CHECK(stats_after.activate_count > stats_before.activate_count);
    log_reset();

    /* ISR 里调度锁不生效。 */
    mos_isr_enter();
    CHECK(mos_sched_lock(PRIO_HI) == 0xFFu);
    mos_isr_exit();

    /* ISR 嵌套：只有最外层 isr_exit 才激活；post_isr/notify_isr_once 必须在 ISR 内调用。 */
    assert_before = g_assert_count;
    CHECK(!mos_post_isr(&hi.ao, EVT_HIGH, 0u, NULL));
    CHECK(!mos_notify_isr_once(&hi.ao, EVT_HIGH, 0u, NULL));
    CHECK(g_assert_count == assert_before + 2u);
    CHECK(log_is("") && queued(&hi.ao) == 0u);
    mos_isr_enter();
    mos_isr_enter();
    CHECK(mos_post_isr(&hi.ao, EVT_HIGH, 0u, NULL));
    mos_isr_exit();
    CHECK(log_is("") && queued(&hi.ao) == 1u);
    mos_isr_exit();
    CHECK(log_is("h3") && queued(&hi.ao) == 0u);
    log_reset();

    assert_before = g_assert_count;
    for(i = 0u; i < MOS_MAX_ISR_NEST; i++)
    {
        mos_isr_enter();
    }
    CHECK(g_assert_count == assert_before);
    mos_isr_enter();
    CHECK(g_assert_count == assert_before + 1u);
    for(i = 0u; i < MOS_MAX_ISR_NEST; i++)
    {
        mos_isr_exit();
    }
    CHECK(g_assert_count == assert_before + 1u);
    mos_isr_exit();
    CHECK(g_assert_count == assert_before + 2u);

    /* tick 在 ISR 内只入队，退出 ISR 才激活；任务上下文 tick 立即激活。 */
    CHECK(mos_post_later(&hi.ao, 1u, EVT_HIGH, 0u, NULL) != 0u);
    mos_isr_enter();
    mos_tick_advance(1u);
    CHECK(log_is("") && queued(&hi.ao) == 1u);
    mos_isr_exit();
    CHECK(log_is("h3"));
    log_reset();
    CHECK(mos_post_later(&hi.ao, 1u, EVT_HIGH, 0u, NULL) != 0u);
    mos_tick_advance(1u);
    CHECK(log_is("h3"));
    log_reset();

    /* publish：全部订阅者入队后才统一激活，因此高优先级的先运行，且都在 publish 返回前完成。 */
    CHECK(mos_subscribe(&hi.ao, TOPIC_SAMPLE) && mos_subscribe(&lo.ao, TOPIC_SAMPLE));
    CHECK(mos_publish(TOPIC_SAMPLE, EVT_PUB, 7u, NULL));
    CHECK(log_is("h4l4"));
    log_reset();
    prev = mos_sched_lock(PRIO_HI);
    g_managed_acquire_count = 0u;
    g_managed_release_count = 0u;
    CHECK(!mos_priv_publish_managed(TOPIC_SAMPLE, EVT_PUB, 8u, NULL,
                                    managed_acquire_fail_second, managed_release));
    CHECK(g_managed_acquire_count == 2u && g_managed_release_count == 1u);
    CHECK(queued(&hi.ao) == 0u && queued(&lo.ao) == 0u);
    mos_sched_unlock(prev);
    CHECK(log_is(""));

    /* recall：成功后立即激活；在调度锁内则推迟到解锁。 */
    CHECK(mos_defer(&hi.ao, &defer_box, &(mos_evt_t){ EVT_PUB, PRIO_LO, PRIO_HI, 9u, NULL }));
    CHECK(mos_defer_count(&defer_box) == 1u);
    CHECK(mos_recall(&hi.ao, &defer_box));
    CHECK(log_is("h4"));
    log_reset();
    CHECK(mos_defer(&hi.ao, &defer_box, &(mos_evt_t){ EVT_PUB, PRIO_LO, PRIO_HI, 9u, NULL }));
    prev = mos_sched_lock(PRIO_HI);
    CHECK(mos_recall(&hi.ao, &defer_box));
    CHECK(log_is("") && queued(&hi.ao) == 1u);
    mos_sched_unlock(prev);
    CHECK(log_is("h4"));
    log_reset();

    /* 运行期注册 + 延迟启动：调度锁期间启动，解锁后按需激活。 */
    CHECK(add_ao(&late, 'x', PRIO_LATE, PRIO_LATE, late_q, 2u));
    CHECK(mos_post(&late.ao, EVT_HIGH, 0u, NULL) && queued(&late.ao) == 1u);
    CHECK(log_is(""));
    CHECK(mos_start());
    CHECK(log_is("x3"));
    log_reset();

    /* src 标识：任务上下文 post_later 记为 INVALID，ISR 内装载记为 ISR，AO 内装载记为该 AO。 */
    CHECK(mos_post_later(&hi.ao, 1u, EVT_SRC, 1u, NULL) != 0u);
    mos_tick_advance(1u);
    CHECK(hi.last_src == MOS_AO_INVALID && hi.last_arg == 1u);
    mos_isr_enter();
    CHECK(mos_post_later(&hi.ao, 1u, EVT_SRC, 2u, NULL) != 0u);
    mos_isr_exit();
    mos_tick_advance(1u);
    CHECK(hi.last_src == MOS_AO_ISR && hi.last_arg == 2u);
    CHECK(test_post_isr(&hi.ao, EVT_SRC, 3u));
    CHECK(hi.last_src == MOS_AO_ISR && hi.last_arg == 3u);

    /* 设计约束：run_once 在调度锁下返回 false，解锁后没有残留事件。 */
    prev = mos_sched_lock(PRIO_HI);
    CHECK(mos_post(&hi.ao, EVT_HIGH, 0u, NULL));
    CHECK(!mos_run_once());
    mos_sched_unlock(prev);
    CHECK(!mos_run_once());
    log_reset();

    /* run_once 在 ISR 窗口内可取走已入队事件并返回 true（post_isr 只入队，不激活）。 */
    mos_isr_enter();
    CHECK(mos_post_isr(&hi.ao, EVT_HIGH, 0u, NULL));
    CHECK(log_is(""));
    CHECK(mos_run_once());
    CHECK(log_is("h3"));
    mos_isr_exit();
    log_reset();

    /* 调度锁误用：prev 不低于当前 ceiling 时断言；在 ISR 内 unlock 同样断言。 */
    assert_before = g_assert_count;
    prev = mos_sched_lock(PRIO_LO);
    CHECK(prev == 0u);
    mos_sched_unlock(PRIO_LO);
    CHECK(g_assert_count == assert_before + 1u);
    mos_isr_enter();
    mos_sched_unlock(0u);
    CHECK(g_assert_count == assert_before + 2u);
    mos_isr_exit();

    puts("mos_preempt_selftest PASS");
    return 0;
}
