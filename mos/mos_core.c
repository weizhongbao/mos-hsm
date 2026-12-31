/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * ============================================================
 * MOS 内核公共部分（mos_core.c）
 * ============================================================
 *
 * 两种调度内核（COOP/PREEMPT）共用：AO 注册、就绪位图、事件队列、post/publish/defer、
 * 软件定时器、统计、快照、PM/tickless 查询，以及 weak 默认钩子。
 * 调度器本身见 mos_coop.c / mos_preempt.c，HSM 引擎见 mos_hsm.c。
 *
 * 就绪规则：AO 主 HSM 已启动且队列非空 ⇔ mos_priv_ready_set 对应位置位。
 *   入队成功时（持锁）若已启动则置位；mos_priv_take() 取空队列时清位。
 *
 * RAM（内核静态，不含各 AO queue buf）：
 *   mos_priv_aos[] + s_timers[] + s_subs[] + mos_priv_stats ≈ 数百字节级（看 conf）
 * ============================================================
 */
#include "mos.h"
#include "mos_internal.h"

#include <string.h>

/* 槽下标用 uint8_t，0xFF 作链表结束/无效标记，因此 MOS_MAX_TIMERS 最多 255。 */
#define MOS_TIMER_INDEX_NONE  0xFFu
#define MOS_TIMER_STATE_FREE  0u /* 定时器槽空闲 */
#define MOS_TIMER_STATE_ARMED 1u /* 已装载，等待到期 */
/* 句柄 = (gen << 8) | (slot + 1)：低 8 位留给槽号，其余位给代际。
 * 16 位句柄只剩 8 位代际，同一槽复用 256 次后旧句柄会与新句柄相同；
 * 32 位句柄有 24 位代际，实际可忽略。 */
#if MOS_TIMER_ID_BITS == 16u
#define MOS_TIMER_GEN_MASK 0xFFu
#else
#define MOS_TIMER_GEN_MASK 0x00FFFFFFu
#endif

mos_ao_t *mos_priv_aos[MOS_MAX_AO + 1u]; /* AO 注册表，按 prio 索引，下标 0 恒为 NULL */
uint32_t mos_priv_ready_set;             /* 就绪位图，bit(prio-1) 对应该 prio 的 AO */
#if MOS_ENABLE_STATS
mos_stats_t mos_priv_stats;              /* 运行统计实体，见 mos_internal.h 的 MOS_STATS_INC */
#endif

static uint8_t        s_ao_count;        /* 已注册 AO 数；AO 只增不删 */
static mos_timer_t    s_timers[MOS_MAX_TIMERS]; /* 全局软件定时器槽 */
static uint8_t        s_timer_head;       /* 按 deadline 升序的已装载链表 */
static uint8_t        s_timer_free;       /* 空闲槽单链表 */
static uint8_t        s_timer_armed_count;/* 当前已装载定时器数 */
#if MOS_ENABLE_PUBSUB
static uint32_t       s_subs[MOS_TOPIC_MAX];    /* topic -> 订阅者位图，bit(prio-1) */
#endif
static uint32_t       s_now_ms;          /* MOS 内部累计的软件毫秒时钟 */
#if MOS_ENABLE_PM_LOCK
static uint8_t        s_pm_lock_count;   /* 所有业务未释放的休眠锁层数 */
static bool           s_pm_lock_overflow;/* 溢出后粘滞禁睡，防止提前放行 */
#endif

static void priv_timer_unlink_armed(uint8_t slot);
static void priv_timer_free_push(uint8_t slot);

/* prio 对应的就绪/订阅位掩码；prio 须在 1..MOS_MAX_AO。 */
static uint32_t priv_prio_bit(uint8_t prio)
{
    return (uint32_t)1u << (prio - 1u);
}

/* 应用信号必须小于保留信号起点。 */
static bool priv_sig_is_user(mos_sig_t sig)
{
    return sig < MOS_SIG_CANCELLED;
}

/* AO 是否接受投递（已启动）；调用方持锁，与 mos_ao_stop 清标记互斥。 */
static bool priv_ao_accepting(const mos_ao_t *ao)
{
    return (ao->flags & MOS_AO_F_STARTED) != 0u;
}

#if MOS_ENABLE_STATS
/* 置粘滞故障位；调用方持锁。 */
static void priv_fault(uint16_t flag)
{
    mos_priv_stats.fault_flags |= flag;
}
#else
#define priv_fault(flag_) do { (void)(flag_); } while(0)
#endif

/* 向未启动的 AO 投递：计失败并置故障位，但不算满队，也不调 overflow 钩子
 * （调用方已从返回值得知失败）。调用方持锁。 */
static void priv_note_rejected(void)
{
    MOS_STATS_INC(post_fail_count);
    priv_fault(MOS_FAULT_POST_STOPPED);
}

/* 见 mos_internal.h：持临界区读取当前是否处于 ISR 上下文。 */
bool mos_priv_in_isr(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    bool in_isr = (mos_priv_ctx_now() == MOS_CTX_ISR);

    mos_critical_exit_restore(key);
    return in_isr;
}

/* 任务上下文专用 API 在 ISR 中被调用：断言暴露误用，返回 true 表示应拒绝。 */
static bool priv_task_api_in_isr(void)
{
    if(mos_priv_in_isr())
    {
        MOS_ASSERT(false);
        return true;
    }
    return false;
}

#if MOS_ENABLE_STATS
/* 记录一次满队/资源耗尽：调用方持锁；仅 ISR 来源累计 ISR 专属计数与故障位。 */
static void priv_stats_note_overflow(const mos_ao_t *ao, const mos_evt_t *evt,
                                     mos_priv_ctx_t ctx)
{
    mos_priv_stats.fault_flags |= MOS_FAULT_QUEUE_OVERFLOW;
    mos_priv_stats.last_overflow_ao = ao->prio;
    mos_priv_stats.last_overflow_sig = evt->sig;
    if(ctx == MOS_CTX_ISR)
    {
        MOS_STATS_INC(isr_overflow_count);
        mos_priv_stats.fault_flags |= MOS_FAULT_ISR_OVERFLOW;
    }
}
#else
#define priv_stats_note_overflow(ao_, evt_, ctx_)                                    \
    do { (void)(ao_); (void)(evt_); (void)(ctx_); } while(0)
#endif

/*====================================================================
 *  默认弱钩子（板级/应用可用强符号覆盖）
 *==================================================================== */

#if !MOS_PORT_HAS_INLINE_CRIT && MOS_PORT_ALLOW_NOOP_CRITICAL
/* CUSTOM 架构默认空临界区：宿主 gcc 自测、非 ARM 核可直接链接。
 * Cortex-M 走 mos_port.h 的 PRIMASK 内联实现，不编译这段。 */
MOS_PORT_WEAK mos_crit_token_t mos_critical_enter_save(void)
{
    return (mos_crit_token_t)0u;
}

/* CUSTOM 架构默认空临界区：恢复中断状态（空操作）。 */
MOS_PORT_WEAK void mos_critical_exit_restore(mos_crit_token_t key)
{
    (void)key;
}
#endif

/* 默认空闲钩子：无事可做时由 mos_run 在临界区内调用；板级可覆盖为 WFI 等。 */
MOS_PORT_WEAK void mos_idle_hook(void)
{
}

/* 默认进度钩子：handler 完整返回后调用；板级可覆盖为喂狗。 */
MOS_PORT_WEAK void mos_progress_hook(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
}

#if MOS_ENABLE_TRACE
/* 默认投递跟踪钩子：事件成功入队后调用，应用可覆盖用于埋点。 */
MOS_PORT_WEAK void mos_trace_post(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
}

/* 默认分发跟踪钩子：事件交给 AO 的 HSM 前调用。 */
MOS_PORT_WEAK void mos_trace_dispatch(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
}

/* 默认状态进入跟踪钩子：每个 ENTRY 回调前调用。 */
MOS_PORT_WEAK void mos_trace_entry(const mos_ao_t *ao, uint8_t state)
{
    (void)ao;
    (void)state;
}

/* 默认状态退出跟踪钩子：每个 EXIT 回调前调用。 */
MOS_PORT_WEAK void mos_trace_exit(const mos_ao_t *ao, uint8_t state)
{
    (void)ao;
    (void)state;
}

/* 默认迁移跟踪钩子：每次成功迁移开始时调用。 */
MOS_PORT_WEAK void mos_trace_transition(const mos_ao_t *ao, uint8_t from, uint8_t to)
{
    (void)ao;
    (void)from;
    (void)to;
}
#endif /* MOS_ENABLE_TRACE */

/* 默认满队钩子：队列满或定时器槽耗尽时调用；应用可覆盖记录日志。 */
MOS_PORT_WEAK void mos_on_overflow(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
}

/* 默认丢弃钩子：mos_ao_stop 清理残留队列事件/已装载定时器时逐个调用；
 * 临界区外，通常在任务上下文，但与 tick 竞态时可能在 ISR 中调用（必须 ISR 安全）。
 * 事件带 ref 等资源时应用应覆盖并在此释放。 */
MOS_PORT_WEAK void mos_on_discard(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
}

