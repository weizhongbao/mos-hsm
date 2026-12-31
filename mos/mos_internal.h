/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_INTERNAL_H
#define MOS_INTERNAL_H

/* MOS 内核内部接口：mos_core.c / mos_hsm.c / mos_coop.c / mos_preempt.c 以及外围模块共享。
 * 应用代码不得包含本头文件；符号统一带 mos_priv_ 前缀。 */
#include "mos.h"

/* 投递上下文：只影响 evt.src 的填写与 ISR 专属统计，不再用裸数字。 */
typedef enum {
    MOS_CTX_TASK = 0, /* 任务/主循环/AO handler 内 */
    MOS_CTX_ISR       /* 中断内（src 记为 MOS_AO_ISR） */
} mos_priv_ctx_t;

/* AO 注册表：按 prio 直接索引，下标 0 恒为 NULL；由 mos_core.c 持有，调度器只读。 */
extern mos_ao_t *mos_priv_aos[MOS_MAX_AO + 1u];

/* 就绪位图：bit(prio-1) 置位 ⇔ 该 AO 主 HSM 已启动且队列非空；
 * 由 mos_core.c 在临界区内维护，调度器只读。 */
extern uint32_t mos_priv_ready_set;

/* trace 调用点的编译期切换：MOS_ENABLE_TRACE=0 时内核全部调用点退化为空语句，
 * 覆盖钩子不再被调用；钩子本体（weak 定义/应用强符号）不受影响，未引用即可被
 * 链接器剔除。功能性钩子（on_overflow/on_discard/on_assert）不在此开关管辖。 */
#if MOS_ENABLE_TRACE
#define MOS_TRACE_POST(ao_, evt_)          mos_trace_post((ao_), (evt_))
#define MOS_TRACE_DISPATCH(ao_, evt_)      mos_trace_dispatch((ao_), (evt_))
#define MOS_TRACE_ENTRY(ao_, state_)       mos_trace_entry((ao_), (state_))
#define MOS_TRACE_EXIT(ao_, state_)        mos_trace_exit((ao_), (state_))
#define MOS_TRACE_TRANSITION(ao_, from_, to_) mos_trace_transition((ao_), (from_), (to_))
#else
#define MOS_TRACE_POST(ao_, evt_)          ((void)(ao_), (void)(evt_))
#define MOS_TRACE_DISPATCH(ao_, evt_)      ((void)(ao_), (void)(evt_))
#define MOS_TRACE_ENTRY(ao_, state_)       ((void)(ao_), (void)(state_))
#define MOS_TRACE_EXIT(ao_, state_)        ((void)(ao_), (void)(state_))
#define MOS_TRACE_TRANSITION(ao_, from_, to_) ((void)(ao_), (void)(from_), (void)(to_))
#endif

#if MOS_ENABLE_STATS
/* 运行统计实体；计数在调用方已持有的临界区内完成，不单独进出临界区。 */
extern mos_stats_t mos_priv_stats;
#define MOS_STATS_INC(field_)                                                        \
    do {                                                                            \
        if(mos_priv_stats.field_ != UINT32_MAX)                                      \
        {                                                                           \
            mos_priv_stats.field_++;                                                 \
        }                                                                           \
    } while(0)
#else
#define MOS_STATS_INC(field_) do { } while(0)
#endif

/* 事件 RTC 耗时剖析：MOS_ENABLE_PROF=0 时退化为空，零开销。 */
#if MOS_ENABLE_PROF
#include "mos_prof.h"
#define MOS_PROF_EPOCH()               mos_prof_epoch()
#define MOS_PROF_BEGIN()               mos_port_prof_now()
#define MOS_PROF_END(ao_, evt_, t0_, ep_) mos_prof_record_epoch((ao_), (evt_), (t0_), (ep_))
#else
#define MOS_PROF_EPOCH()               (0u)
#define MOS_PROF_BEGIN()               (0u)
#define MOS_PROF_END(ao_, evt_, t0_, ep_) ((void)(ao_), (void)(evt_), (void)(t0_), (void)(ep_))
#endif

/* ao 是否已由 mos_ao_init() 注册到内核（防野指针/未初始化对象）。 */
bool mos_priv_ao_registered(const mos_ao_t *ao);

