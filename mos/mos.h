/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_H
#define MOS_H

/*
 * ============================================================
 * MOS — 主动对象（AO）+ 分层状态机（HSM）统一内核
 * ============================================================
 *
 * 目标：静态分配 AO / 事件队列 / HSM，适合小资源 MCU（无堆）。
 * 拷贝到新工程后，mos/ 目录里 **只改 mos_conf.h**。
 *
 * 两种调度内核共用同一套 API，编译期用 MOS_KERNEL 选择：
 *   MOS_KERNEL_COOP — 协作式：main 调 mos_run()，一次处理一个事件，事件间不抢占
 *   MOS_KERNEL_PREEMPT — 抢占式：post 后更高优先级 AO 在同一执行流内立即抢占，
 *                   支持抢占阈值（pthre）与调度锁（mos_sched_lock）
 *
 * 典型启动流程：
 *   1. mos_init()
 *   2. 各模块 mos_ao_init(ao, &cfg)；按需 mos_subscribe() / mos_defer_init()
 *   3. mos_start()：按优先级从高到低启动全部 AO；也可用 mos_ao_start() 单独启动
 *   4. 1ms 定时器 ISR：mos_isr_enter(); mos_tick_advance(1); mos_isr_exit();
 *   5. while(1) { mos_run(); }  或测试/host 用 mos_run_once()
 *
 * 调度语义（两种内核一致的部分）：
 *   - 优先级取值 1..MOS_MAX_AO，**数值越大优先级越高**，每个 AO 唯一，prio 即 AO 标识
 *   - 单事件 RTC：一个事件的 handler 完整返回前不会被同级或阈值以下的 AO 打断
 *   - 仅已启动（mos_start）的 AO 会被分发；未启动/已停止的 AO 拒绝一切投递（返回失败，
 *     置 MOS_FAULT_POST_STOPPED），不会把事件留到下次启动
 *   - publish 全有或全无：任一订阅者队列满则全部不入队
 * 两种内核的差异：
 *   - COOP：post 只入队；事件在 mos_run()/mos_run_once() 里按最高优先级逐个分发
 *   - PREEMPT：任务上下文 post/publish/recall/tick 成功后，若更高优先级 AO 就绪，
 *         可能在 API 返回前就已经运行；ISR 内只入队，由最外层 mos_isr_exit() 激活
 * ISR 约定：所有调用 post_isr / notify_isr_once / tick_advance 的 ISR 都用
 *   mos_isr_enter()/mos_isr_exit() 包裹；COOP 下只追踪 ISR 上下文，不参与调度。
 *
 * 配套模块：mos_log / mos_shell / mos_pool / mos_ref / mos_cfg_ab /
 *           mos_prof（可选；MOS_ENABLE_PROF=1 时测每次 dispatch 的 RTC 耗时）
 * ============================================================
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "mos_conf.h"
#include "mos_port.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 语义化版本号（SemVer） */
#define MOS_VERSION_MAJOR  0u
#define MOS_VERSION_MINOR  1u
#define MOS_VERSION_PATCH  0u
#define MOS_VERSION_NUMBER \
    ((MOS_VERSION_MAJOR * 10000u) + (MOS_VERSION_MINOR * 100u) + MOS_VERSION_PATCH)
#define MOS_VERSION_STR    "0.1.0"

#define MOS_AO_INVALID   ((uint8_t)0x00)  /* 非 AO：主循环/初始化；prio 从 1 起，0 不是合法 AO */
#define MOS_AO_ISR       ((uint8_t)0xFF)  /* post_isr 源；与 1..32 的 AO 标识不重叠 */
#define MOS_EVT_SRC_IS_ISR(src_)  ((mos_ao_id_t)(src_) == MOS_AO_ISR)
#define MOS_EVT_SRC_IS_AO(src_) \
    (((mos_ao_id_t)(src_) != MOS_AO_INVALID) && ((mos_ao_id_t)(src_) != MOS_AO_ISR))

#define MOS_STATE_NONE   ((uint8_t)0xFF)  /* 路径尽头：仅允许唯一根状态作为 parent */
/* 根状态标注：每个 HSM 表有且仅有一个状态的 parent 填此值，且强制固定在表下标 0。 */
#define MOS_HSM_ROOT_PARENT  MOS_STATE_NONE

typedef uint16_t mos_sig_t;
typedef uint8_t  mos_ao_id_t; /* AO 标识，即 prio */

/* 保留信号。所有公共投递接口拒绝这些值；应用信号必须小于 MOS_SIG_CANCELLED。 */
#define MOS_SIG_CANCELLED ((mos_sig_t)0xFFFCu)
#define MOS_SIG_ENTRY  ((mos_sig_t)0xFFFDu)
#define MOS_SIG_EXIT   ((mos_sig_t)0xFFFEu)
#define MOS_SIG_INIT   ((mos_sig_t)0xFFFFu)

/* 相对延时/周期上限：0x7FFFFFFF ms（约 24.8 天），即 uint32 半环。
 * 定时器按有符号差比较 deadline，单次间隔必须 < 2^31；超过此值装载失败。
 * 不是“永久等待”哨兵：不要传 UINT32_MAX / 0xFFFFFFFFu（那是别的框架的 INFINITE 习惯）。 */
#define MOS_MAX_DELAY_MS  ((uint32_t)0x7FFFFFFFu)

/* 状态表项标志位（mos_state_t.flags）：未定义的高位保留，必须为 0。
 * 兼容策略：若表中任意一项置位了 MOS_STATE_F_COMPOSITE，则初始化校验要求该表
 * 全部复合态与实际 parent 关系精确一致，并为该 HSM 置 MOS_HSM_F_COMPOSITE_HINT
 * 以在历史态路径启用 O(1) 复合态判定；若全表均未标注（默认 MOS_STATE），则保持
 * 兼容并沿用线性扫描。 */
#define MOS_STATE_F_COMPOSITE   0x01u /* 复合态（至少有一个直接子状态） */
#define MOS_STATE_F_ALL         MOS_STATE_F_COMPOSITE

/* 声明普通状态表项（推荐配合 C99 指定初始化 [ST_XXX] = MOS_STATE(...) 避免增删错行）。 */
#define MOS_STATE(parent_, handler_) \
    { (uint8_t)(parent_), 0u, 0u, (handler_) }