/* 默认断言钩子：停机等待复位；量产应覆盖为记日志后复位，测试覆盖为计数。 */
MOS_PORT_WEAK void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    for(;;)
    {
        /* 默认停机。应用层应提供强符号：记日志后复位。 */
    }
}

/*====================================================================
 *  环形队列（内部函数，参数由公开 API 保证合法；size 为 0 的未初始化队列视为满）
 *==================================================================== */

/* 队列尾插：供 post、publish、defer、定时器投递使用；evt 按值拷贝进静态缓冲区。 */
static bool priv_queue_push(mos_queue_t *q, const mos_evt_t *evt)
{
    if(q->count == q->size)
    {
        return false;
    }

    q->buf[q->tail] = *evt;
    if(++q->tail == q->size)
    {
        q->tail = 0u;
    }
    q->count++;
    return true;
}

#if MOS_ENABLE_DEFER
/* 队列头插：供 recall 使用，回收的事件优先于 AO 队列里的普通 FIFO 事件被处理。 */
static bool priv_queue_push_front(mos_queue_t *q, const mos_evt_t *evt)
{
    if(q->count == q->size)
    {
        return false;
    }

    if(q->head == 0u)
    {
        q->head = q->size;
    }
    q->buf[--q->head] = *evt;
    q->count++;
    return true;
}
#endif

/* 队列头取；调用方保证 count != 0。 */
static void priv_queue_pop(mos_queue_t *q, mos_evt_t *evt)
{
    *evt = q->buf[q->head];
    if(++q->head == q->size)
    {
        q->head = 0u;
    }
    q->count--;
}

/* 读取队首事件，不移动 head。 */
static bool priv_queue_peek_front(const mos_queue_t *q, mos_evt_t *evt)
{
    if(q->count == 0u)
    {
        return false;
    }
    *evt = q->buf[q->head];
    return true;
}

/* 从队头开始查找第一个匹配的用户信号，返回其物理槽位。调用方负责临界区。
 * 只在队列内查找：已出队、正在 dispatch 的同信号事件不算“已存在”，
 * 因此 latest/notify_once 在 handler 运行期间仍会再入队一份，这是预期行为。 */
static bool priv_queue_find_sig(const mos_queue_t *q, mos_sig_t sig, uint8_t *index_out)
{
    uint8_t index = q->head;
    uint8_t n;

    for(n = 0u; n < q->count; n++)
    {
        if(q->buf[index].sig == sig)
        {
            *index_out = index;
            return true;
        }
        if(++index == q->size)
        {
            index = 0u;
        }
    }
    return false;
}

/*====================================================================
 *  定时器槽与出队
 *==================================================================== */

/* 见 mos_internal.h：持锁弹出队首事件，空队列清就绪位。
 * 就绪位在“取走最后一个事件”时立即清除，而不是在 handler 返回后：
 * handler 运行期间新入队的事件会经 priv_committed 重新置位，不会丢调度。 */
bool mos_priv_take(mos_ao_t *ao, mos_evt_t *out)
{
    bool found = false;

    if(ao->queue.count != 0u)
    {
        priv_queue_pop(&ao->queue, out);
        found = true;
        MOS_STATS_INC(dispatch_count);
    }
    if(ao->queue.count == 0u)
    {
        mos_priv_ready_set &= ~priv_prio_bit(ao->prio);
    }
    return found;
}

/* 见 mos_internal.h：测试专用取事件，自带临界区。 */
bool mos_priv_get(mos_ao_t *ao, mos_evt_t *evt)
{
    mos_crit_token_t key = mos_critical_enter_save();
    bool ok = mos_priv_take(ao, evt);

    mos_critical_exit_restore(key);
    return ok;
}

/* 见 mos_internal.h：判断 ao 是否由 mos_ao_init 注册（按优先级表指针比对）。
 * 不能只看 ao->prio 的取值：未注册对象的 prio 可能是任意残值，必须反查
 * 注册表指针是否就是 ao 本身。先判范围再下标，避免越界读。 */
bool mos_priv_ao_registered(const mos_ao_t *ao)
{
    return (ao != NULL) && (ao->prio >= 1u) && (ao->prio <= MOS_MAX_AO) &&
           (mos_priv_aos[ao->prio] == ao);
}

/* 见 mos_internal.h：测试专用被动收件队列。 */
void mos_priv_ao_accept(mos_ao_t *ao)
{
    mos_crit_token_t key = mos_critical_enter_save();

    ao->flags |= MOS_AO_F_STARTED;
    mos_critical_exit_restore(key);
}

/* 见 mos_internal.h：主 HSM 启动后补置就绪位（启动前已排队的事件现在可被调度）。 */
void mos_priv_ao_started(mos_ao_t *ao)
{
    mos_crit_token_t key = mos_critical_enter_save();

    if(ao->queue.count != 0u)
    {
        mos_priv_ready_set |= priv_prio_bit(ao->prio);
    }
    mos_critical_exit_restore(key);
}

/*====================================================================
 *  内核初始化 / AO 注册 / 启动
 *==================================================================== */

/* 内核全局初始化：清空 AO 表、就绪位图、订阅表、定时器表、统计与软件时钟；
 * 上电后、任何 AO 注册前调用一次，自测每个用例开头也调用。 */
bool mos_init(void)
{
    mos_crit_token_t key = mos_critical_enter_save();

    memset(mos_priv_aos, 0, sizeof(mos_priv_aos));
    memset(s_timers, 0, sizeof(s_timers));
    s_timer_head = MOS_TIMER_INDEX_NONE;
    s_timer_free = 0u;
    s_timer_armed_count = 0u;
    {
        uint8_t i;

        for(i = 0u; i < MOS_MAX_TIMERS; i++)
        {
            /* 空闲链表 0->1->...->N-1->NONE。最后一个槽必须指向 NONE 而不是 N：
             * N 不是合法下标，槽用尽后 s_timer_free 会变成 N，
             * priv_post_timer 只与 NONE 比较，会越界访问 s_timers[N]。 */
            s_timers[i].next = (i + 1u < MOS_MAX_TIMERS) ? (uint8_t)(i + 1u) :
                                                            MOS_TIMER_INDEX_NONE;
            s_timers[i].prev = MOS_TIMER_INDEX_NONE;
        }
    }
#if MOS_ENABLE_PUBSUB
    memset(s_subs, 0, sizeof(s_subs));
#endif
#if MOS_ENABLE_STATS
    memset(&mos_priv_stats, 0, sizeof(mos_priv_stats));
#endif
    mos_priv_ready_set = 0u;
    s_ao_count = 0u;
    s_now_ms = 0u;
#if MOS_ENABLE_PM_LOCK
    s_pm_lock_count = 0u;
    s_pm_lock_overflow = false;
#endif
    mos_priv_hsm_reset();
    mos_priv_sched_init();
    mos_critical_exit_restore(key);
    return true;
}

/* 注册 AO：先在临界区外完成纯参数校验，再在临界区内检查冲突并写入对象与注册表；失败不改动 ao。 */
bool mos_ao_init(mos_ao_t *ao, const mos_ao_cfg_t *cfg)
{
    mos_crit_token_t key;
    uint8_t pthre;

    if((ao == NULL) || (cfg == NULL) || (cfg->queue_buf == NULL) || (cfg->queue_size == 0u) ||
       (cfg->prio < 1u) || (cfg->prio > MOS_MAX_AO) ||
       !mos_priv_hsm_table_valid(cfg->states, cfg->state_count) ||
       (cfg->initial >= cfg->state_count))
    {
        return false;
    }
#if MOS_ENABLE_HSM_HISTORY
    if(!mos_priv_hsm_hist_args_valid(cfg->state_count, cfg->hist, cfg->hist_len))
    {
        return false;
    }
#endif
    /* pthre=0 表示不设抢占阈值，等同于自身优先级；阈值低于自身优先级没有意义
     * （等于允许被同级以下抢占），因此拒绝。COOP 下该字段不参与调度。 */
    pthre = (cfg->pthre == 0u) ? cfg->prio : cfg->pthre;
    if((pthre < cfg->prio) || (pthre > MOS_MAX_AO))
    {
        return false;
    }

    key = mos_critical_enter_save();
    /* 两个条件防的是不同情况，缺一不可（|| 短路：第二个只在目标槽空闲时求值）：
     * - 第一个：目标 prio 已被任何对象占用（别的 AO，或 ao 自己用同一 prio 重复注册）；
     * - 第二个：ao 已按自己当前的 ao->prio 注册过，又想换一个空闲 prio 再注册。
     *   没有它，同一对象会同时挂在两个槽上，旧槽指向 prio 已被改写的对象，
     *   队列/HSM 也会被重置，s_ao_count 多计一次。
     * 查冲突和写注册表在同一临界区，防止并发注册同一 prio。 */
    if((mos_priv_aos[cfg->prio] != NULL) || mos_priv_ao_registered(ao))
    {
        mos_critical_exit_restore(key);
        return false;
    }

    ao->hsm.states = cfg->states;
    ao->hsm.state_count = cfg->state_count;
    /* 未启动：current 为 NONE；真正进入 initial 在 mos_hsm_start 的 ENTRY 链。 */
    ao->hsm.current = MOS_STATE_NONE;
    ao->hsm.initial = cfg->initial;
    ao->hsm.source = MOS_STATE_NONE;
    ao->hsm.flags = mos_priv_hsm_table_has_comp_hint(cfg->states, cfg->state_count)
                        ? MOS_HSM_F_COMPOSITE_HINT
                        : 0u;
#if MOS_ENABLE_HSM_HISTORY
    /* 历史参数已在临界区外完成校验，此处必定成功绑定并清零历史槽。 */
    (void)mos_hsm_hist_bind(&ao->hsm, cfg->hist, cfg->hist_len);
#endif
    ao->queue.buf = cfg->queue_buf;
    ao->queue.size = cfg->queue_size;
    ao->queue.head = 0u;
    ao->queue.tail = 0u;
    ao->queue.count = 0u;
    ao->name = cfg->name;
    ao->user = cfg->user;
    ao->prio = cfg->prio;
    ao->pthre = pthre;
    ao->q_high_water = 0u;
    ao->flags = 0u;
#if MOS_AO_MAX_COMP
    memset(ao->comps, 0, sizeof(ao->comps));
#endif
    mos_priv_aos[ao->prio] = ao;
    s_ao_count++;
    mos_critical_exit_restore(key);
    return true;
}

