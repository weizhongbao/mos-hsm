# mos

静态分配的主动对象（AO）+ 分层状态机（HSM）框架，同一套 API 支持两种调度内核，编译期选择：

- `MOS_KERNEL_COOP`（默认）：协作式，事件按优先级逐个分发，事件之间不抢占。
- `MOS_KERNEL_PREEMPT`：抢占式，`post()` 后更高优先级 AO 在同一执行流内立即运行，支持抢占阈值与调度锁。

首次使用可先阅读 [入门指南](../docs/getting-started.md)；共享模块完整清单见 [mos_common/README.md](../mos_common/README.md)（含 recorder/rec_store、OTA、power_gate、sampler 等）。
定时器布局、句柄位宽、满队处理与 tickless 移植见 [TIMERS.md](../mos_common/TIMERS.md)。

## 主要文件

- `mos.h`：公开 API（两种内核共用）
- `mos_conf.h`：默认配置文件（内核选择、容量、功能开关）；支持通过 `MOS_USER_CONF_FILE`、`__has_include("mos_user_conf.h")` 或 `-D` 在库外覆盖，无需改动仓内源码
- `mos_port.h`：临界区、WFI、位扫描等移植层
- `mos_internal.h`：内核内部接口（应用不得包含）
- `mos_core.c`：AO 注册、就绪位图、队列、post/publish/defer、定时器、统计、快照、PM/tickless 查询、weak 默认钩子
- `mos_hsm.c`：HSM 引擎（含正交组件）
- `mos_coop.c` / `mos_preempt.c`：两种调度器，未选中的编译为空
- `mos_stats.h`：统计接口入口
- `mos_prof.h`：可选事件 RTC 耗时剖析入口（默认关闭，`MOS_ENABLE_PROF=1` 启用；Cortex-M3/M4 周期计数参考见 [mos_cm_dwt_prof.h](templates/ports/cortex_m/mos_cm_dwt_prof.h)）
- `mos_fmt.h/.c`：整数专用格式化，不链接 C 浮点打印
- `mos_log.h/.c`：轻量日志；`mos_log_trace.h/.c`：trace 到日志的桥接（可选，强符号覆盖内核 weak 钩子）
- `mos_shell.h/.c`：命令行调试壳；`mos_shell_mem.h/.c`：pool / ref 诊断命令（可选）
- `mos_pool.h/.c`：固定块内存池；`mos_heap.h/.c`：独立变长堆；`mos_ref.h/.c`：引用计数 payload；`mos_ref_heap.h/.c`：堆后端的变长引用计数 payload
- `mos_cfg_ab.h/.c`：A/B 页参数存储
- `mos_cal_service.h/.c`：可选墙钟日历服务（默认关；规则计算在 `mos_common/mos_calendar`）
- `tests/`：全部自测；`examples/`、`templates/`：示例与模板（含 CW32L012 tickless 与 Cortex-M3/M4 DWT 剖析参考；`examples/walkbot/` 为正交组件多电机示例，容器+双腿组件，COOP/PREEMPT 双核可跑，生成器暂未随首版发布，直接编译源码即可，详见 [walkbot/README.md](examples/walkbot/README.md)）

工程里把全部内核 `.c` 都加入即可（`mos_core.c`、`mos_hsm.c`、`mos_coop.c`、`mos_preempt.c`），由 `MOS_KERNEL` 决定哪个调度器生效。

![Active Object 事件流与所有权模型](../docs/images/event-flow.svg)

![分层状态机事件冒泡与 LCA 迁移流程](../docs/images/hsm-lifecycle.svg)

## COOP 与 PREEMPT 语义对照