/* 声明带标志位的状态表项（flags_ 为 MOS_STATE_F_* 按位或）。 */
#define MOS_STATE_EX(parent_, flags_, handler_) \
    { (uint8_t)(parent_), (uint8_t)(flags_), 0u, (handler_) }

typedef struct mos_evt_s {
    mos_sig_t    sig;   /* 载荷：事件信号，建议由应用层统一定义 */
    mos_ao_id_t  src;   /* 信封：发送方 prio / MOS_AO_ISR / MOS_AO_INVALID；handler 里只读 */
    mos_ao_id_t  dst;   /* 信封：目标 AO 的 prio；handler 里只读 */
    uint32_t     arg;   /* 载荷：小整数参数，定时器句柄、状态码、计数值等 */
    void        *ptr;   /* 载荷：指针参数，必须明确所有权，避免悬挂指针 */
} mos_evt_t;

/* 排队事件载荷更新回调：
 * - 回调在临界区内执行，必须是常数时间；不得调用任何 MOS API、阻塞、打印或访问慢外设
 * - evt 是队列事件的临时副本；只会把回调修改后的 arg/ptr 写回原事件
 * - sig/src/dst 属于事件信封，即使回调修改也不会写回
 */
typedef void (*mos_evt_update_fn_t)(mos_evt_t *evt, void *ctx);

struct mos_ao_s;
typedef struct mos_ao_s mos_ao_t;

typedef enum {
    MOS_EVT_OK = 0,      /* 当前状态已完整处理该事件 */
    MOS_EVT_SUPER = 1,   /* 当前状态未处理，交给父状态继续处理 */
    MOS_EVT_IGNORED = 2  /* 当前状态主动忽略，停止继续冒泡 */
} mos_evt_rc_t;

typedef mos_evt_rc_t (*mos_state_fn_t)(mos_ao_t *ao, const mos_evt_t *evt);

typedef struct mos_state_s {
    /* 父状态编号：叶/中间态填父状态下标；唯一根（强制下标 0）填 MOS_HSM_ROOT_PARENT。 */
    uint8_t         parent;
    uint8_t         flags;     /* 预留状态标志位（MOS_STATE_F_*）；未定位必须为 0 */
    uint16_t        reserved;  /* 对齐保留字段（32 位 MCU 复用原填充字节，不增 ROM），必须为 0 */
    mos_state_fn_t  on_event;  /* 唯一处理函数：ENTRY/EXIT/INIT + 业务 sig */
} mos_state_t;

#define MOS_HSM_F_STARTED        0x01u /* 初始 ENTRY/INIT 链已执行 */
#define MOS_HSM_F_DISPATCHING    0x02u /* 正在派发事件或执行启停/迁移生命周期链 */
#define MOS_HSM_F_TRAN_TAKEN     0x04u /* 当前回调已完成迁移（用于区分自迁移与往返迁移） */
#define MOS_HSM_F_INIT_GUARD     0x08u /* 防止 INIT 下钻重入 */
#define MOS_HSM_F_PHASE_SHIFT    4u    /* 生命周期阶段位移 */
#define MOS_HSM_F_PHASE_MASK     0x30u /* 生命周期阶段掩码 */
#define MOS_HSM_F_COMPOSITE_HINT 0x40u /* 状态表已通过 MOS_STATE_F_COMPOSITE 双向校验，支持 O(1) 判定 */

typedef struct mos_hsm_s {
    const mos_state_t *states;      /* 状态表，由应用层提供，生命周期需覆盖整个运行期 */
    uint8_t            state_count; /* 状态总数 */
    uint8_t            current;     /* 当前叶子；未启动/已停止为 MOS_STATE_NONE */
    uint8_t            initial;     /* 启动时进入的叶子（ENTRY 目标） */
    uint8_t            source;      /* 当前 handler 状态；非 dispatch 时为 MOS_STATE_NONE */
    uint8_t            flags;       /* HSM 状态与生命周期阶段标志（MOS_HSM_F_*） */
#if MOS_ENABLE_HSM_HISTORY
    uint8_t           *hist;        /* 复合态历史槽，长度须 >= state_count；NULL=本 HSM 不用历史 */
#endif
} mos_hsm_t;

typedef struct mos_queue_s {
    mos_evt_t *buf;      /* 环形队列存储区，由应用层静态提供 */
    uint8_t    size;     /* 队列容量，必须大于 0 */
    uint8_t    head;     /* 读指针 */
    uint8_t    tail;     /* 写指针 */
    uint8_t    count;    /* 当前已入队事件数 */
} mos_queue_t;

#if MOS_ENABLE_DEFER
typedef struct mos_defer_s {
    mos_queue_t queue;   /* 延迟事件缓存队列；仅供 mos_defer/mos_recall 使用 */
} mos_defer_t;
#endif

/* 主动对象：事件队列 + 内嵌主状态机。对象由应用静态分配，mos_ao_init() 注册。 */
/* AO 级标记（ao->flags，由内核管理）。AO 注册后默认未启动，未启动时拒绝一切投递。 */
#define MOS_AO_F_STARTED        0x01u /* 已启动：接受投递；mos_ao_start 置位，mos_ao_stop 清除 */

struct mos_ao_s {
    mos_hsm_t     hsm;          /* 内嵌主状态机，由 mos_ao_init 配置、mos_start 启动 */
    mos_queue_t   queue;        /* AO 私有事件队列 */
    const char   *name;         /* 调试名称，建议传字符串常量 */
    void         *user;         /* 应用层私有上下文 */
    uint8_t       prio;         /* 1..MOS_MAX_AO，越大越高，即 AO 标识 */
    uint8_t       pthre;        /* 抢占阈值 prio..MOS_MAX_AO；COOP 下保存但不使用 */
    uint8_t       q_high_water; /* 队列历史最高占用数 */
    uint8_t       flags;        /* MOS_AO_F_*，由内核管理 */
#if MOS_AO_MAX_COMP
    mos_hsm_t    *comps[MOS_AO_MAX_COMP]; /* 正交组件（并行 HSM），≠ 历史 API 的 composite */
#endif
};