static void priv_ao_drain(mos_ao_t *ao);

/* 启动一个 AO：主 HSM 优先，其后按组件注册顺序启动尚未启动的 HSM。 */
bool mos_ao_start(mos_ao_t *ao)
{
    mos_sched_status_t lock;
    mos_crit_token_t key;
    bool ok = true;

    if(!mos_priv_ao_registered(ao) || priv_task_api_in_isr())
    {
        return false;
    }
    /* 持最高调度锁：PREEMPT 下 ENTRY/INIT 里的 post 不会在半启动状态激活任何 AO。
     * 启动标记在 ENTRY 链之前置位：ENTRY/INIT 里给自己 post、装载定时器要能成功。 */
    lock = mos_sched_lock(MOS_MAX_AO);
    key = mos_critical_enter_save();
    ao->flags |= MOS_AO_F_STARTED;
    mos_critical_exit_restore(key);
    if((ao->hsm.flags & MOS_HSM_F_STARTED) == 0u)
    {
        ok = mos_hsm_start(ao, &ao->hsm);
    }
    if(!ok)
    {
        /* 主 HSM 都没起来，组件不再启动；撤销启动标记，并把 ENTRY 链期间
         * 已入队/已装载的事件交给 mos_on_discard，不留到下次启动。 */
        key = mos_critical_enter_save();
        ao->flags &= (uint8_t)~MOS_AO_F_STARTED;
        mos_priv_ready_set &= ~priv_prio_bit(ao->prio);
        mos_critical_exit_restore(key);
        priv_ao_drain(ao);
        mos_sched_unlock(lock);
        return false;
    }
#if MOS_AO_MAX_COMP
    {
        uint8_t i;

        for(i = 0u; i < MOS_AO_MAX_COMP; i++)
        {
            mos_hsm_t *comp = ao->comps[i];

            if(comp == NULL)
            {
                break;
            }
            if((comp->flags & MOS_HSM_F_STARTED) == 0u)
            {
                ok = mos_hsm_start(ao, comp) && ok;
            }
        }
    }
#endif
    mos_sched_unlock(lock);
    return ok;
}

/* 检查主 HSM 与任一组件是否正处于同步回调/事件派发中。 */
static bool priv_ao_dispatching(const mos_ao_t *ao)
{
    if((ao->hsm.flags & MOS_HSM_F_DISPATCHING) != 0u)
    {
        return true;
    }
#if MOS_AO_MAX_COMP
    {
        uint8_t i;

        for(i = 0u; i < MOS_AO_MAX_COMP; i++)
        {
            mos_hsm_t *comp = ao->comps[i];

            if(comp == NULL)
            {
                break;
            }
            if((comp->flags & MOS_HSM_F_DISPATCHING) != 0u)
            {
                return true;
            }
        }
    }
#endif
    return false;
}

/* 退出 HSM 后统一清空 AO 的内核队列资源，注册和高水位仍保留。 */
bool mos_ao_stop(mos_ao_t *ao)
{
    mos_sched_status_t lock;
    mos_crit_token_t key;
    uint32_t bit;

    if(!mos_priv_ao_registered(ao) || priv_task_api_in_isr())
    {
        return false;
    }

    /* 禁止在该 AO 自身任一 HSM 派发中停止：否则 EXIT 链会在本 AO 的 handler
     * 内部重入执行，返回后 handler 面对的是已停止的 HSM。
     * 调度锁保证 EXIT 链期间不会有更高优先级 AO 插进来观察到半停止状态。 */
    lock = mos_sched_lock(MOS_MAX_AO);
    if(priv_ao_dispatching(ao))
    {
        mos_sched_unlock(lock);
        return false;
    }

    /* 先关入口：清启动标记、就绪位和订阅。此后任何投递/装载/发布到本 AO
     * 都返回失败（EXIT 回调里给自己 post 也一样），队列和定时器只减不增。 */
    key = mos_critical_enter_save();
    ao->flags &= (uint8_t)~MOS_AO_F_STARTED;
    bit = priv_prio_bit(ao->prio);
    mos_priv_ready_set &= ~bit;
#if MOS_ENABLE_PUBSUB
    {
        uint8_t topic;

        for(topic = 0u; topic < MOS_TOPIC_MAX; topic++)
        {
            s_subs[topic] &= ~bit;
        }
    }
#endif
    mos_critical_exit_restore(key);

#if MOS_AO_MAX_COMP
    {
        uint8_t i = mos_ao_comp_count(ao);

        while(i != 0u)
        {
            i--;
            mos_priv_hsm_stop(ao, ao->comps[i]);
        }
    }
#endif
    mos_priv_hsm_stop(ao, &ao->hsm);

    priv_ao_drain(ao);
    mos_sched_unlock(lock);
    return true;
}

/* 丢弃 AO 残留的队列事件和已装载定时器，逐个交给 mos_on_discard。
 * 前提：启动标记已清，不会再有新事件入队或装载，所以每次只持锁取一个，
 * 钩子在临界区外执行，可在其中释放 ref 等资源。 */
static void priv_ao_drain(mos_ao_t *ao)
{
    mos_crit_token_t key;
    mos_evt_t evt;
    bool found;

    do
    {
        key = mos_critical_enter_save();
        found = (ao->queue.count != 0u);
        if(found)
        {
            priv_queue_pop(&ao->queue, &evt);
        }
        else
        {
            /* 已空：环形下标归零，重启后从缓冲区起点开始，便于调试观察。 */
            ao->queue.head = 0u;
            ao->queue.tail = 0u;
        }
        mos_critical_exit_restore(key);
        if(found)
        {
            mos_on_discard(ao, &evt);
        }
    } while(found);

    do
    {
        uint8_t timer;

        found = false;
        key = mos_critical_enter_save();
        for(timer = s_timer_head; timer != MOS_TIMER_INDEX_NONE; timer = s_timers[timer].next)
        {
            if(s_timers[timer].evt.dst == ao->prio)
            {
                evt = s_timers[timer].evt;
                priv_timer_unlink_armed(timer);
                priv_timer_free_push(timer);
                found = true;
                break;
            }
        }
        mos_critical_exit_restore(key);
        if(found)
        {
            mos_on_discard(ao, &evt);
        }
    } while(found);
}

/* 启动全部未启动的 AO：PREEMPT 持调度锁，期间不分发事件，启动完成后解锁并按需激活。 */
bool mos_start(void)
{
    mos_sched_status_t lock;
    mos_crit_token_t key;
    bool ok = true;
    uint8_t prio;

    if(priv_task_api_in_isr())
    {
        return false;
    }
    /* 先给本批全部 AO 置启动标记，再按优先级从高到低执行 ENTRY/INIT：
     * 否则高优先级 AO 在 ENTRY 里给尚未轮到的低优先级 AO 投递会被拒绝。
     * 持调度锁，期间事件只入队不分发；启动失败的 AO 会撤销自己的标记。 */
    lock = mos_sched_lock(MOS_MAX_AO);
    key = mos_critical_enter_save();
    for(prio = MOS_MAX_AO; prio != 0u; prio--)
    {
        if(mos_priv_aos[prio] != NULL)
        {
            mos_priv_aos[prio]->flags |= MOS_AO_F_STARTED;
        }
    }
    mos_critical_exit_restore(key);
    for(prio = MOS_MAX_AO; prio != 0u; prio--)
    {
        mos_ao_t *ao = mos_priv_aos[prio];

        if(ao != NULL)
        {
            ok = mos_ao_start(ao) && ok;
        }
    }
    mos_sched_unlock(lock);
    return ok;
}