/* 测试专用：只置启动标记、不启动 HSM。AO 接受投递但永远不会被调度，
 * 用作可用 mos_priv_get 检查的被动收件队列。产品代码必须走 mos_ao_start。 */
void mos_priv_ao_accept(mos_ao_t *ao);

/* 持临界区读取当前是否处于 ISR 上下文（由 mos_core.c 提供）。 */
bool mos_priv_in_isr(void);

/* 校验 HSM 状态表：唯一根强制在下标 0，其余 parent 落在表内、可达根、不成环且
 * 深度 <= MOS_MAX_HSM_DEPTH；flags 未定位与 reserved 必须为 0；
 * 若任意项标注 MOS_STATE_F_COMPOSITE，则校验全部复合态与实际 parent 关系一致。 */
bool mos_priv_hsm_table_valid(const mos_state_t *states, uint8_t state_count);

/* 返回已校验状态表是否显式标注了 MOS_STATE_F_COMPOSITE（用于置 MOS_HSM_F_COMPOSITE_HINT）。 */
bool mos_priv_hsm_table_has_comp_hint(const mos_state_t *states, uint8_t state_count);

#if MOS_ENABLE_HSM_HISTORY
/* 校验历史缓冲指针与长度配对：NULL 须配 0，非 NULL 须 state_count > 0 且 hist_len >= state_count。 */
bool mos_priv_hsm_hist_args_valid(uint8_t state_count, const uint8_t *hist, uint8_t hist_len);
#endif

/* 清空 HSM 层的当前 AO / 当前 HSM 上下文（mos_init 调用）。 */
void mos_priv_hsm_reset(void);

/* 按当前叶到根执行 EXIT，将 current/source 置为 MOS_STATE_NONE（保留 initial 供下次 start），
 * 清除运行期标志（保留 MOS_HSM_F_COMPOSITE_HINT）；启用历史时清空历史槽但保留绑定指针。 */
void mos_priv_hsm_stop(mos_ao_t *ao, mos_hsm_t *hsm);

/* AO 主 HSM 启动完成后调用（持锁外）：队列非空则置就绪位。 */
void mos_priv_ao_started(mos_ao_t *ao);

/* 持锁弹出 AO 队首；队列变空时清就绪位，成功取出时 dispatch_count 加一。 */
bool mos_priv_take(mos_ao_t *ao, mos_evt_t *out);

/* 仅供 tests：任务上下文取出一个事件。 */
bool mos_priv_get(mos_ao_t *ao, mos_evt_t *evt);

#if MOS_ENABLE_PUBSUB
typedef bool (*mos_priv_payload_acquire_fn_t)(void *payload);
typedef void (*mos_priv_payload_release_fn_t)(void *payload);

/* 在一个临界区内完成订阅快照、容量预检、引用获取和统一入队。 */
bool mos_priv_publish_managed(uint8_t topic, mos_sig_t sig,
                              uint32_t arg, void *ptr,
                              mos_priv_payload_acquire_fn_t acquire,
                              mos_priv_payload_release_fn_t release);
#endif

#if MOS_KERNEL == MOS_KERNEL_PREEMPT
/* PREEMPT：复位调度状态（mos_init 调用）。 */
void mos_priv_sched_init(void);
/* PREEMPT：任务上下文成功入队后调用；ISR 内或调度被屏蔽时不激活。 */
void mos_priv_sched_kick(void);
/* 持锁调用：ISR 投递接口的合法性检查。PREEMPT 为 int_nest != 0（必须在 isr_enter/exit 之间）；COOP 恒为 true。 */
bool mos_priv_isr_post_ok(void);
/* 持锁调用：装载定时器时的投递上下文（决定 src）；ISR 内装载记为 ISR。 */
#define mos_priv_ctx_now()     (mos_priv_isr_post_ok() ? MOS_CTX_ISR : MOS_CTX_TASK)
#else
void mos_priv_sched_init(void);
bool mos_priv_isr_context(void);
#define mos_priv_sched_kick()  ((void)0)
#define mos_priv_isr_post_ok() true
#define mos_priv_ctx_now()     (mos_priv_isr_context() ? MOS_CTX_ISR : MOS_CTX_TASK)
#endif

#endif /* MOS_INTERNAL_H */