/* AO 静态配置：通常定义为 static const，传给 mos_ao_init()。 */
typedef struct mos_ao_cfg_s {
    const char        *name;        /* 调试名称，建议传字符串常量 */
    void              *user;        /* 应用层私有上下文 */
    mos_evt_t         *queue_buf;   /* queue_size 个事件的静态存储 */
    const mos_state_t *states;      /* 主状态机状态表 */
    uint8_t            queue_size;  /* 队列容量，必须大于 0 */
    uint8_t            state_count; /* 状态表项数 */
    uint8_t            initial;     /* 初始叶子状态下标 */
    uint8_t            prio;        /* 优先级 1..MOS_MAX_AO，越大越高，全局唯一 */
    uint8_t            pthre;       /* 抢占阈值 prio..MOS_MAX_AO；0 表示等于 prio */
#if MOS_ENABLE_HSM_HISTORY
    uint8_t            hist_len;    /* hist 字节数；hist!=NULL 时须 >= state_count，为 NULL 时须为 0 */
    uint8_t           *hist;        /* 主 HSM 历史缓冲；NULL=不用（与 hist_len 复用 pthre 后填充字节） */
#endif
} mos_ao_cfg_t;

typedef struct mos_ao_snapshot_s {
    uint8_t      prio;        /* AO 优先级（即标识） */
    uint8_t      pthre;       /* 抢占阈值 */
    const char  *name;        /* 调试名称 */
    uint8_t      queue_count; /* 当前队列占用数 */
    uint8_t      started;     /* 1=主 HSM 已启动 */
    uint8_t      state;       /* 当前叶子；未启动/已停止为 MOS_STATE_NONE */
} mos_ao_snapshot_t;

#if MOS_TIMER_ID_BITS == 16u
typedef uint16_t mos_timer_id_t;
#else
typedef uint32_t mos_timer_id_t;
#endif
/* 句柄低字节为槽号加一，高位为该槽代际。 */
typedef struct mos_timer_s {
    mos_evt_t evt;          /* 到期投递的事件，包含完整 ptr/src/dst。 */
    uint32_t deadline;       /* 按回绕安全顺序保存在已装载链表中。 */
#if MOS_ENABLE_TIMER_PERIODIC
    uint32_t period;         /* 0=一次性；非零=固定频率周期定时器。 */
#endif
    mos_timer_id_t gen;      /* 每次复用该槽时递增。 */
    uint8_t next;            /* 链表后继槽，0xFF 表示空。 */
    uint8_t prev;            /* 已装载链表前驱；空闲链表不使用。 */
    uint8_t used;            /* 0=FREE、1=ARMED；值由内核管理。 */
} mos_timer_t;

/* 所有 uint32_t 累计计数器达到 UINT32_MAX 后饱和，
 * 仅 mos_stats_reset() 会将它们清零，避免长期运行后回绕成较小值。
 */
typedef struct mos_stats_s {
    uint32_t post_ok_count;     /* post 成功次数 */
    uint32_t post_fail_count;   /* 投递失败次数（含满队、定时器槽耗尽、目标 AO 未启动） */
    uint32_t dispatch_count;    /* 事件分发次数（取出一个未取消事件计一次） */
    uint32_t timer_arm_count;   /* 定时器装载成功次数 */
    uint32_t timer_cancel_count;/* 定时器取消成功次数 */
    uint32_t timer_fire_count;  /* 定时器到期并成功投递次数 */
    uint32_t timer_drop_count;  /* 到期丢弃次数：目标队列满（含周期丢拍）或目标 AO 丢失 */
    uint32_t hsm_transition_count; /* 状态迁移次数 */
    uint32_t idle_count;        /* 主循环空闲次数 */
    uint32_t isr_overflow_count;/* ISR 路径入队失败次数 */
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    uint32_t activate_count;    /* PREEMPT：抢占激活次数 */
    uint32_t sched_lock_count;  /* PREEMPT：调度锁提升次数 */
#endif
    mos_sig_t last_overflow_sig;/* 最近一次满队对应的信号 */
    mos_ao_id_t last_overflow_ao;/* 最近一次满队对应的 AO（prio） */
    uint16_t fault_flags;       /* MOS_FAULT_* 粘滞故障位 */
} mos_stats_t;

#define MOS_FAULT_QUEUE_OVERFLOW        0x0001u /* 至少一次事件或资源因满队失败 */
#define MOS_FAULT_ISR_OVERFLOW          0x0002u /* ISR 路径至少一次投递失败 */
#define MOS_FAULT_TIMER_DROP            0x0004u /* 定时器到期事件因目标队列满被丢弃 */
#define MOS_FAULT_TIMER_ORPHAN          0x0008u /* 到期定时器的目标 AO 未注册 */
#define MOS_FAULT_TIMER_EXHAUSTED       0x0010u /* 定时器槽耗尽，装载失败 */
#define MOS_FAULT_POST_STOPPED          0x0020u /* 向未启动的 AO 投递被拒绝 */

/* 调度锁返回值类型：保存锁定前的 ceiling，原样传回 mos_sched_unlock()。 */
typedef uint8_t mos_sched_status_t;

/* 系统初始化：
 * - 调用者：系统启动代码、自测入口
 * - 上下文：任务上下文；通常在所有 AO 创建前调用一次
 * - 作用：清空 AO 表、订阅表、定时器表、调度状态和软件时钟
 */
bool mos_init(void);

/* 注册一个主动对象：
 * - 调用者：应用层初始化代码；上下文：任务上下文，在 mos_start 前或之后均可
 * - 校验配置与状态表；注册后默认未启动，启动前拒绝一切投递（返回失败，置 MOS_FAULT_POST_STOPPED）；
 *   主 HSM 由 mos_start()/mos_ao_start() 启动
 * - prio 越界/冲突、pthre 非法、状态表非法、ao 已注册均返回 false，且不改动 ao
 * - cfg 内的 queue_buf 存储与 states 表须活到运行期结束
 */
bool mos_ao_init(mos_ao_t *ao, const mos_ao_cfg_t *cfg);

/* 启动一个已注册 AO：
 * - 先启动主 HSM，再按组件注册顺序启动尚未启动的组件
 * - 启动期间不分发任何 AO 事件；启动后队列非空则置就绪
 * - 已全部启动时返回 true，不重复执行 ENTRY/INIT；未注册返回 false
 */
bool mos_ao_start(mos_ao_t *ao);

/* 停止一个已注册 AO：
 * - 任务上下文调用；ISR 中或该 AO 任一 HSM 正在分发时返回 false
 * - 先清启动标记与订阅（此后投递一律失败），再按组件注册逆序、主 HSM 最后执行 EXIT；
 *   之后逐个丢弃残留队列事件和该 AO 的已装载定时器，每个调用一次 mos_on_discard；
 *   保留注册和 q_high_water
 * - 可再次 mos_ao_start()，从各 HSM 的 initial 重新执行 ENTRY/INIT
 * - 不处理应用自有的 defer 队列；应用需自行决定如何清理
 */