#if MOS_AO_MAX_COMP
/* 见 mos.h：查重、校验状态表与占槽在同一临界区内完成；AO 已启动则持调度锁立即启动组件。 */
static bool priv_comp_init(mos_ao_t *ao, mos_hsm_t *comp,
                           const mos_state_t *states, uint8_t state_count,
                           uint8_t initial, uint8_t *hist, uint8_t hist_len)
{
    mos_crit_token_t key;
    mos_hsm_t **slot = NULL;
    uint8_t i;

    if(!mos_priv_ao_registered(ao) || (comp == NULL) || (comp == &ao->hsm))
    {
        return false;
    }
#if MOS_ENABLE_HSM_HISTORY
    if(!mos_priv_hsm_hist_args_valid(state_count, hist, hist_len))
    {
        return false;
    }
#else
    (void)hist;
    (void)hist_len;
#endif

    /* 槽表为 NULL 结尾的紧凑数组：查重、找空槽、状态表校验、历史绑定与占槽
     * 在同一临界区内完成；任一步失败均不写入 *slot，避免留下僵尸槽位。 */
    key = mos_critical_enter_save();
    for(i = 0u; i < MOS_AO_MAX_COMP; i++)
    {
        if(ao->comps[i] == comp)
        {
            mos_critical_exit_restore(key);
            return false;
        }
        if((slot == NULL) && (ao->comps[i] == NULL))
        {
            slot = &ao->comps[i];
        }
    }
    if((slot == NULL) || !mos_hsm_init(comp, states, state_count, initial))
    {
        mos_critical_exit_restore(key);
        return false;
    }
#if MOS_ENABLE_HSM_HISTORY
    if(!mos_hsm_hist_bind(comp, hist, hist_len))
    {
        mos_critical_exit_restore(key);
        return false;
    }
#endif
    *slot = comp;
    mos_critical_exit_restore(key);

    /* AO 已启动（含容器自身回调内）则立即执行组件 ENTRY/INIT 链；
     * 未启动则由 mos_start() 在主 HSM 之后统一启动。
     * 与 mos_start() 一致持调度锁：ENTRY/INIT 链期间不分发事件，
     * 防止组件半启动状态被并发 post 触发的调度命中。 */
    if((ao->hsm.flags & MOS_HSM_F_STARTED) != 0u)
    {
        mos_sched_status_t lock = mos_sched_lock(MOS_MAX_AO);
        bool ok = mos_hsm_start(ao, comp);

        mos_sched_unlock(lock);
        return ok;
    }
    return true;
}

bool mos_ao_comp_init(mos_ao_t *ao, mos_hsm_t *comp, const mos_state_t *states,
                      uint8_t state_count, uint8_t initial)
{
    return priv_comp_init(ao, comp, states, state_count, initial, NULL, 0u);
}

#if MOS_ENABLE_HSM_HISTORY
bool mos_ao_comp_init_hist(mos_ao_t *ao, mos_hsm_t *comp,
                           const mos_state_t *states, uint8_t state_count,
                           uint8_t initial, uint8_t *hist, uint8_t hist_len)
{
    return priv_comp_init(ao, comp, states, state_count, initial, hist, hist_len);
}
#endif

/* 见 mos.h：按注册顺序逐个派发；NULL 槽即表尾，未启动组件由 mos_hsm_dispatch 跳过。 */
void mos_ao_comp_dispatch(mos_ao_t *ao, const mos_evt_t *evt)
{
    uint8_t i;

    if((ao == NULL) || (evt == NULL))
    {
        return;
    }
    for(i = 0u; i < MOS_AO_MAX_COMP; i++)
    {
        mos_hsm_t *comp = ao->comps[i];

        if(comp == NULL)
        {
            break;
        }
        mos_hsm_dispatch(ao, comp, evt);
    }
}

/* 见 mos.h：组件槽为 NULL 结尾的紧凑数组，首个空槽下标即注册数。 */
uint8_t mos_ao_comp_count(const mos_ao_t *ao)
{
    uint8_t n = 0u;

    if(ao == NULL)
    {
        return 0u;
    }
    while((n < MOS_AO_MAX_COMP) && (ao->comps[n] != NULL))
    {
        n++;
    }
    return n;
}
#endif /* MOS_AO_MAX_COMP */

/*====================================================================
 *  投递
 *==================================================================== */

/* 一次填齐载荷与信封：dst 由调用方给出，src 由投递上下文 / 当前 AO 决定。 */
static void priv_make_evt(mos_evt_t *evt, mos_ao_id_t dst, mos_sig_t sig,
                          uint32_t arg, void *ptr, mos_priv_ctx_t ctx)
{
    const mos_ao_t *cur = mos_current_ao();

    evt->sig = sig;
    evt->arg = arg;
    evt->ptr = ptr;
    evt->dst = dst;
    if(ctx == MOS_CTX_ISR)
    {
        evt->src = MOS_AO_ISR;
    }
    else
    {
        evt->src = (cur != NULL) ? cur->prio : MOS_AO_INVALID;
    }
}

/* 入队成功后的收尾（调用方持锁）：更新高水位、置就绪位、计数。
 * 能走到这里的 AO 已置启动标记；但主 HSM 可能还在 ENTRY/INIT 链中（启动期间
 * 给自己或其他 AO 投递），此时只入队不置就绪位，由 mos_priv_ao_started 补置。 */
static void priv_committed(mos_ao_t *ao)
{
    if(ao->queue.count > ao->q_high_water)
    {
        ao->q_high_water = ao->queue.count;
    }
    if((ao->hsm.flags & MOS_HSM_F_STARTED) != 0u)
    {
        mos_priv_ready_set |= priv_prio_bit(ao->prio);
    }
    MOS_STATS_INC(post_ok_count);
}

/* 已在临界区内的入队。tick 到期处理等持锁路径直接调用，避免中途开中断。 */
static bool priv_post_unlocked(mos_ao_t *ao, const mos_evt_t *evt, mos_priv_ctx_t ctx)
{
    bool ok = priv_queue_push(&ao->queue, evt);

    if(ok)
    {
        priv_committed(ao);
    }
    else
    {
        MOS_STATS_INC(post_fail_count);
        priv_stats_note_overflow(ao, evt, ctx);
    }
    return ok;
}

/* 任务上下文投递：入队后写 trace，PREEMPT 下随后可能立即激活更高优先级 AO。 */
bool mos_post(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr)
{
    mos_crit_token_t key;
    mos_evt_t copy;
    bool ok;

    if(!priv_sig_is_user(sig) || !mos_priv_ao_registered(ao) || priv_task_api_in_isr())
    {
        return false;
    }

    /* 组装事件放在临界区外，缩短关中断时间；trace/overflow 钩子同样在临界区外，
     * kick 必须在开中断之后，PREEMPT 下它可能同步运行更高优先级 AO。
     * 启动标记必须在临界区内检查，与 mos_ao_stop 清标记互斥。 */
    priv_make_evt(&copy, ao->prio, sig, arg, ptr, MOS_CTX_TASK);
    key = mos_critical_enter_save();
    if(!priv_ao_accepting(ao))
    {
        priv_note_rejected();
        mos_critical_exit_restore(key);
        return false;
    }
    ok = priv_post_unlocked(ao, &copy, MOS_CTX_TASK);
    mos_critical_exit_restore(key);
    if(ok)
    {
        MOS_TRACE_POST(ao, &copy);
        mos_priv_sched_kick();
    }
    else
    {
        mos_on_overflow(ao, &copy);
    }
    return ok;
}

/* ISR 投递：只入队、置就绪位和统计，不调用 trace/overflow hook，避免把重活带进中断。 */
bool mos_post_isr(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr)
{
    mos_crit_token_t key;
    mos_evt_t copy;
    bool ok = false;

    if(!priv_sig_is_user(sig) || !mos_priv_ao_registered(ao))
    {
        return false;
    }

    key = mos_critical_enter_save();
    if(!mos_priv_isr_post_ok())
    {
        MOS_ASSERT(false);
    }
    else if(!priv_ao_accepting(ao))
    {
        priv_note_rejected();
    }
    else
    {
        priv_make_evt(&copy, ao->prio, sig, arg, ptr, MOS_CTX_ISR);
        ok = priv_post_unlocked(ao, &copy, MOS_CTX_ISR);
    }
    mos_critical_exit_restore(key);
    return ok;
}

typedef enum
{
    PRIV_LATEST_INVALID = 0u, /* 参数非法（未注册/非用户 sig/断言路径） */
    PRIV_LATEST_STOPPED,      /* AO 未启动，拒绝投递 */
    PRIV_LATEST_UPDATED,      /* 队列里已有同 sig，就地覆盖 */
    PRIV_LATEST_ENQUEUED,     /* 无同 sig，新入队成功 */
    PRIV_LATEST_FULL          /* 需入队但队列满 */
} priv_latest_result_t;