| 项目 | COOP | PREEMPT |
| --- | --- | --- |
| 优先级 | 1..`MOS_MAX_AO`，数值越大越高，每个 AO 唯一，prio 即 AO 标识 | 相同 |
| 任务上下文 `post/publish/recall/tick` | 只入队 | 入队后若更高优先级 AO 就绪，API 返回前就可能已运行 |
| 调度入口 | `mos_run()` / `mos_run_once()`（一次一个事件） | `mos_run()` / `mos_run_once()`（一次激活序列） |
| ISR 内投递 | `mos_post_isr` 只入队 | 只入队；最外层 `mos_isr_exit()` 激活 |
| `mos_isr_enter/exit` | 空操作 | 维护嵌套计数 |
| 抢占阈值 `pthre` | 保存但不使用 | 优先级不高于当前阈值的 AO 不能抢占 |
| `mos_sched_lock/unlock` | 空操作（lock 返回 0xFF） | 提升 ceiling，期间不超过 ceiling 的 AO 不运行 |
| 统计 | 无调度专属字段 | 额外 `activate_count`、`sched_lock_count` |
| RTC | 一个事件的 handler 完整返回前不会被打断 | 相同；仅允许更高优先级（且高于阈值）AO 嵌套运行 |

统一约定：所有调用 `post_isr` / `notify_isr_once` / `tick_advance` 的 ISR 都用 `mos_isr_enter()` / `mos_isr_exit()` 包裹，这样 ISR 代码在两种内核间无需修改。
PREEMPT 下 API 返回时系统状态可能已被刚投递的事件改变，这是抢占语义的一部分。

## 启动流程

```c
static mos_evt_t s_queue[8];
static mos_ao_t  s_ao;

static const mos_ao_cfg_t s_cfg = {
    .name = "demo",
    .user = NULL,
    .queue_buf = s_queue,        /* queue_size 个事件的静态存储 */
    .queue_size = 8u,
    .states = s_states,      /* HSM 状态表 */
    .state_count = STATE_COUNT,
    .initial = STATE_IDLE,
    .prio = 3u               /* 1..MOS_MAX_AO，越大越高，全局唯一；.pthre 省略即等于 prio（COOP 下不使用） */
};

mos_init();
mos_ao_init(&s_ao, &s_cfg);   /* 校验配置并注册，不启动 HSM */
mos_subscribe(&s_ao, 0u);     /* 按需 */
mos_start();                  /* 按优先级从高到低启动全部已注册且未启动的 AO */

/* SysTick：mos_isr_enter(); mos_tick_advance(1); mos_isr_exit(); */
for(;;) { mos_run(); }        /* 测试/宿主可用 mos_run_once() */
```

`mos_start()` 可重复调用：已启动的跳过，便于后注册的 AO 延迟启动；启动期间不分发任何事件（PREEMPT 期间持调度锁），启动后队列非空的 AO 才会就绪。
`mos_ao_start()` / `mos_ao_stop()` 可单独启停已注册 AO；停止会清空其队列、已装载定时器与订阅，但不处理应用自有 defer 队列。
`mos_ao_init()` 对 prio 冲突/越界、`pthre` 非法、状态表非法、重复注册一律返回 false 且不改动传入对象。
`mos_post_every()` 按固定节拍重复投递，可取消仍装载的句柄；漏拍跳过、不补发。`mos_post_latest()` / `_isr()` 会原位覆盖队列中同信号事件，被覆盖的 `ptr` 仍由调用方管理。

## 接入步骤