bool mos_ao_stop(mos_ao_t *ao);

/* 启动所有“已注册且未启动”的 AO：
 * - 按优先级从高到低执行 ENTRY 链与 INIT 下钻；启动期间不发生任何 AO 事件分发
 *   （PREEMPT 期间持有调度锁至 MOS_MAX_AO，全部启动后释放并按需激活）
 * - 启动后队列非空的 AO 置为就绪
 * - 可重复调用：已启动的跳过，便于后注册的 AO 延迟启动
 * - 任一失败返回 false，其余 AO 仍会尝试启动
 */
bool mos_start(void);

/* 移植层钩子：
 * - 调用者：内核；enter/exit 在任务或 ISR 上下文成对调用，exit 恢复 enter 保存的状态
 * - enter 返回的不透明 token 只传回对应 exit；idle 在无可运行事件时、临界区内调用
 * - BASEPRI 模式的 idle hook 必须用 mos_port_wfi()；不要自行打开中断
 * - 默认临界区依目标配置提供；idle 为弱空实现；板级可提供强符号覆盖
 */
mos_crit_token_t mos_critical_enter_save(void);
void mos_critical_exit_restore(mos_crit_token_t key);
void mos_idle_hook(void);
#if MOS_ENABLE_TICKLESS
/* 必须由板级实现，无 weak 空实现：缺失会链接失败。
 * 内核在外层临界区调用，板级负责同步时钟、idle_timeout、硬件唤醒与补偿。
 * hook 返回时须保留进入时的中断屏蔽状态。
 * PREEMPT 在调用期间暂缓激活（同步时钟投递的事件待返回主循环后再分发）。 */
void mos_tickless_idle_hook(void);
#endif
/* handler 完整返回后由内核调用；ao/evt 仅在回调期间借用，可用于刷新看门狗。 */
void mos_progress_hook(const mos_ao_t *ao, const mos_evt_t *evt);

/* 诊断/调试钩子（均为 weak 默认实现）：
 * - mos_trace_post: 成功投递事件时调用
 * - mos_trace_dispatch: 任一 HSM（容器或组件）实际收到事件派发时调用；回调内可用
 *   mos_current_hsm() 区分目标 HSM；钩子必须只读，不得派发/迁移（此时 DISPATCHING 已置位）；
 *   未启动或非法 HSM 静默忽略，不产生 trace
 * - mos_trace_entry/exit: HSM 状态进入/退出时调用
 * - mos_trace_transition: HSM 状态迁移时调用
 * - 以上五个 trace 钩子均为纯观测：MOS_ENABLE_TRACE=0 时内核编译期移除全部调用点与
 *   weak 默认实现，覆盖不再被调用（应用强符号可保留，未引用即被链接器剔除）；
 *   on_overflow/on_discard/on_assert 为功能性钩子，不受该开关管辖
 * - mos_on_overflow: 队列满或资源不足时调用；定时器到期遇满队被丢弃时在 tick 上下文
 *   调用（tick 在 ISR 中时钩子也在 ISR 中，必须 ISR 安全）；ISR 投递失败只返回 false
 * - mos_on_discard: mos_ao_stop 丢弃残留的队列事件和已装载定时器时逐个调用；
 *   临界区外，可在其中释放 evt->ptr 指向的 ref 等资源；通常在任务上下文，
 *   tick 与 stop 竞态时也会在 tick 上下文被调（tick 在 ISR 中时钩子也在 ISR 中，必须 ISR 安全）
 * - mos_on_assert: 框架内部断言失败时调用；默认死循环停机
 * - 调用者：内核；上下文跟随触发路径，投递/溢出钩子可能在 ISR 中执行
 * - AO 和事件指针仅在回调期间有效；应用可重载记录日志、埋点或处理故障
 * 默认 overflow/trace 为空；assert 默认停机，量产应重载为日志+复位
 */
void mos_trace_post(const mos_ao_t *ao, const mos_evt_t *evt);
void mos_trace_dispatch(const mos_ao_t *ao, const mos_evt_t *evt);
void mos_trace_entry(const mos_ao_t *ao, uint8_t state);
void mos_trace_exit(const mos_ao_t *ao, uint8_t state);
void mos_trace_transition(const mos_ao_t *ao, uint8_t from, uint8_t to);
void mos_on_overflow(const mos_ao_t *ao, const mos_evt_t *evt);
void mos_on_discard(const mos_ao_t *ao, const mos_evt_t *evt);
void mos_on_assert(const char *expr, const char *file, int line);

#define MOS_ASSERT(expr) do { if(!(expr)) { mos_on_assert(#expr, __FILE__, __LINE__); } } while(0)

/* 普通上下文投递：调用方只给载荷，内核组信封后入队。
 * - dst = ao->prio；src = 当前正在执行的 AO 的 prio，空闲为 MOS_AO_INVALID
 * - ptr 指向的对象须活到该事件被处理；无指针传 NULL
 * - PREEMPT：成功后若更高优先级 AO 就绪，可能在返回前就已完成抢占分发
 */
bool mos_post(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr);

/* 中断上下文投递：载荷规则同 mos_post()，src 固定为 MOS_AO_ISR。
 * - 调用方须在 mos_isr_enter()/mos_isr_exit() 之间调用（PREEMPT 要求，否则断言并返回 false）
 * - 只入队、不激活：PREEMPT 的激活推迟到最外层 mos_isr_exit()
 */
bool mos_post_isr(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr);

/* 最新值投递：队列中已有同 sig 时原位覆盖 arg/ptr，否则正常入队。
 * 被覆盖的 ptr 由调用方负责，不要用于引用托管对象；查找按队列长度线性进行；
 * 不包括已经出队、正在分发的事件。ISR 版本不调用 trace/overflow hook。 */
bool mos_post_latest(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr);
bool mos_post_latest_isr(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr);

/* ISR 去重通知：
 * - 若目标队列已经存在相同 sig，返回 true 且不再入队，原事件载荷保持不变
 * - 若不存在则按 mos_post_isr() 语义入队
 * - true 表示“通知已经处于 pending 状态”，不等价于本次一定新增了事件
 * - 内部需要扫描目标队列，适合通知型信号和较短队列，不适合逐样本数据搬运
 */