/* 最新值查找/覆盖与必要时入队处于同一个临界区。 */
static priv_latest_result_t priv_post_latest(mos_ao_t *ao, mos_sig_t sig,
                                             uint32_t arg, void *ptr,
                                             mos_priv_ctx_t ctx,
                                             mos_evt_t *evt_out)
{
    mos_crit_token_t key;
    mos_evt_t copy;
    uint8_t index;
    priv_latest_result_t result;

    if(!priv_sig_is_user(sig) || !mos_priv_ao_registered(ao))
    {
        return PRIV_LATEST_INVALID;
    }

    key = mos_critical_enter_save();
    if((ctx == MOS_CTX_ISR) && !mos_priv_isr_post_ok())
    {
        MOS_ASSERT(false);
        mos_critical_exit_restore(key);
        return PRIV_LATEST_INVALID;
    }
    if(!priv_ao_accepting(ao))
    {
        priv_note_rejected();
        mos_critical_exit_restore(key);
        return PRIV_LATEST_STOPPED;
    }
    priv_make_evt(&copy, ao->prio, sig, arg, ptr, ctx);

    /* 查找和覆盖/入队在同一临界区，防止“查到后被消费者取走”导致丢更新。
     * 覆盖 arg/ptr/src（src 反映最新一次投递者），保留队列位置；
     * 被覆盖的旧 ptr 由调用方负责回收。 */
    if(priv_queue_find_sig(&ao->queue, sig, &index))
    {
        ao->queue.buf[index].arg = arg;
        ao->queue.buf[index].ptr = ptr;
        ao->queue.buf[index].src = copy.src;
        mos_critical_exit_restore(key);
        return PRIV_LATEST_UPDATED;
    }

    result = priv_post_unlocked(ao, &copy, ctx) ?
             PRIV_LATEST_ENQUEUED : PRIV_LATEST_FULL;
    if(evt_out != NULL)
    {
        *evt_out = copy;
    }
    mos_critical_exit_restore(key);
    return result;
}

/* 任务上下文最新值投递：只有新增入队才 trace 并 kick。 */
bool mos_post_latest(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr)
{
    mos_evt_t evt;
    priv_latest_result_t result;

    if(priv_task_api_in_isr())
    {
        return false;
    }
    result = priv_post_latest(ao, sig, arg, ptr, MOS_CTX_TASK, &evt);

    if(result == PRIV_LATEST_ENQUEUED)
    {
        MOS_TRACE_POST(ao, &evt);
        mos_priv_sched_kick();
    }
    else if(result == PRIV_LATEST_FULL)
    {
        mos_on_overflow(ao, &evt);
    }
    return (result == PRIV_LATEST_UPDATED) || (result == PRIV_LATEST_ENQUEUED);
}

/* ISR 最新值投递：复用普通 ISR 投递的上下文校验，不执行慢钩子。 */
bool mos_post_latest_isr(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr)
{
    priv_latest_result_t result =
        priv_post_latest(ao, sig, arg, ptr, MOS_CTX_ISR, NULL);

    return (result == PRIV_LATEST_UPDATED) || (result == PRIV_LATEST_ENQUEUED);
}

/* ISR 去重通知：查找与入队必须处于同一临界区，避免检查后被任务取走。 */
bool mos_notify_isr_once(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr)
{
    mos_crit_token_t key;
    mos_evt_t copy;
    uint8_t index;
    bool ok = false;

    if(!priv_sig_is_user(sig) || !mos_priv_ao_registered(ao))
    {
        return false;
    }

    key = mos_critical_enter_save();
    if(!mos_priv_isr_post_ok())
    {
        MOS_ASSERT(false);
    }
    else if(!priv_ao_accepting(ao))
    {
        priv_note_rejected();
    }
    else if(priv_queue_find_sig(&ao->queue, sig, &index))
    {
        ok = true;
    }
    else
    {
        priv_make_evt(&copy, ao->prio, sig, arg, ptr, MOS_CTX_ISR);
        ok = priv_post_unlocked(ao, &copy, MOS_CTX_ISR);
    }
    mos_critical_exit_restore(key);
    return ok;
}

/* 在短临界区内找到队列中第一个匹配 sig 的事件，经回调只更新其 arg/ptr 载荷；
 * 不包含已取出正在 dispatch 的事件；回调必须常数时间、不得调用任何 MOS API。 */
bool mos_queue_update_first(mos_ao_t *ao, mos_sig_t sig,
                            mos_evt_update_fn_t update, void *ctx)
{
    mos_crit_token_t key;
    mos_evt_t copy;
    uint8_t index;

    if(!priv_sig_is_user(sig) || !mos_priv_ao_registered(ao) || (update == NULL))
    {
        return false;
    }

    key = mos_critical_enter_save();
    if(!priv_queue_find_sig(&ao->queue, sig, &index))
    {
        mos_critical_exit_restore(key);
        return false;
    }

    /* 回调拿的是副本，只写回 arg/ptr：回调不能改 sig/src/dst 破坏队列语义。 */
    copy = ao->queue.buf[index];
    update(&copy, ctx);
    ao->queue.buf[index].arg = copy.arg;
    ao->queue.buf[index].ptr = copy.ptr;
    mos_critical_exit_restore(key);
    return true;
}

/* 读取 AO 队列历史最高占用；单字节读取天然原子，无需临界区。 */
uint8_t mos_queue_high_water(const mos_ao_t *ao)
{
    return mos_priv_ao_registered(ao) ? ao->q_high_water : 0u;
}

/*====================================================================
 *  订阅 / 发布
 *==================================================================== */

#if MOS_ENABLE_PUBSUB
/* 订阅：置位 topic 订阅位图中本 AO 的位。 */
bool mos_subscribe(mos_ao_t *ao, uint8_t topic)
{
    mos_crit_token_t key;

    if(!mos_priv_ao_registered(ao) || (topic >= MOS_TOPIC_MAX))
    {
        return false;
    }

    key = mos_critical_enter_save();
    s_subs[topic] |= priv_prio_bit(ao->prio);
    mos_critical_exit_restore(key);
    return true;
}

/* 取消订阅：清除 topic 订阅位图中本 AO 的位，不动已入队事件。 */
bool mos_unsubscribe(mos_ao_t *ao, uint8_t topic)
{
    mos_crit_token_t key;

    if(!mos_priv_ao_registered(ao) || (topic >= MOS_TOPIC_MAX))
    {
        return false;
    }

    key = mos_critical_enter_save();
    s_subs[topic] &= ~priv_prio_bit(ao->prio);
    mos_critical_exit_restore(key);
    return true;
}

/* 广播事件：在同一临界区内完成订阅者快照、容量预检、引用获取和统一入队。
 * 任一目标队列满时全部不投递，避免重试造成部分订阅者收到重复事件；
 * 只访问订阅位图中的优先级，并保持原来的 prio 升序。
 * trace hook 与 PREEMPT 激活保持在临界区外，避免日志扩展拉长关中断时间。 */
bool mos_priv_publish_managed(uint8_t topic, mos_sig_t sig, uint32_t arg, void *ptr,
                              mos_priv_payload_acquire_fn_t acquire,
                              mos_priv_payload_release_fn_t release)
{
    mos_crit_token_t key;
    mos_evt_t payload;
    mos_evt_t copy;
    mos_ao_t *full_ao = NULL;
    bool stopped = false;
    uint32_t subs;
    uint8_t target_count = 0u;
    uint8_t retained_count = 0u;
    bool retain_failed = false;
    uint8_t prio;
    uint32_t scan;
    uint32_t bit;

    if(!priv_sig_is_user(sig) || (topic >= MOS_TOPIC_MAX) ||
       ((acquire == NULL) != (release == NULL)) || priv_task_api_in_isr())
    {
        return false;
    }

    priv_make_evt(&payload, MOS_AO_INVALID, sig, arg, ptr, MOS_CTX_TASK);

    key = mos_critical_enter_save();
    subs = s_subs[topic];
    for(scan = subs; scan != 0u; scan &= scan - 1u)
    {
        /* scan & -scan 取最低置位，scan &= scan-1 清最低置位：只遍历订阅者，
         * 并按 prio 升序。订阅位只会由已注册 AO 设置，所以 aos[prio] 必不为 NULL。 */
        bit = scan & (0u - scan);
        prio = (uint8_t)(MOS_PORT_MSB32(bit) + 1u);
        target_count++;
        /* 订阅者可在启动前订阅；未启动的订阅者同样让整次发布失败（全有或全无）。 */
        if(!priv_ao_accepting(mos_priv_aos[prio]))
        {
            stopped = true;
            priv_note_rejected();
            break;
        }
        if(mos_priv_aos[prio]->queue.count == mos_priv_aos[prio]->queue.size)
        {
            full_ao = mos_priv_aos[prio];
            MOS_STATS_INC(post_fail_count);
            priv_stats_note_overflow(full_ao, &payload, MOS_CTX_TASK);
            break;
        }
    }

    /* 预检通过后再逐个 acquire：任何一个失败就把已拿到的引用全部还回去，
     * 保证“要么每个订阅者各持一份引用并入队，要么谁都不持有”。
     * 预检与入队在同一临界区，中间队列不会变满，所以下面的 push 必然成功。 */
    if((full_ao == NULL) && !stopped && (acquire != NULL))
    {
        for(; retained_count < target_count; retained_count++)
        {
            if(!acquire(ptr))
            {
                retain_failed = true;
                MOS_STATS_INC(post_fail_count);
                break;
            }
        }
    }

    if((full_ao == NULL) && !stopped && !retain_failed)
    {
        for(scan = subs; scan != 0u; scan &= scan - 1u)
        {
            bit = scan & (0u - scan);
            prio = (uint8_t)(MOS_PORT_MSB32(bit) + 1u);
            copy = payload;
            copy.dst = prio;
            (void)priv_queue_push(&mos_priv_aos[prio]->queue, &copy);
            priv_committed(mos_priv_aos[prio]);
        }
    }
    mos_critical_exit_restore(key);

    /* 引用获取失败时在临界区外回滚 release，避免归零终结器/堆释放在关中断下执行。 */
    while(retain_failed && (retained_count != 0u))
    {
        retained_count--;
        if(release != NULL)
        {
            release(ptr);
        }
    }

    if(full_ao != NULL)
    {
        mos_on_overflow(full_ao, &payload);
        return false;
    }
    if(stopped || retain_failed)
    {
        return false;
    }

    /* 用临界区内取到的 subs 快照做 trace，而不是重新读 s_subs，
     * 与实际入队的目标集合保持一致。 */
    for(scan = subs; scan != 0u; scan &= scan - 1u)
    {
        bit = scan & (0u - scan);
        prio = (uint8_t)(MOS_PORT_MSB32(bit) + 1u);
        copy = payload;
        copy.dst = prio;
        MOS_TRACE_POST(mos_priv_aos[prio], &copy);
    }
    mos_priv_sched_kick();
    return true;
}