1. 拷贝整个 `mos/` 目录；需要通用通信/健康模块时同时拷贝 `mos_common/`。
2. **配置裁剪**：可通过 CMake（链接 `mos::core`）配合 `-DMOS_USER_CONF_FILE="app_mos_conf.h"`、在 include 路径放置 `mos_user_conf.h`（支持 `__has_include` 时自动加载）或 `-D` 覆盖默认值，无需直接改仓内 `mos_conf.h`；若手动拷贝入工程，也可直接编辑 `mos_conf.h`（`MOS_KERNEL`、`MOS_MAX_AO` 1..32、定时器/topic 容量、日志与 shell 缓冲等）。
3. Cortex-M 默认使用 `mos_port.h` 的 PRIMASK 临界区；非 ARM 在 `mos_conf.h` 设 `MOS_PORT_ARCH_CUSTOM` 并实现 `mos_critical_enter_save()` / `mos_critical_exit_restore()`。
4. 覆盖 weak `mos_idle_hook()` 做 WFI；需要看门狗时覆盖 `mos_progress_hook()`，它只在 handler 完整返回后调用。
5. 初始化顺序：`mos_init()` → 各模块 `mos_ao_init()` → `mos_start()`；同一个 HSM 禁止重复启动。
6. SysTick 或 1 ms 定时器里调用 `mos_tick_advance(1)`（传**本次流逝毫秒数**，不是绝对时刻）。
7. `mos_time_cancel()` 只能取消仍处于已装载链表中的定时器。返回 false 表示事件已到期入队、已取消或句柄无效；已入队事件不能撤回，状态机应忽略当前状态不再接受的旧定时事件。

`mos_critical_enter_save()/mos_critical_exit_restore()` 的目标是：进入临界区时保存“进入前”的中断/调度状态，退出时按原值恢复而不是无条件开中断，支持 ISR 投递与长期维护场景。

## 临界区模式（PRIMASK / BASEPRI）

Cortex-M 默认仍使用 PRIMASK，屏蔽所有可屏蔽中断。需要让最高紧急度的 ISR 不受 MOS 临界区影响时，可在 `mos_conf.h` 选择 BASEPRI：

```c
#define MOS_PORT_CRIT_MODE 1u /* MOS_PORT_CRIT_BASEPRI */
#define MOS_PORT_BASEPRI_PRIO 5u
#define MOS_PORT_NVIC_PRIO_BITS 4u
/* #define MOS_PORT_CM7_R0P1_ERRATA 1u */
/* #define MOS_PORT_CHECK_ISR_PRIO 1u */
```

示例按 4 个优先级位设置阈值 5：数值优先级 `>= 5` 的中断会被屏蔽，电机速度环 ISR 可设为 `0–4`，仍能抢占 MOS 临界区。阈值是传给 `NVIC_SetPriority()` 的逻辑抢占优先级，假设默认不使用子优先级分组。

**硬性限制：**优先级数值小于阈值的 ISR 不得调用任何会进入临界区的 MOS / `mos_common` API，包括 `post` / `post_isr`、`notify`、`tick`、pool、ref、heap 和 log 操作。它们只能访问自己的数据，并把工作交给 MOS 感知的较低优先级 ISR，例如通过 NVIC pend，或写入由 MOS 侧消费的 SPSC ring。

BASEPRI 模式下，自定义 idle / tickless hook 必须使用 `mos_port_wfi()`，不要直接调用 `__WFI()`。Cortex-M0、M0+、M23 不支持 BASEPRI；Cortex-M7 r0p1 可启用 `MOS_PORT_CM7_R0P1_ERRATA`。

## 位扫描

就绪位图选最高优先级用 `MOS_PORT_MSB32(x)`：宿主 GCC/Clang 与 ARMv7-M 及以上走硬件前导零指令——GCC / Clang / AC6（`armclang`）使用 `__builtin_clz(x)`，IAR 使用 `__CLZ(x)`，AC5（`armcc`）使用 `__clz(x)`；Cortex-M0 / M0+ 等无 `CLZ` 指令的核心自动改用 16 字节半字节查表。定义 `MOS_PORT_MSB32_SOFT` 可强制使用查表版本，`MOS_PORT_ARCH_CUSTOM` 端口可直接定义 `MOS_PORT_MSB32` 覆盖。

## 自测与统一验证

在仓库根目录（Linux / macOS / WSL，需要 `gcc` 与 `bash`）运行：

```bash
bash mos/tests/run_all.sh san          # 全量主机自测：COOP / PREEMPT、ASan / UBSan 与 mos_common/tests/
bash mos/tests/run_all.sh cov          # 覆盖率插桩构建与运行（--coverage，产物可用 gcov / gcovr 汇总）
bash mos/tests/check_templates_arm.sh  # 需 arm-none-eabi-gcc：在 COOP / PREEMPT 下编译 12 个 Cortex-M0+ 模板
```