bool mos_notify_isr_once(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr);

/* 在短临界区内查找并更新第一个匹配 sig 的排队事件：
 * - 只查 AO 私有队列，不包含已经被调度器取出、正在 dispatch 的事件
 * - update 必须非 NULL；回调只能修改临时事件副本的 arg/ptr
 * - 回调必须是常数时间，禁止调用任何 MOS API、阻塞、打印、分配内存或访问慢外设
 * - ptr 所指对象的所有权仍由应用负责；替换引用对象时需自行处理 retain/release
 * - 找到并完成回调返回 true；未找到或参数非法返回 false
 */
bool mos_queue_update_first(mos_ao_t *ao, mos_sig_t sig,
                            mos_evt_update_fn_t update, void *ctx);

/* 查询 AO 私有事件队列初始化以来的最高占用量；随后被取消的事件在摘除前也计入高水位。 */
uint8_t mos_queue_high_water(const mos_ao_t *ao);

#if MOS_ENABLE_PUBSUB
/* 订阅一个 topic：
 * - 调用者：应用层初始化代码，或运行期动态切换订阅关系的控制逻辑
 * - topic 是静态编号，不带名字解析
 */
bool mos_subscribe(mos_ao_t *ao, uint8_t topic);

/* 取消订阅一个 topic：取消后该 AO 不再收到该 topic 的广播副本。 */
bool mos_unsubscribe(mos_ao_t *ao, uint8_t topic);

/* 发布载荷到 topic：每个订阅者收到一份副本，dst 写成该订阅者。
 * - 全有或全无：先检查全部订阅者容量，再统一入队
 * - ptr 生命周期仍由调用方负责
 * - 不会自动 retain 引用对象；引用计数 payload 应改用 mos_ref_publish()
 * - PREEMPT：全部入队完成后再统一激活
 */
bool mos_publish(uint8_t topic, mos_sig_t sig, uint32_t arg, void *ptr);
/* 尽力广播：返回成功投递订阅者位图（bit(prio-1)）；满队目标跳过并逐个报告 overflow。
 * 仅浅拷贝普通 ptr，不 retain 引用对象；引用托管载荷仍使用 mos_ref_publish()。 */
uint32_t mos_publish_best_effort(uint8_t topic, mos_sig_t sig, uint32_t arg, void *ptr);
#endif

/* 延迟投递载荷；返回定时器句柄，失败返回 0。
 * - src 在装载瞬间填写（当前 AO / ISR / INVALID），tick 到期不再改写
 * - delay_ms：相对延时，合法范围 0..MOS_MAX_DELAY_MS（含，最大值 0x7FFFFFFF≈24.8 天）；
 *   超出（含 UINT32_MAX）直接失败返回 0；0 表示下次 tick_advance 到期，不会同步跑 handler
 * - 无“永久定时”语义；要长期重复请用 mos_post_every 或到期后再装载
 * - 无指针时 ptr 传 NULL；有 ptr 时须活到事件送达
 */
mos_timer_id_t mos_post_later(mos_ao_t *ao, uint32_t delay_ms, mos_sig_t sig, uint32_t arg, void *ptr);

#if MOS_ENABLE_TIMER_PERIODIC
/* 固定频率周期投递；首拍 first_ms 后到期，之后以 period_ms 为周期。
 * - first_ms：0..MOS_MAX_DELAY_MS；period_ms：1..MOS_MAX_DELAY_MS（均为上限 0x7FFFFFFF）
 * - 任一参数越界（含 UINT32_MAX）失败返回 0；本 API 也不是永久阻塞哨兵
 * - 相位不漂移；漏拍跳过、不补发；一个 tick 分块内最多投递一次
 * - 已投递事件不能撤回，句柄可用于取消仍装载的后续周期
 */
mos_timer_id_t mos_post_every(mos_ao_t *ao, uint32_t first_ms, uint32_t period_ms,
                              mos_sig_t sig, uint32_t arg, void *ptr);
#endif

#if MOS_ENABLE_DEFER
/* 初始化一个延迟事件队列：
 * - 调用者：应用层初始化代码；上下文：任务上下文
 * - queue_buf 由应用层静态提供，用于缓存“暂时不能处理”的事件副本
 * - 通常每个复杂 AO 自带 1 个 defer 队列即可
 */
bool mos_defer_init(mos_defer_t *defer, mos_evt_t *queue_buf, uint8_t queue_size);

/* 把事件暂存到 defer 队列中，稍后由 mos_recall() 回收到 AO
 * - 调用者：状态机 on_event；常见于 OFFLINE/BUSY/DEGRADED 等状态
 * - 上下文：任务上下文
 * 注意：evt 会被立即浅拷贝；ptr 所指向对象的生命周期需由调用方保证。
 */
bool mos_defer(mos_ao_t *ao, mos_defer_t *defer, const mos_evt_t *evt);

/* 回收一个延迟事件到 AO 队列头部：
 * - 调用者：状态机 on_event；常见于恢复到 READY/ONLINE 后；上下文：任务上下文
 * - 成功后该事件会先于 AO 当前队列里的普通 FIFO 事件被处理
 * - PREEMPT：成功后可能立即触发激活
 */
bool mos_recall(mos_ao_t *ao, mos_defer_t *defer);

/* 查询 defer 队列事件数：调用者为状态机、调试代码、测试代码。 */
uint8_t mos_defer_count(const mos_defer_t *defer);
#endif

/* 主循环：
 * - 调用者：系统主函数或宿主集成层；上下文：任务上下文；正常情况下不返回
 * - 行为：持续分发事件；系统空闲时调用 mos_idle_hook()（TICKLESS=1 时为 mos_tickless_idle_hook()）
 */
void mos_run(void);

/* 单步调度：
 * - 调用者：测试代码、宿主循环、需要细粒度控制调度步长的上层
 * - COOP：分发一个事件；PREEMPT：执行一次激活序列（连续处理足够高优先级的就绪 AO）
 * - 只分发已启动的 AO；成功返回 true；false 表示当前没有可分发的 AO
 */
bool mos_run_once(void);

/* ISR 进入/退出：
 * - PREEMPT：维护 ISR 嵌套计数；最外层 mos_isr_exit() 负责激活期间入队的事件；
 *   只在短临界区内改计数，不会从 enter 一直关中断到 exit
 * - COOP：只维护 ISR 上下文计数，不参与调度；上下文敏感 API 依此识别 ISR
 * - 所有调用 post_isr / notify_isr_once / tick_advance 的 ISR 都应包裹它们
 */