/* 尽力广播：成功目标照常入队，满队目标在临界区外逐个报告。 */
uint32_t mos_publish_best_effort(uint8_t topic, mos_sig_t sig, uint32_t arg, void *ptr)
{
    mos_crit_token_t key;
    mos_evt_t payload;
    mos_evt_t copy;
    uint32_t subs;
    uint32_t delivered = 0u;
    uint32_t skipped = 0u;
    uint32_t scan;
    uint32_t bit;

    if(!priv_sig_is_user(sig) || (topic >= MOS_TOPIC_MAX) || priv_task_api_in_isr())
    {
        return 0u;
    }

    priv_make_evt(&payload, MOS_AO_INVALID, sig, arg, ptr, MOS_CTX_TASK);
    key = mos_critical_enter_save();
    subs = s_subs[topic];
    for(scan = subs; scan != 0u; scan &= scan - 1u)
    {
        uint8_t prio;
        mos_ao_t *ao;

        bit = scan & (0u - scan);
        prio = (uint8_t)(MOS_PORT_MSB32(bit) + 1u);
        ao = mos_priv_aos[prio];
        copy = payload;
        copy.dst = prio;
        if(!priv_ao_accepting(ao))
        {
            /* 未启动订阅者：不在返回位图里，计失败并置故障位，不算满队。 */
            priv_note_rejected();
        }
        else if(priv_post_unlocked(ao, &copy, MOS_CTX_TASK))
        {
            delivered |= bit;
        }
        else
        {
            skipped |= bit;
        }
    }
    mos_critical_exit_restore(key);

    for(scan = subs; scan != 0u; scan &= scan - 1u)
    {
        uint8_t prio;

        bit = scan & (0u - scan);
        prio = (uint8_t)(MOS_PORT_MSB32(bit) + 1u);
        copy = payload;
        copy.dst = prio;
        if((delivered & bit) != 0u)
        {
            MOS_TRACE_POST(mos_priv_aos[prio], &copy);
        }
        else if((skipped & bit) != 0u)
        {
            mos_on_overflow(mos_priv_aos[prio], &copy);
        }
    }
    if(delivered != 0u)
    {
        mos_priv_sched_kick();
    }
    return delivered;
}

/* 普通广播：不带引用计数托管。 */
bool mos_publish(uint8_t topic, mos_sig_t sig, uint32_t arg, void *ptr)
{
    return mos_priv_publish_managed(topic, sig, arg, ptr, NULL, NULL);
}
#endif

/*====================================================================
 *  软件定时器
 *==================================================================== */

/* 句柄低字节直接定位槽；高位代际避免槽复用后误命中旧句柄。 */
static mos_timer_id_t priv_timer_make_id(uint8_t slot, const mos_timer_t *t)
{
    return (mos_timer_id_t)(((uint32_t)t->gen << 8) | ((uint32_t)slot + 1u));
}

/* 从已装载链表摘除一个槽；调用方持锁且槽当前为 ARMED。 */
static void priv_timer_unlink_armed(uint8_t slot)
{
    mos_timer_t *t = &s_timers[slot];

    /* prev==NONE 说明是链表头。只能用于 ARMED 槽：空闲槽的 prev 恒为 NONE，
     * 误调会把 s_timer_head 改到空闲链表上。 */
    if(t->prev == MOS_TIMER_INDEX_NONE)
    {
        s_timer_head = t->next;
    }
    else
    {
        s_timers[t->prev].next = t->next;
    }
    if(t->next != MOS_TIMER_INDEX_NONE)
    {
        s_timers[t->next].prev = t->prev;
    }
    t->next = MOS_TIMER_INDEX_NONE;
    t->prev = MOS_TIMER_INDEX_NONE;
    s_timer_armed_count--;
}

/* 按 deadline 升序插入；相同期限插在已有节点之后，保持装载 FIFO。 */
static void priv_timer_insert_armed(uint8_t slot)
{
    mos_timer_t *t = &s_timers[slot];
    uint8_t prev = MOS_TIMER_INDEX_NONE;
    uint8_t next = s_timer_head;

    /* 用有符号差比较而不是直接比较 deadline，才能跨 32 位回绕正确排序；
     * 前提是链表内任意两个 deadline 相差小于 2^31，由 MOS_MAX_DELAY_MS 保证。
     * >= 0 使相同期限插在已有节点之后，同期限按装载顺序触发。O(n) 插入，持锁执行。 */
    while((next != MOS_TIMER_INDEX_NONE) &&
          ((int32_t)(t->deadline - s_now_ms) >=
           (int32_t)(s_timers[next].deadline - s_now_ms)))
    {
        prev = next;
        next = s_timers[next].next;
    }

    t->prev = prev;
    t->next = next;
    if(prev == MOS_TIMER_INDEX_NONE)
    {
        s_timer_head = slot;
    }
    else
    {
        s_timers[prev].next = slot;
    }
    if(next != MOS_TIMER_INDEX_NONE)
    {
        s_timers[next].prev = slot;
    }
    s_timer_armed_count++;
}

/* 立即回收到空闲链表；保留 gen 供下一次装载生成新句柄。 */
static void priv_timer_free_push(uint8_t slot)
{
    mos_timer_t *t = &s_timers[slot];

    /* 回收时清掉 evt：防止空闲槽里残留的 ptr 被误认为仍被持有。
     * 不清 gen：下次装载在此基础上 +1，旧句柄才会失配。
     * 头插（LIFO），刚释放的槽最先被复用，16 位句柄下会加快代际回绕。 */
    t->used = MOS_TIMER_STATE_FREE;
    t->deadline = 0u;
#if MOS_ENABLE_TIMER_PERIODIC
    t->period = 0u;
#endif
    memset(&t->evt, 0, sizeof(t->evt));
    t->prev = MOS_TIMER_INDEX_NONE;
    t->next = s_timer_free;
    s_timer_free = slot;
}

/* 装载时写 dst/src，tick 入队沿用槽内副本。 */
static mos_timer_id_t priv_post_timer(mos_ao_t *ao, uint32_t delay_ms,
                                      uint32_t period_ms, mos_sig_t sig,
                                      uint32_t arg, void *ptr)
{
    mos_crit_token_t key;
    mos_evt_t copy;
    uint8_t slot;
    mos_timer_t *t;
    mos_timer_id_t id;
    mos_priv_ctx_t ctx;

    if(!priv_sig_is_user(sig) || !mos_priv_ao_registered(ao) ||
       (delay_ms > MOS_MAX_DELAY_MS))
    {
        return 0u;
    }

    /* delay_ms 上限为 2^31-1：保证 deadline 与 now 的有符号差不会溢出，
     * 回绕比较才成立。delay_ms=0 会在下一次 tick_advance 时投递，不会同步投递。 */
    key = mos_critical_enter_save();
    ctx = mos_priv_ctx_now();
    priv_make_evt(&copy, ao->prio, sig, arg, ptr, ctx);
    if(!priv_ao_accepting(ao))
    {
        priv_note_rejected();
        mos_critical_exit_restore(key);
        return 0u;
    }
    if(s_timer_free != MOS_TIMER_INDEX_NONE)
    {
        slot = s_timer_free;
        t = &s_timers[slot];
        s_timer_free = t->next;
        /* gen 回绕到 0 也没问题：句柄低字节 slot+1 >= 1，句柄永远不会是 0（0 表示失败）。 */
        t->gen = (mos_timer_id_t)(((uint32_t)t->gen + 1u) & MOS_TIMER_GEN_MASK);
        t->used = MOS_TIMER_STATE_ARMED;
        t->deadline = s_now_ms + delay_ms;
#if MOS_ENABLE_TIMER_PERIODIC
        t->period = period_ms;
#else
        (void)period_ms;
#endif
        t->evt = copy;
        t->next = MOS_TIMER_INDEX_NONE;
        t->prev = MOS_TIMER_INDEX_NONE;
        priv_timer_insert_armed(slot);
        id = priv_timer_make_id(slot, t);
        MOS_STATS_INC(timer_arm_count);
        mos_critical_exit_restore(key);
        return id;
    }

    /* 槽耗尽：单独的故障位，不算目标 AO 的队列溢出。调用方从返回 0 得知失败；
     * 任务上下文再调 overflow 钩子，ISR 中与 mos_post_isr 一致不调慢钩子。 */
    MOS_STATS_INC(post_fail_count);
    priv_fault(MOS_FAULT_TIMER_EXHAUSTED);
    if(ctx == MOS_CTX_ISR)
    {
        MOS_STATS_INC(isr_overflow_count);
    }
    mos_critical_exit_restore(key);
    if(ctx != MOS_CTX_ISR)
    {
        mos_on_overflow(ao, &copy);
    }
    return 0u;
}