`run_all.sh` 逐项输出 `name|variant|PASS/FAIL|...`，末行输出 `SUMMARY mode=... pass=... fail=...`，有失败时退出码非 0；构建产物、日志与 `results.txt` 写入 `build/stageA/<mode>_<timestamp>/`。`check_templates_arm.sh` 的对象文件写入 `build/templates_arm/`。示例、C++11 头文件检查、CMake 与 Cortex-M0 / M0+ / M3 / M4 交叉编译矩阵见 [`.github/workflows/ci.yml`](../.github/workflows/ci.yml)。

## 功能裁剪

- `MOS_ENABLE_PUBSUB=0`：移除订阅表和 publish/subscribe API。
- `MOS_ENABLE_DEFER=0`：移除 defer/recall API。
- `MOS_ENABLE_STATS=0`：移除运行统计；此时 `MOS_SHELL_ENABLE_STATS` 也必须关闭。
- `MOS_ENABLE_PROF=0`（默认）：事件 RTC 耗时剖析（`mos_prof.h`）；开启后需提供 `mos_port_prof_now()` 与 `mos_port_prof_cycles_per_us()`，可按需配置 `MOS_PROF_OVERRUN_DEPTH`（1..255）、`MOS_PROF_THRESHOLD_US` 与 `MOS_SHELL_ENABLE_PROF`（关闭 `MOS_ENABLE_PROF` 时 `MOS_SHELL_ENABLE_PROF` 也必须为 0）。
- `MOS_ENABLE_HSM_HISTORY=0`（默认）：复合态深/浅历史；置 1 后需配对提供 `hist` 与 `hist_len`（`mos_ao_cfg_t` 或 `mos_hsm_hist_bind` / `MOS_HSM_HIST_BIND_ARR`）。
- `MOS_ENABLE_CAL_SERVICE=0`（默认）：墙钟日历服务（`mos_cal_service`）；依赖 `mos_common` 的 `MOS_COMMON_ENABLE_CALENDAR` 与 `mos_calendar.c`。相对超时仍用 `mos_post_later`。
- 定时器到期遇目标队列满不再重试（原 `MOS_TIMER_MAX_POST_RETRIES` 已移除，定义它会编译报错）：一次性定时器释放槽、周期定时器丢当前拍，计 `timer_drop_count`、置 `MOS_FAULT_TIMER_DROP` 并调用 `mos_on_overflow`。队列容量请按 `q_high_water` 配足。
- `MOS_ENABLE_TICKLESS` / `MOS_ENABLE_PM_LOCK`：tickless 空闲查询与休眠锁。
- `MOS_SHELL_ENABLE_LOG/STATS/AO/TIMER/PUBSUB/RESET`：分别控制对应内建命令；`help/echo/clear` 始终保留。pool/ref 命令在 `mos_shell_mem.c`，不再由宏控制。
- PREEMPT 专用：`MOS_MAX_ACT_NEST`（同步抢占嵌套层数）、`MOS_MAX_ISR_NEST`（ISR 嵌套层数），COOP 忽略。

HSM 组件、已入队定时事件不可撤回、事件 src 填写、默认 trace 钩子都是固定功能，没有开关。
开启 `reset` 命令的目标工程必须用 `MOS_SHELL_PLATFORM_HEADER` 指定声明 `NVIC_SystemReset()` 的芯片头文件。`pool/heap/ref/cfg_ab/log/shell` 仍是独立 `.c` 模块：只把实际使用的模块加入工程。

## 内存池

`mos_pool` 适合固定大小对象，分配/释放为 O(1)（侵入式空闲链表，`block_size >= 2`）；常见用法是把 `evt->ptr` 指向池中对象，再在处理完成后归还。