void mos_isr_enter(void);
void mos_isr_exit(void);

/* 调度锁：
 * - mos_sched_lock(ceiling) 把调度 ceiling 提升到 ceiling：优先级 <= ceiling 的 AO 暂不运行
 *   （仅锁调度，不屏蔽硬件中断）；返回值原样传给 mos_sched_unlock() 恢复旧 ceiling
 * - ceiling 不高于当前值、或在 ISR 中调用时不生效，返回 0xFF，unlock 对其忽略
 * - unlock 后若存在可运行的 AO，可能在返回前立即运行
 * - COOP：协作式调度没有抢占，lock 返回 0xFF，unlock 忽略
 */
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
mos_sched_status_t mos_sched_lock(uint8_t ceiling);
void mos_sched_unlock(mos_sched_status_t prev);
#else
#define mos_sched_lock(ceiling_)  ((void)(ceiling_), (mos_sched_status_t)0xFFu)
#define mos_sched_unlock(prev_)   ((void)(prev_))
#endif

/* 组件 HSM 初始化：
 * - 调用者：应用层初始化代码；上下文：任务上下文
 * - 作用：配置状态表和初始叶子状态；AO 的主 HSM 由 mos_ao_init() 完成，不必调用本接口
 * - 校验：唯一根强制位于下标 0（parent=MOS_HSM_ROOT_PARENT），其余 parent 落在表内、
 *   可达根、无环且深度 <= MOS_MAX_HSM_DEPTH；flags 未定位与 reserved 必须为 0；
 *   若任意状态标注 MOS_STATE_F_COMPOSITE，则全部复合态须精确标注
 * - 失败时 hsm 被清为未启动的无效状态
 */
bool mos_hsm_init(mos_hsm_t *hsm, const mos_state_t *states,
                  uint8_t state_count, uint8_t initial);

/* 启动 AO 的一个显式 HSM（正交组件，或由 mos_start 启动主 HSM）：
 * - 调用者：应用初始化代码或所属 AO handler；上下文：任务上下文
 * - AO 必须已注册，hsm 必须已初始化且未启动；容器 HSM 应先启动
 * - 执行 ENTRY/INIT 链，并保存、恢复当前 AO/HSM 上下文
 * - 成功返回 true；参数无效返回 false；重复启动会断言并返回 false
 */
bool mos_hsm_start(mos_ao_t *ao, mos_hsm_t *hsm);

/* 单独停止一个正交组件（或独立）HSM：
 * - 调用者：所属 AO 的容器/兄弟 handler，或无活跃派发时的任务主循环；禁止 ISR 与跨 AO 调用
 * - 禁止用于停止主 HSM（hsm == &ao->hsm 会断言并返回 false；请改用 mos_ao_stop）
 * - 禁止目标 hsm 在自身派发/生命周期回调内自停（断言并返回 false）；
 *   允许容器 AO 在派发主 HSM 期间停止处于空闲态的子组件
 * - 行为：持调度锁按当前叶到根执行 EXIT 链，将 current/source 置为 MOS_STATE_NONE，
 *   清零运行期标志（保留 MOS_HSM_F_COMPOSITE_HINT）并清空历史槽（保留 hist 绑定）；
 *   不从 ao->comps[] 摘除槽位，后续 mos_ao_comp_dispatch() 会静默跳过，
 *   需要热重启时再次调用 mos_hsm_start(ao, hsm) 即可
 * - 不自动清理宿主 AO 共享队列中的残留事件与定时器；组件应在 EXIT 内撤销自有定时器
 * - 成功停止返回 true；已处于未启动状态时静默返回 false（不断言，便于幂等清理）
 */
bool mos_hsm_stop(mos_ao_t *ao, mos_hsm_t *hsm);

/* 向显式 HSM 派发事件：
 * - 调用者：内核调度器，或容器/组件状态处理函数；上下文：任务上下文
 * - 若当前状态返回 MOS_EVT_SUPER，则事件继续向父状态冒泡
 * - 容器按固定顺序逐个调用本接口；支持嵌套到不同 HSM，同一 HSM 不可递归派发
 * - 本函数不检查 AO 注册；未启动的 HSM 直接忽略事件（也不产生 dispatch trace）
 */
void mos_hsm_dispatch(mos_ao_t *ao, mos_hsm_t *hsm, const mos_evt_t *evt);

#if MOS_AO_MAX_COMP
/* 注册 AO 的一个正交组件 HSM：
 * - 调用者：应用层初始化代码，或容器状态 handler；上下文：任务上下文
 * - 调用时机：mos_ao_init() 之后任意时刻；内部完成 mos_hsm_init() 状态表校验
 * - AO 未启动：mos_start() 在主 HSM 启动后按注册顺序自动启动全部组件；
 *   AO 已启动（含容器自身 ENTRY/INIT 回调内）：本调用内立即执行组件 ENTRY/INIT 链
 * - 查重、状态表初始化与占槽在同一临界区内完成；AO 已启动时自动持调度锁执行 ENTRY/INIT
 * - 槽满、重复注册、comp 为主 HSM 或状态表非法返回 false；comp 须活到运行期结束
 */
bool mos_ao_comp_init(mos_ao_t *ao, mos_hsm_t *comp, const mos_state_t *states,
                      uint8_t state_count, uint8_t initial);
#if MOS_ENABLE_HSM_HISTORY
/* 注册组件并在可能立即启动前绑定历史缓冲（校验失败不会占用 ao->comps[] 槽位）。
 * hist != NULL 时要求 hist_len >= state_count；hist == NULL 时要求 hist_len == 0。 */
bool mos_ao_comp_init_hist(mos_ao_t *ao, mos_hsm_t *comp,
                           const mos_state_t *states, uint8_t state_count,
                           uint8_t initial, uint8_t *hist, uint8_t hist_len);
#endif

/* 把事件扇出给 AO 的全部已注册组件：
 * - 调用者：容器状态 handler；上下文：任务上下文
 * - 派发顺序固定为注册顺序；未启动的组件由 mos_hsm_dispatch 静默跳过
 * - 容器需要按运行态挑选单个组件时，应直接调用 mos_hsm_dispatch()
 */