mos_timer_id_t mos_post_later(mos_ao_t *ao, uint32_t delay_ms, mos_sig_t sig,
                              uint32_t arg, void *ptr)
{
    return priv_post_timer(ao, delay_ms, 0u, sig, arg, ptr);
}

#if MOS_ENABLE_TIMER_PERIODIC
mos_timer_id_t mos_post_every(mos_ao_t *ao, uint32_t first_ms, uint32_t period_ms,
                              mos_sig_t sig, uint32_t arg, void *ptr)
{
    if((period_ms == 0u) || (period_ms > MOS_MAX_DELAY_MS))
    {
        return 0u;
    }
    return priv_post_timer(ao, first_ms, period_ms, sig, arg, ptr);
}
#endif

/* 句柄低字节定位槽；仅仍在已装载链表中的定时器可取消。 */
bool mos_time_cancel(mos_timer_id_t timer_id)
{
    mos_crit_token_t key;
    uint8_t slot_id;
    uint8_t slot;
    mos_timer_t *t;

    if(timer_id == 0u)
    {
        return false;
    }

    /* 先用低字节定位槽，再在临界区内比对完整句柄（含代际）：槽已被释放或
     * 复用给别的定时器时取消失败，不会误删。只有 ARMED 槽可取消，
     * 已到期并入队的事件不受影响，需由 handler 自行忽略。 */
    slot_id = (uint8_t)(timer_id & 0xFFu);
    if((slot_id == 0u) || (slot_id > MOS_MAX_TIMERS))
    {
        return false;
    }
    slot = (uint8_t)(slot_id - 1u);
    key = mos_critical_enter_save();
    t = &s_timers[slot];
    if((t->used != MOS_TIMER_STATE_ARMED) ||
       (priv_timer_make_id(slot, t) != timer_id))
    {
        mos_critical_exit_restore(key);
        return false;
    }

    priv_timer_unlink_armed(slot);
    priv_timer_free_push(slot);
    MOS_STATS_INC(timer_cancel_count);
    mos_critical_exit_restore(key);
    return true;
}

#if MOS_ENABLE_TIMER_PERIODIC
/* 推进到严格晚于 now 的下一个相位点；漏拍不逐个补投。 */
static void priv_timer_period_advance(mos_timer_t *t, uint32_t now_ms)
{
    /* 固定相位：以原 deadline 为基准累加 period，而不是 now+period，长期不漂移。
     * 落后时一次跳过所有漏拍，只投递一拍。period*missed 不会溢出：
     * now-deadline < 2^31 且 period < 2^31，乘积 <= (now-deadline)+period < 2^32。
     * M0 无硬件除法，这里的除法在 tick 临界区内由软件库完成。 */
    uint32_t deadline = t->deadline + t->period;

    if((int32_t)(now_ms - deadline) >= 0)
    {
        uint32_t missed = (now_ms - deadline) / t->period + 1u;
        deadline += t->period * missed;
    }
    t->deadline = deadline;
}
#endif

/* 单个不超过半回绕范围的时钟块：持锁处理到期链表头，未到期时只比较一次。 */
static void priv_tick_advance_chunk(uint32_t elapsed_ms)
{
    mos_crit_token_t key;
    mos_priv_ctx_t ctx;
    uint32_t now_ms;

    key = mos_critical_enter_save();
    ctx = mos_priv_ctx_now();
    s_now_ms += elapsed_ms;
    now_ms = s_now_ms;

    while((s_timer_head != MOS_TIMER_INDEX_NONE) &&
          ((int32_t)(now_ms - s_timers[s_timer_head].deadline) >= 0))
    {
        uint8_t slot = s_timer_head;
        mos_timer_t *t = &s_timers[slot];
        mos_ao_t *dst = (t->evt.dst <= MOS_MAX_AO) ? mos_priv_aos[t->evt.dst] : NULL;
        mos_evt_t evt;
        bool posted;

        /* 目标未注册说明内存被踩或 mos_init 中途重置：断言暴露后丢弃该槽。 */
        if(dst == NULL)
        {
            MOS_ASSERT(false);
            priv_timer_unlink_armed(slot);
            priv_timer_free_push(slot);
            MOS_STATS_INC(timer_drop_count);
            priv_fault(MOS_FAULT_TIMER_ORPHAN);
            continue;
        }

        /* stop 清启动标记与 drain 摘定时器不在同一临界区：tick 可能在 ISR 中
         * 先看到该定时器。这不是内存错误，按 stop 的语义释放槽并交给
         * mos_on_discard（与 priv_ao_drain 一致），否则 evt.ptr 资源会泄漏。
         * tick 在 ISR 中时钩子也在 ISR 中，与 mos_on_overflow 同一约束。 */
        if(!priv_ao_accepting(dst))
        {
            evt = t->evt;
            priv_timer_unlink_armed(slot);
            priv_timer_free_push(slot);
            mos_critical_exit_restore(key);
            mos_on_discard(dst, &evt);
            key = mos_critical_enter_save();
            now_ms = s_now_ms;
            continue;
        }

        /* 投递的是槽内事件的副本：周期定时器下次还要用原事件。
         * ctx 取真实上下文：tick 在 SysTick ISR 中时，满队计入 ISR 溢出统计。 */
        evt = t->evt;
        posted = priv_post_unlocked(dst, &evt, ctx);
        priv_timer_unlink_armed(slot);
#if MOS_ENABLE_TIMER_PERIODIC
        if(t->period != 0u)
        {
            /* 周期定时器：无论是否投递成功都推进到下一个相位点，满队只丢这一拍。 */
            priv_timer_period_advance(t, now_ms);
            priv_timer_insert_armed(slot);
        }
        else
#endif
        {
            /* 一次性定时器：投递成功或失败都立即释放槽，不重试。 */
            priv_timer_free_push(slot);
        }

        if(posted)
        {
            MOS_STATS_INC(timer_fire_count);
            continue;
        }

        /* 满队丢弃：计数 + 故障位 + overflow 钩子，不在内核里补投。
         * 槽已处理完再开中断调钩子，钩子期间链表处于一致状态；开中断后链表可能
         * 被 ISR/cancel 修改，回来重新读 now 并从表头继续。tick 在 ISR 中时
         * 钩子也在 ISR 中执行，mos.h 要求它 ISR 安全。 */
        MOS_STATS_INC(timer_drop_count);
        priv_fault(MOS_FAULT_TIMER_DROP);
        mos_critical_exit_restore(key);
        mos_on_overflow(dst, &evt);
        key = mos_critical_enter_save();
        now_ms = s_now_ms;
    }

    mos_critical_exit_restore(key);
}

/* 长时间推进分块加锁，单次环绕比较始终落在半范围内；任务上下文在末尾统一激活（PREEMPT）。 */
void mos_tick_advance(uint32_t elapsed_ms)
{
    uint32_t remaining = elapsed_ms;

    do
    {
        /* 单块不超过 2^31-1：块内 now 与任一 deadline 的差都落在 int32 范围内，
         * 有符号比较不会把“早已过期”误判成“很久以后”。块之间开一次中断。
         * do-while 保证 elapsed_ms=0 时也会处理一次已到期的定时器。 */
        uint32_t chunk = (remaining > MOS_MAX_DELAY_MS) ? MOS_MAX_DELAY_MS : remaining;

        priv_tick_advance_chunk(chunk);
        remaining -= chunk;
    } while(remaining != 0u);
    mos_priv_sched_kick();
}

/*====================================================================
 *  defer / recall
 *==================================================================== */

#if MOS_ENABLE_DEFER
/* 初始化 defer 队列：绑定调用方提供的静态存储。 */
bool mos_defer_init(mos_defer_t *defer, mos_evt_t *queue_buf, uint8_t queue_size)
{
    if((defer == NULL) || (queue_buf == NULL) || (queue_size == 0u))
    {
        return false;
    }

    defer->queue.buf = queue_buf;
    defer->queue.size = queue_size;
    defer->queue.head = 0u;
    defer->queue.tail = 0u;
    defer->queue.count = 0u;
    return true;
}