`mos_heap` 适合尺寸不固定且不位于硬实时路径的数据。它不创建默认全局堆，通过 `MOS_HEAP_DEF()` / `MOS_HEAP_INIT()` 创建独立实例，支持拆分、相邻块合并、`calloc/realloc` 和碎片统计。堆操作会线性扫描并进入临界区，禁止在 ISR 中使用。

`mos_ref` 适合零拷贝转发，最后一个持有者释放时会自动回收到底层池。向单个 AO 投递用 `mos_ref_post()`；按 topic 广播用 `mos_ref_publish()`，它先预检全部队列，再为每个订阅者 retain，失败时不入队并自动回滚。普通 `mos_publish()` 不会维护引用数。
`mos_publish()` 保持全有或全无语义；`mos_publish_best_effort()` 跳过满队订阅者、逐个报告 overflow，并返回成功订阅者位图，仅浅拷贝普通 `ptr`。

## 高频 ISR 通知与队列水位

高频采样数据应放在 DMA/FIFO/环形缓冲区，MOS 队列只传“有数据”通知：

- `mos_notify_isr_once()`：同一 `sig` 尚在目标 AO 队列时不重复入队；返回 `true` 表示通知已经 pending。
- `mos_queue_high_water()`：读取 AO 队列初始化以来的最高占用量，用于实测队列容量余量。
- `mos_queue_update_first()`：在临界区内查找第一个匹配 `sig` 的排队事件，并通过回调更新 `arg/ptr`。
- ISR 满队会累计 `isr_overflow_count` 并设置 `MOS_FAULT_ISR_OVERFLOW`；定时器到期遇满队直接丢弃（一次性释放槽，周期丢当前拍），设置 `MOS_FAULT_TIMER_DROP` 并调用 `mos_on_overflow`（tick 在 ISR 中时钩子也在 ISR 中，必须 ISR 安全）；定时器槽耗尽设置 `MOS_FAULT_TIMER_EXHAUSTED`。
- AO 注册后默认未启动：未启动或已停止的 AO 拒绝一切投递、装载、recall 和发布（返回失败，设置 `MOS_FAULT_POST_STOPPED`），事件不会留到下次启动。`mos_start()` 先给整批 AO 置启动标记再执行 ENTRY，因此 ENTRY 里可以给同批 AO 投递。
- `mos_ao_stop()` 先关投递入口，再执行 EXIT，最后把残留队列事件和该 AO 的已装载定时器逐个交给弱钩子 `mos_on_discard()`（临界区外；通常在任务上下文，但与 tick 竞态时可能在 ISR 中调用，实现必须 ISR 安全），应用可在其中释放 `ptr` 指向的 ref 等资源。
- 任务上下文专用 API（`mos_post`、`mos_post_latest`、publish、defer/recall、AO 启停）在 ISR 中调用会触发 `MOS_ASSERT` 并返回失败。

更新回调运行在关中断临界区内，禁止调用 MOS API、打印、阻塞、动态分配或访问慢外设。

## 调试组件

`mos_log` 支持 TAG、时间戳、按模块等级与白名单过滤；宏用法为 `MOS_LOGI("TAG", "fmt", ...)`。日志和 Shell 统一使用 `mos_fmt` 的 32 位整数格式化，工程必须加入 `mos_fmt.c`；浮点、64 位、`#`/`+`/空格标志或未知转换符会返回错误，输出独立一行 `<fmt-error>` 标记。

`mos_shell` 支持行编辑、↑/↓ 历史（`MOS_SHELL_HISTORY_DEPTH`，0 表示关闭）与 Tab 补全。命令查找顺序：内建 → `mos_shell_bind()` 表 → 命令组（`mos_shell_add_cmds()`，按添加顺序）。命令组带自己的 `ctx`，命令里用 `mos_shell_cmd_ctx()` 取回（组→`group->ctx`，bind→`shell->user`，内建→`NULL`）。
pool / ref 命令由 `mos_shell_mem_add_pool_cmd()` / `mos_shell_mem_add_ref_cmd()` 以命令组方式挂载；`ref` 的查询回调必须先验证 payload 来源，不得对任意事件指针直接调用 `mos_ref_count()`。
`ao` 命令按优先级从高到低输出 `prio/pthre/started/q/state`；`stats` 命令输出新统计字段（PREEMPT 额外输出 `activate/sched_lock`）。