void mos_ao_comp_dispatch(mos_ao_t *ao, const mos_evt_t *evt);

/* 读取 AO 已注册的组件数：调用者为诊断/自测代码；ao 为 NULL 时返回 0。 */
uint8_t mos_ao_comp_count(const mos_ao_t *ao);
#endif

/* 读取当前正在执行 on_event / ENTRY / EXIT / INIT 的 AO；空闲时为 NULL。
 * - 仅限任务/回调/trace 上下文使用（勿在 ISR 业务逻辑中依赖该值做归属判断）
 * - post/publish/post_later 用此对象的 prio 填 src
 */
mos_ao_t *mos_current_ao(void);

/* 读取当前正在执行状态处理函数的 HSM：
 * - 调用者：handler、ENTRY/EXIT/INIT 回调或 trace hook；上下文：任务/同步回调期间
 * - 与 mos_current_ao() 在临界区内成对切换；组件派发时返回组件，返回后恢复为容器；空闲为 NULL
 */
mos_hsm_t *mos_current_hsm(void);

/* 强制迁移到目标状态：
 * - 调用者：所属 AO 的 on_event（或无活跃派发时的任务主循环）；禁止 ISR 与跨 AO 调用
 * - 行为顺序固定为 EXIT -> ENTRY -> INIT；ENTRY/EXIT 期间禁迁，INIT 仅允许迁向严格子孙
 * - next 必须是同一状态表中的合法状态编号
 * - 来源为当前 handler 状态；目标为来源或其祖先时统一按外部迁移完整退出并重入目标自身
 * - 目标为子状态时来源不退出；其它迁移按来源与目标的最低公共祖先（LCA）处理
 * - 表须含唯一根（强制下标 0，parent=MOS_HSM_ROOT_PARENT）；无公共祖先时断言拒绝
 * - 组件 handler 中迁移 AO 当前活动的组件；容器 handler 中迁移 ao->hsm
 * - 成功返回 true；跨 AO/ISR、HSM 未启动、目标非法或生命周期阶段不允许时断言并返回 false
 */
bool mos_hsm_transition(mos_ao_t *ao, uint8_t next);

/* 强制迁移显式指定的 HSM：
 * - 语义与 mos_hsm_transition 相同，但目标 hsm 由调用方显式给出，不经派发上下文推断：
 *   同 AO 内，容器派发中可迁移组件，组件派发中也可迁移容器或兄弟组件
 * - 上下文约束：禁止在 ISR 中调用；若当前正在派发其它 AO（mos_current_ao() != NULL
 *   且 != ao），断言并返回 false，防止 PREEMPT 下跨 AO 踩踏对方状态机；
 *   在无活跃派发的顶层主循环（mos_current_ao() == NULL）调用时会自动持调度锁保护
 * - hsm 必须已 mos_hsm_init 且已 mos_hsm_start；不要求注册在 ao->comps[] 中
 * - 执行链期间 mos_current_hsm() 返回该 hsm，回调内的隐式 MOS_TRAN 也按它解析
 * - 需要迁移的 HSM 与派发上下文无关时用本接口；普通自迁移仍用 MOS_TRAN
 */
bool mos_hsm_transition_to(mos_ao_t *ao, mos_hsm_t *hsm, uint8_t next);

/* 状态处理函数专用：迁移成功返回 MOS_EVT_OK，迁移被拒绝返回 MOS_EVT_IGNORED。 */
#define MOS_TRAN(ao_, next_)                         \
    do {                                             \
        if(mos_hsm_transition((ao_), (next_))) {     \
            return MOS_EVT_OK;                       \
        }                                            \
        return MOS_EVT_IGNORED;                      \
    } while(0)

/* MOS_TRAN 的显式目标版本：迁移指定 hsm 而非当前派发中的 HSM。 */
#define MOS_TRAN_HSM(ao_, hsm_, next_)                     \
    do {                                                   \
        if(mos_hsm_transition_to((ao_), (hsm_), (next_))) { \
            return MOS_EVT_OK;                             \
        }                                                  \
        return MOS_EVT_IGNORED;                            \
    } while(0)

#if MOS_ENABLE_HSM_HISTORY
/* 绑定复合态历史缓冲：
 * - hist != NULL 时要求 hist_len >= hsm->state_count，并将 [0, state_count) 初始化为 MOS_STATE_NONE
 * - hist == NULL 时要求 hist_len == 0，用于解除绑定
 * - 须在 mos_hsm_init() 之后、mos_hsm_start() 之前调用；未初始化、长度不足或已启动返回 false
 * - mos_ao_stop() / mos_hsm_stop() 会清空全部历史槽，但保留缓冲绑定指针 */
bool mos_hsm_hist_bind(mos_hsm_t *hsm, uint8_t *hist, uint8_t hist_len);

/* 绑定静态 uint8_t 数组作为历史缓冲的便捷宏（编译期检查元素宽度为 1 B 且总长 <= 255）。 */
#define MOS_HSM_HIST_BIND_ARR(hsm_, arr_)                                    \
    mos_hsm_hist_bind(                                                       \
        (hsm_), (arr_),                                                      \
        (uint8_t)(sizeof(arr_) +                                             \
                  0u * sizeof(char[((sizeof((arr_)[0]) == 1u) &&             \
                                    (sizeof(arr_) <= 255u)) ? 1 : -1])))

/*
 * 读复合态 composite 的深历史叶子；无记录或参数非法返回 MOS_STATE_NONE。
 * 注意：参数名 composite=本 HSM 状态表里的复合态下标；
 * 与正交组件 ao->comps / mos_ao_comp_* 不是同一概念。
 */
uint8_t mos_hsm_hist_get(const mos_hsm_t *hsm, uint8_t composite);

/* 清空全部历史槽（不改 current）。 */
void mos_hsm_hist_clear(mos_hsm_t *hsm);

/* 迁移到复合态 composite 的历史：deep=1 回到上次叶子，deep=0 只回到直接子态再跑 INIT。
 * 注意：无历史记录时优先回退到 hsm->initial（若位于 composite 子树内），
 * 否则回退到状态表中下标最小的第一个直接子态（不会先执行 composite 的 MOS_SIG_INIT）；
 * 调整状态表定义顺序可能改变首次无历史时的默认入口。 */
bool mos_hsm_transition_hist_to(mos_ao_t *ao, mos_hsm_t *hsm, uint8_t composite,
                                bool deep);