/* 暂存事件到 defer 队列；队列满时计入统计并回调 on_overflow。 */
bool mos_defer(mos_ao_t *ao, mos_defer_t *defer, const mos_evt_t *evt)
{
    mos_crit_token_t key;
    bool ok;

    if(!mos_priv_ao_registered(ao) || (defer == NULL) || (evt == NULL) ||
       !priv_sig_is_user(evt->sig) || priv_task_api_in_isr())
    {
        return false;
    }

    key = mos_critical_enter_save();
    ok = priv_queue_push(&defer->queue, evt);
    if(!ok)
    {
        MOS_STATS_INC(post_fail_count);
        priv_stats_note_overflow(ao, evt, MOS_CTX_TASK);
    }
    mos_critical_exit_restore(key);

    if(!ok)
    {
        mos_on_overflow(ao, evt);
    }
    return ok;
}

/* 把最早暂存的事件头插回 AO 队列；AO 队列满时事件仍留在 defer 队列。 */
bool mos_recall(mos_ao_t *ao, mos_defer_t *defer)
{
    mos_crit_token_t key;
    mos_evt_t evt;
    mos_evt_t restore_evt;
    bool ok;

    if(!mos_priv_ao_registered(ao) || (defer == NULL) || priv_task_api_in_isr())
    {
        return false;
    }

    key = mos_critical_enter_save();
    if(defer->queue.count == 0u)
    {
        mos_critical_exit_restore(key);
        return false;
    }
    if(!priv_ao_accepting(ao))
    {
        /* 未启动：事件留在应用自有的 defer 队列里，返回失败由应用决定如何处理。 */
        priv_note_rejected();
        mos_critical_exit_restore(key);
        return false;
    }

    /* 头插回 AO 队列：被延后的事件比后来到达的普通事件先处理。
     * 失败时用头插把原事件放回 defer 队首，defer 内部顺序不变。
     * restore_evt 保留原 dst，放回 defer 的必须是原样事件。 */
    priv_queue_pop(&defer->queue, &evt);
    restore_evt = evt;
    evt.dst = ao->prio;
    ok = priv_queue_push_front(&ao->queue, &evt);
    if(ok)
    {
        priv_committed(ao);
    }
    else
    {
        MOS_STATS_INC(post_fail_count);
        priv_stats_note_overflow(ao, &evt, MOS_CTX_TASK);
        (void)priv_queue_push_front(&defer->queue, &restore_evt);
    }
    mos_critical_exit_restore(key);

    if(ok)
    {
        MOS_TRACE_POST(ao, &evt);
        mos_priv_sched_kick();
    }
    else
    {
        mos_on_overflow(ao, &evt);
    }
    return ok;
}

/* 读取 defer 队列当前事件数。 */
uint8_t mos_defer_count(const mos_defer_t *defer)
{
    mos_crit_token_t key;
    uint8_t count;

    if(defer == NULL)
    {
        return 0u;
    }

    key = mos_critical_enter_save();
    count = defer->queue.count;
    mos_critical_exit_restore(key);
    return count;
}
#endif

/*====================================================================
 *  统计 / 诊断查询
 *==================================================================== */

/* 清空全部运行统计计数与故障标志；统计关闭时为空操作。 */
void mos_stats_reset(void)
{
#if MOS_ENABLE_STATS
    mos_crit_token_t key = mos_critical_enter_save();

    memset(&mos_priv_stats, 0, sizeof(mos_priv_stats));
    mos_critical_exit_restore(key);
#endif
}

/* 复制统计快照；统计关闭时返回全零。 */
void mos_stats_snapshot(mos_stats_t *out)
{
    if(out == NULL)
    {
        return;
    }

#if MOS_ENABLE_STATS
    {
        mos_crit_token_t key = mos_critical_enter_save();

        *out = mos_priv_stats;
        mos_critical_exit_restore(key);
    }
#else
    memset(out, 0, sizeof(*out));
#endif
}

/* 已注册 AO 数；单字节读取天然原子，无需临界区。 */
uint8_t mos_ao_count(void)
{
    return s_ao_count;
}

/* 按“优先级从高到低”的序号取 AO；调用方持锁，越界返回 NULL。 */
static const mos_ao_t *priv_ao_by_index(uint8_t index)
{
    uint8_t prio;

    for(prio = MOS_MAX_AO; prio != 0u; prio--)
    {
        if(mos_priv_aos[prio] != NULL)
        {
            if(index == 0u)
            {
                return mos_priv_aos[prio];
            }
            index--;
        }
    }
    return NULL;
}

/* 按优先级从高到低取第 index 个 AO 的只读摘要。 */
bool mos_ao_snapshot(uint8_t index, mos_ao_snapshot_t *out)
{
    mos_crit_token_t key;
    const mos_ao_t *ao;

    if(out == NULL)
    {
        return false;
    }

    key = mos_critical_enter_save();
    ao = priv_ao_by_index(index);
    if(ao != NULL)
    {
        out->prio = ao->prio;
        out->pthre = ao->pthre;
        out->name = ao->name;
        out->queue_count = ao->queue.count;
        out->started = ((ao->hsm.flags & MOS_HSM_F_STARTED) != 0u) ? 1u : 0u;
        out->state = ao->hsm.current;
    }
    mos_critical_exit_restore(key);
    return ao != NULL;
}

/* 查看第 index 个 AO 的队首事件，不出队。 */
bool mos_ao_peek_front(uint8_t index, mos_evt_t *out)
{
    mos_crit_token_t key;
    const mos_ao_t *ao;
    bool ok = false;

    if(out == NULL)
    {
        return false;
    }

    key = mos_critical_enter_save();
    ao = priv_ao_by_index(index);
    if(ao != NULL)
    {
        ok = priv_queue_peek_front(&ao->queue, out);
    }
    mos_critical_exit_restore(key);
    return ok;
}

/* 读取软件毫秒时钟（临界区内读取，避免 16 位及以下 MCU 上撕裂）。 */
uint32_t mos_now_ms(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    uint32_t now_ms = s_now_ms;

    mos_critical_exit_restore(key);
    return now_ms;
}

/* 返回当前已装载定时器数。 */
uint8_t mos_timer_active_count(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    uint8_t count = s_timer_armed_count;
    mos_critical_exit_restore(key);
    return count;
}

#if MOS_ENABLE_PUBSUB
/* 返回编译期 topic 容量。 */
uint8_t mos_topic_count(void)
{
    return MOS_TOPIC_MAX;
}

/* 查询某优先级的 AO 是否订阅了 topic；无效 topic/prio 返回 false。 */
bool mos_topic_is_subscribed(uint8_t topic, mos_ao_id_t prio)
{
    if((topic >= MOS_TOPIC_MAX) || (prio < 1u) || (prio > MOS_MAX_AO))
    {
        return false;
    }
    return (s_subs[topic] & priv_prio_bit(prio)) != 0u;
}
#endif

/*====================================================================
 *  PM 休眠锁 / tickless 查询
 *==================================================================== */

#if MOS_ENABLE_PM_LOCK
/* 溢出后保持禁睡，不能静默饱和再提前释放。 */
bool mos_pm_lock(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    /* 计数溢出说明 lock/unlock 已失配，此后计数不再可信；置粘滞位永久禁睡，
     * 宁可费电也不提前睡眠。只有 mos_init 能清除。 */
    bool ok = !s_pm_lock_overflow && (s_pm_lock_count < UINT8_MAX);

    if(ok)
    {
        s_pm_lock_count++;
    }
    else
    {
        s_pm_lock_overflow = true;
    }
    mos_critical_exit_restore(key);
    return ok;
}

/* 释放一层；空计数不下溢，溢出锁不可运行期清除。 */
bool mos_pm_unlock(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    bool ok = !s_pm_lock_overflow && (s_pm_lock_count != 0u);

    if(ok)
    {
        s_pm_lock_count--;
    }
    mos_critical_exit_restore(key);
    return ok;
}

/* 供非 tickless 板级 idle 策略查询。 */
bool mos_pm_is_locked(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    bool locked = s_pm_lock_overflow || (s_pm_lock_count != 0u);

    mos_critical_exit_restore(key);
    return locked;
}
#endif

#if MOS_ENABLE_TICKLESS
/* 在同一临界区内获取就绪集合与定时器的一致快照。 */
uint32_t mos_idle_timeout(uint32_t max_sleep_ms)
{
    mos_crit_token_t key = mos_critical_enter_save();
    uint32_t wait = (max_sleep_ms > MOS_MAX_DELAY_MS) ? MOS_MAX_DELAY_MS : max_sleep_ms;

#if MOS_ENABLE_PM_LOCK
    if(s_pm_lock_overflow || (s_pm_lock_count != 0u))
    {
        wait = 0u;
    }
#endif
    if(mos_priv_ready_set != 0u)
    {
        wait = 0u;
    }
    if((s_timer_head != MOS_TIMER_INDEX_NONE) && (wait != 0u))
    {
        /* 链表按期限排序，只看表头即为最近期限；delta<=0 表示已到期
         * 但还没被 tick 处理，不能睡。 */
        int32_t delta = (int32_t)(s_timers[s_timer_head].deadline - s_now_ms);

        if(delta <= 0)
        {
            wait = 0u;
        }
        else if((uint32_t)delta < wait)
        {
            wait = (uint32_t)delta;
        }
    }
    mos_critical_exit_restore(key);
    return (wait < MOS_TICKLESS_MIN_SLEEP_MS) ? 0u : wait;
}
#endif