要把 `mos_trace_*` / `mos_on_*` 接到日志，加入 `mos_log_trace.c` 即可（强符号覆盖内核 weak 钩子）。

### trace 钩子参考设计

钩子是自由扩展面：按观测成本和用途选型，以下形态可直接抄改（均为应用侧强符号，
`MOS_ENABLE_TRACE=0` 时内核不再调用，它们被链接器剔除）。

**① 完整日志桥（现成模块，开发期全量观测）**——`mos_log_trace.c`，五钩子全接日志、
按类别开关（post/dispatch/state/overflow），配合 shell `log` 命令动态调级。开发期默认选它。

**② 计数与延迟剖析（零 I/O，实时预算）**——不打日志，只记每 AO 的分发耗时极值，
周期性一行汇总；适合量产留诊断、也适合压测时找"哪个 handler 超预算"：

```c
/* 强符号覆盖：dispatch 记起点，progress 记终点（handler 完整返回后才调）。
 * 耗时换算用 DWT_CYCCNT 或硬件定时器可得 µs 级；ms 级用 mos_now_ms 够粗筛。 */
typedef struct { uint32_t t0; uint32_t max; uint32_t n; } trace_ao_t;
static trace_ao_t s_ao[MOS_MAX_AO + 1u];

void mos_trace_dispatch(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)evt;
    s_ao[ao->prio].t0 = now_cycles();      /* DWT->CYCCNT 等 */
}
void mos_progress_hook(const mos_ao_t *ao, const mos_evt_t *evt)
{
    uint32_t used = now_cycles() - s_ao[ao->prio].t0;
    if(used > s_ao[ao->prio].max) { s_ao[ao->prio].max = used; }
    s_ao[ao->prio].n++;
}
```

**③ 黑匣子（`mos_recorder` 桥，现场事后回放）**——迁移与溢出写入定长 RAM 记录、
故障时冻结、shell 导出最近 N 条；记录是普通 RAM（掉电不保留，放 .noinit 段需自行校验）：

```c
static mos_recorder_t s_bb;
static mos_record_t s_bb_slots[64];

void mos_trace_transition(const mos_ao_t *ao, uint8_t from, uint8_t to)
{
    mos_record_t r = { 0 };
    r.time_ms = mos_now_ms();
    r.code    = BB_TRAN;             /* 应用定义的编号枚举 */
    r.source  = ao->prio;
    r.arg0    = from;
    r.arg1    = to;
    (void)mos_recorder_put(&s_bb, &r);       /* 满员覆盖最旧 */
}
void mos_on_overflow(const mos_ao_t *ao, const mos_evt_t *evt)
{
    /* 同上记 BB_OVFL 后冻结现场：mos_recorder_freeze(&s_bb, true)。
     * 导出走 shell：mos_recorder_read；落盘用 mos_rec_store_save（擦写回调接 Flash）。 */
}
```

**④ GPIO 波形（示波器观测）**——entry/exit 翻转引脚，逻辑分析仪看真实时序，
零日志依赖；调硬实时交互（如 DMA 与 handler 抖动）时最直接：

```c
void mos_trace_entry(const mos_ao_t *ao, uint8_t state)
{
    if(ao->prio == PRIO_UNDER_TEST) { GPIO_TOGGLE(PRIO_TEST_PIN); }
    (void)state;
}
```

选型口诀：开发看 ①，预算用 ②，事后查 ③，时序上 ④；互不排斥（①+② 可共存）。

## 状态迁移