bool mos_hsm_transition_hist(mos_ao_t *ao, uint8_t composite, bool deep);

#define MOS_TRAN_HIST(ao_, composite_)                                 \
    do {                                                               \
        if(mos_hsm_transition_hist((ao_), (composite_), true)) {       \
            return MOS_EVT_OK;                                         \
        }                                                              \
        return MOS_EVT_IGNORED;                                        \
    } while(0)

#define MOS_TRAN_HIST_SHALLOW(ao_, composite_)                         \
    do {                                                               \
        if(mos_hsm_transition_hist((ao_), (composite_), false)) {      \
            return MOS_EVT_OK;                                         \
        }                                                              \
        return MOS_EVT_IGNORED;                                        \
    } while(0)
#endif /* MOS_ENABLE_HSM_HISTORY */

/* 读取 AO 主 HSM 当前叶子；未启动/已停止或 ao 为 NULL 时返回 MOS_STATE_NONE。 */
uint8_t mos_ao_state(const mos_ao_t *ao);

/* 读取任一 HSM 当前叶子；未启动/已停止或 hsm 为 NULL 时返回 MOS_STATE_NONE。 */
uint8_t mos_hsm_state(const mos_hsm_t *hsm);

/* 取消定时器：
 * - 调用者：应用层、状态机逻辑；上下文：任务上下文
 * - timer_id 必须是 mos_post_later() 返回的非 0 句柄
 * - true 表示事件仍处于定时器链表中，已取消且不会投递
 * - false 表示无效、已取消或已经到期入队；已入队事件不能撤回
 */
bool mos_time_cancel(mos_timer_id_t timer_id);

/* 推进软件时钟：
 * - 调用者：系统 tick、宿主模拟器、测试代码
 * - 上下文：任务上下文或受控 tick 回调（ISR 内须在 mos_isr_enter/exit 之间）
 * - elapsed_ms 是本次推进的毫秒数；1ms SysTick 里通常直接传 1
 * - MOS 内部自己累计绝对时刻，外部不需要传系统总毫秒数
 * - 与 post_later 不同：elapsed_ms 允许大于 MOS_MAX_DELAY_MS（乃至 UINT32_MAX），
 *   内核按每块 ≤MOS_MAX_DELAY_MS（0x7FFFFFFF）切开推进，保证有符号回绕比较安全
 * - 装载侧单个 delay/period 仍不得超过 MOS_MAX_DELAY_MS
 * - 到期事件沿用装载时的 src，不会因为 tick 在 ISR 里执行而改成 MOS_AO_ISR
 * - 目标队列满时不重试：一次性定时器释放槽、周期定时器丢当前拍，计 timer_drop_count、
 *   置 MOS_FAULT_TIMER_DROP 并调用 mos_on_overflow；队列容量应按 q_high_water 配足
 */
void mos_tick_advance(uint32_t elapsed_ms);

#if MOS_ENABLE_PM_LOCK
/* 全局休眠锁，init 后、外设启动前申请；完成/失败/取消时配对释放。
 * 可嵌套、可用于 ISR，内部保存/恢复中断；不是互斥锁，不跟踪持有者。
 * lock 超过 255 层返回 false 并粘滞禁睡，直到内核重新 init。
 * unlock 对空计数或粘滞溢出返回 false；不要在设备仍工作时重新 init。
 * 禁用时无 API，避免业务误以为空实现能保护硬件。 */
bool mos_pm_lock(void);
bool mos_pm_unlock(void);
bool mos_pm_is_locked(void); /* 瞬时快照；检查到 WFI 仍需外层临界区。 */
#endif
#if MOS_ENABLE_TICKLESS
/* 空闲时可睡的毫秒数，限制到 max_sleep_ms/MAX_DELAY_MS。
 * 0=有休眠锁、有就绪 AO、已到期定时器或窗口小于 TICKLESS_MIN_SLEEP_MS。
 * 无定时器时返回 max_sleep_ms 的安全上限；板级还应检查亚毫秒余量后的门槛。
 * 仅 idle 上下文调用。板级必须在外层保存中断的临界区内：
 * 补偿已流逝时间 -> 查询 -> 装载一次性唤醒 -> WFI -> 恢复中断。
 * 唤醒后按实际经过时间 tick_advance；不能把计划睡眠值当实际值。
 * 本函数不会停止 SysTick，也不替板级处理 ADC/UART/看门狗唤醒限制。 */
uint32_t mos_idle_timeout(uint32_t max_sleep_ms);
#endif

/* 运行期统计：
 * - mos_stats_reset() 清空累计值
 * - mos_stats_snapshot() 复制一份当前统计到调用方提供的结构体
 * - 这两个接口都会在临界区内访问统计数据
 * - 调用者：诊断/监控代码；上下文：会进入临界区，BASEPRI 高紧急度 ISR 不可调用
 * - out 为 NULL 时 snapshot 不写入；禁用统计时 snapshot 返回全零结构体
 */
void mos_stats_reset(void);
void mos_stats_snapshot(mos_stats_t *out);

/* 调试查询接口：
 * - 用于日志模块、shell、宿主调试器读取当前运行态
 * - index 为 0..mos_ao_count()-1，按优先级从高到低枚举已注册 AO
 * - 越界或无效参数返回 0、false
 * - snapshot 的 queue_count 与 high-water 计数按物理占用统计：
 *   已到期入队但尚未分发的事件计入 queue_count；mos_time_cancel 不能撤回已入队事件
 * - peek_front 返回队首事件但不出队
 * - timer_active_count 返回当前已装载定时器数；到期入队后槽位立即释放
 * - topic_count 返回编译期容量；is_subscribed 对无效 topic/prio 返回 false
 */
uint8_t mos_ao_count(void);
bool mos_ao_snapshot(uint8_t index, mos_ao_snapshot_t *out);
bool mos_ao_peek_front(uint8_t index, mos_evt_t *out);
uint32_t mos_now_ms(void);
uint8_t mos_timer_active_count(void);
#if MOS_ENABLE_PUBSUB
uint8_t mos_topic_count(void);
bool mos_topic_is_subscribed(uint8_t topic, mos_ao_id_t prio);
#endif

/* 事件 RTC 耗时剖析 API：见 mos_prof.h；MOS_ENABLE_PROF=0 时为空操作。 */
#include "mos_prof.h"

#ifdef __cplusplus
}
#endif

#endif /* MOS_H */