状态表项推荐使用指定初始化 `[ST_XXX] = MOS_STATE(parent, handler)`（需要标注 `MOS_STATE_F_COMPOSITE` 等标志时用 `MOS_STATE_EX(parent, flags, handler)`，32 位 MCU 上 `flags`/`reserved` 复用原有填充字节不增 ROM；表根强制固定在下标 0）。状态处理函数迁移后应立即返回，推荐统一写成 `MOS_TRAN(ao, NEXT_STATE);`：迁移成功返回 `MOS_EVT_OK`，被拒绝返回 `MOS_EVT_IGNORED`；内核记录成功迁移并终止本事件冒泡，目标为来源或其祖先时统一按外部迁移退出并重入目标自身。禁止 ISR 与跨 AO 调用 `mos_hsm_transition*()`（断言并返回 `false`）；同一 HSM 的递归派发会被断言拒绝；ENTRY/EXIT 回调里不允许迁移，INIT 里只能迁移到当前状态的严格子孙。

### HSM 历史（深/浅）

`MOS_ENABLE_HSM_HISTORY=1` 时，退出复合态会把当时叶子记入 `hist[composite]`。
参数 **`composite` = 本 HSM 状态表里的复合态下标**，与正交组件 `ao->comps` /
`mos_ao_comp_*` **不是同一概念**。回迁：

- `MOS_TRAN_HIST(ao, COMPOSITE)` / `mos_hsm_transition_hist(..., true)`：深历史，回到上次叶子；
- `MOS_TRAN_HIST_SHALLOW(ao, COMPOSITE)`：浅历史，只回到该复合态的直接子态，再走 INIT 下钻。

无记录时回退：若 `initial` 在该复合态下则用它，否则用状态表中下标最小的第一个直接子态（不会先走复合态 `MOS_SIG_INIT`）。主 HSM 通过 `mos_ao_cfg_t.hist` 与 `hist_len`（须 `>= state_count`；`hist == NULL` 时 `hist_len == 0`）绑定缓冲；正交组件用 `mos_ao_comp_init_hist()` 或在 start 前调用 `mos_hsm_hist_bind()` / `MOS_HSM_HIST_BIND_ARR()`。若状态表对全部复合态显式标注了 `MOS_STATE_F_COMPOSITE`，初始化交叉校验通过后退出路径将走 `O(1)` 判定。`mos_hsm_hist_get` / `mos_hsm_hist_clear` 只读/清空；`mos_ao_stop` / `mos_hsm_stop` 会清空历史槽但保留绑定指针。

```c
static uint8_t s_hist[STATE_COUNT];
static const mos_ao_cfg_t s_cfg = {
    /* ... */
    .hist = s_hist,               /* MOS_ENABLE_HSM_HISTORY=1 时启用 */
    .hist_len = sizeof(s_hist),
};

/* 某状态下回深历史： */
MOS_TRAN_HIST(ao, ACTIVE);
```

## HSM 组件（正交区域）

AO 自带主 HSM（`ao->hsm`，由 `mos_ao_init` 配置、`mos_start` 启动）。需要多个独立区域时，主 HSM 做容器，组件是应用自持的 `mos_hsm_t`：用 `mos_ao_comp_init(ao, &comp, states, state_count, initial)` 注册（查重、校验状态表、占槽在同一临界区内完成），容器状态 handler 用 `mos_ao_comp_dispatch(ao, evt)` 按注册顺序转发业务事件。组件随 `mos_start()` 在主 HSM 之后自动启动；容器已启动时再注册会立即执行该组件的 ENTRY/INIT 链（持调度锁，半启动状态不会被派发命中）。组件槽位数由 `MOS_AO_MAX_COMP` 决定，配 0 时组件 API 整体编译期去掉。组件 handler 中的 `MOS_TRAN(ao, ...)` 迁移当前组件；需要迁移与派发上下文无关的指定 HSM 时（如容器 handler 迁移某个组件），用 `MOS_TRAN_HSM(ao, &comp, ...)` / `mos_hsm_transition_to()` 显式给出目标。需要单独停机并复位某个组件时，可在所属 AO 的容器/兄弟 handler 或空闲主循环中调用 `mos_hsm_stop(ao, &comp)`（禁止停主 HSM、禁止组件自停、禁止 ISR/跨 AO 调用；保留 `ao->comps[]` 槽位与 `hist` 绑定，后续可再调 `mos_hsm_start()` 热重启；组件需在 `EXIT` 中自行撤销定时器）。

```c
typedef struct {
    mos_ao_t ao;                 /* 必须是第一个成员，容器 handler 里 (hand_t *)ao 取回 */
    mos_hsm_t motion, grip;
} hand_t;

static mos_evt_rc_t hand_root(mos_ao_t *ao, const mos_evt_t *evt)
{
    if(evt->sig == MOS_SIG_ENTRY || evt->sig == MOS_SIG_INIT) return MOS_EVT_OK;
    mos_ao_comp_dispatch(ao, evt);            /* 按注册顺序派发给 motion、grip */
    return MOS_EVT_OK;
}

mos_ao_init(&hand.ao, &hand_cfg);             /* 先注册 AO，组件才有宿主 */
mos_ao_comp_init(&hand.ao, &hand.motion, motion_table, MOTION_COUNT, MOTION_ROOT);
mos_ao_comp_init(&hand.ao, &hand.grip,   grip_table,   GRIP_COUNT,   GRIP_ROOT);
mos_start();                                  /* 容器与组件一起启动 */
```

进阶用法：需要选择性路由（不同事件发往不同组件）或手工控制启动时机时，仍可用底层接口 `mos_hsm_init()` / `mos_hsm_start(ao, &comp)` / `mos_hsm_dispatch(ao, &comp, evt)`；手工管理的组件不占 comps 槽位，启动顺序完全由应用负责。

`mos_ao_state(ao)` 读容器状态，`mos_hsm_state(&h->motion)` 读组件状态，`mos_current_hsm()` 在 handler/trace 里区分当前 HSM。

### 模式同步约定

组件不在容器的状态树内：容器迁移只执行自己表内的 ENTRY/EXIT 链，**不会自动通知或退出任何组件**。若容器的某次迁移是"全局模式切换"（如急停、上下电），半空中的组件状态可能与新模式不一致。约定由模式切换态自己扇出通知，组件自治响应：

- **通知点放目标状态的 ENTRY**：外部事件触发、组件触发（`MOS_TRAN_HSM`）、自迁移三种来源都必经 ENTRY，一处代码覆盖全部迁移路径，不会漏。
- **arg 携带新模式语义**：可传状态表下标，更推荐传业务模式枚举，避免组件耦合容器表编号；需要来源信息时由触发方 handler 先存入 ctx。
- **组件自行决定**：不认识就忽略，要响应的迁自己的安全态——通知无条件投递、处理权在组件，与 UML"退出复合状态连带退出所有区域"的语义不同，也不引入那种耦合。
- 容器 ENTRY 执行期间（phase=ENTRY），组件收到通知后反过来迁移容器会被断言拒绝，ENTRY 不会被重入。

```c
case MOS_SIG_ENTRY:
    /* 模式切换态的标准开场：通知全部组件，谁响应谁自己决定。 */
    {
        mos_evt_t mode = { 0 };
        mode.sig = APP_EVT_MODE_CHANGED;
        mode.src = ao->prio;
        mode.dst = ao->prio;
        mode.arg = MODE_ESTOP;             /* 业务枚举，不用容器表下标 */
        mos_ao_comp_dispatch(ao, &mode);
    }
    return MOS_EVT_OK;
```

测试建议**断言结果而非实现**：`进 ESTOP 后所有组件 mos_hsm_state()==安全态`——换实现不破测试，漏通知必然红。完整活教材见 `examples/walkbot/`（急停半空的腿经 `RB_EVT_MODE` 通知收回支撑相）。

模式同步的完整因果链可经 trace 观测：接入 `mos_log_trace.c` 后，容器/组件每次派发与迁移都会打出 `[dispatch]`/`[entry]`/`[tran]` 行，`hsm=` 字段区分该行属于容器还是哪个组件。
