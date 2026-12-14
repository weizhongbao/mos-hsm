# mos-hsm 入门指南

这篇指南面向第一次接触 `mos-hsm` 的嵌入式开发者：用约 10 分钟带你建立 Active Object（AO）与分层状态机（HSM）的心智模型，在宿主机上跑通第一个带定时器和故障冒泡的完整程序，再过渡到高频进阶能力与 MCU 工程接入。

## 1. 五分钟理解核心模型

`mos-hsm` 用**“单所有者主动对象 + 异步事件队列 + 扁平表驱动 HSM”**替代传统 RTOS 里“多线程 + 互斥锁 + 阻塞延时”的写法：

![mos-hsm 分层架构与依赖边界](images/architecture.svg)

| 概念 | 对应 API / 类型 | 一句话理解 |
| --- | --- | --- |
| **主动对象（AO）** | `mos_ao_t`、`mos_ao_cfg_t` | 拥有独立静态事件队列、唯一优先级（`1..MOS_MAX_AO`，数值越大越高）与私有上下文 `ao->user` 的执行单元。 |
| **事件（Event）** | `mos_evt_t`（`sig`、`arg`、`ptr`、`src`） | AO 之间及 ISR → AO 的唯一通信载体；应用信号值须小于 `MOS_SIG_CANCELLED`（`0xFFFC`）。 |
| **运行至完成（RTC）** | `mos_run()` / `mos_run_once()` | 每条事件回调必须快速返回，不调用阻塞 `delay()` 或等待信号量；耗时等待一律拆成状态 + 定时器/中断事件。 |
| **返回值语义** | `MOS_EVT_OK` / `MOS_EVT_SUPER` / `MOS_EVT_IGNORED` | `OK` 表示已消费；`SUPER` 表示交给父状态继续处理（冒泡）；`IGNORED` 表示明确忽略并**停止**冒泡。 |
| **软件定时器** | `mos_post_later()`、`mos_post_every()`、`mos_time_cancel()` | 到期后向目标 AO 投递事件；返回 `0` 表示槽满分配失败。 |
| **外部配置钩子** | `MOS_USER_CONF_FILE`、`mos_user_conf.h` | 在不改动仓库内 `mos_conf.h` / `mos_common_conf.h` 的前提下覆盖裁剪宏。 |

### 事件流与并发所有权

![Active Object 事件流与所有权模型](images/event-flow.svg)

一条核心铁律：**不要跨 AO 直接改写对方的私有结构体，也不要在 ISR 或其他 AO 中调用 `mos_hsm_transition_to()`**（内核会主动拒绝非法迁移）。中断服务函数外层统一用 `mos_isr_enter()` / `mos_isr_exit()` 包裹，内部只调用 `mos_post_isr()`、`mos_post_latest_isr()`、`mos_notify_isr_once()` 或 `mos_tick_advance()`。

### 协作式（COOP）与抢占式（PREEMPT）

同一份状态机代码，只需在编译期切换 `MOS_KERNEL`：

![COOP 与 PREEMPT 调度时序对比](images/coop-vs-preempt.svg)

- **优先从 `MOS_KERNEL_COOP`（默认）起步**：每个事件完整跑完才切下一个最高优先级就绪 AO，栈开销最小、最容易排查问题。
- **需要低延迟响应高紧急度 AO 时切 `MOS_KERNEL_PREEMPT`**：抢占采用单栈嵌套 RTC（不经过 `PendSV`）。任务上下文 `mos_post()` 会在满足 `prio_H > pthre_L` 且未持调度锁时立即嵌套执行；中断内投递触发的高优先级 AO 会在最外层 `mos_isr_exit()` 中沿用该中断优先级与 MSP 栈同步运行。

## 2. 先跑通宿主机自测

在 Linux / macOS / WSL 下进入仓库根目录（需安装 `gcc` 与 `bash`）：

```bash
bash mos/tests/run_all.sh san
```

该脚本会在 `COOP` 与 `PREEMPT` 双内核下开启 ASan / UBSan，跑完 `mos/tests/` 与 `mos_common/tests/` 全部 28 个通用组件自测，末行显示 `fail=0` 即环境正常。

## 3. 编写第一个完整 HSM 程序

下面实现一个与图示一一对应的**设备控制器**，覆盖分层父子状态、定时器装载与清理、事件冒泡（`MOS_EVT_SUPER`）以及 LCA（最近公共祖先）迁移顺序：

![分层状态机事件冒泡与 LCA 迁移流程](images/hsm-lifecycle.svg)

在仓库根目录新建 `quickstart.c`：

```c
#include "mos.h"
#include <stdio.h>

enum {
    SIG_START = 1,
    SIG_DONE,
    SIG_FAULT,
    SIG_RESET
};

enum {
    ST_ROOT = 0,
    ST_ACTIVE,
    ST_IDLE,
    ST_WORK,
    ST_ERROR,
    ST_COUNT
};

typedef struct {
    mos_timer_id_t work_timer;
    uint32_t       cycles;
} device_ctx_t;

static void drain_events(void) {
    while (mos_run_once()) {
    }
}

static mos_evt_rc_t st_root(mos_ao_t *ao, const mos_evt_t *e) {
    (void)ao;
    (void)e;
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t st_active(mos_ao_t *ao, const mos_evt_t *e) {
    switch (e->sig) {
    case MOS_SIG_ENTRY:
        printf("[t=%u] ACTIVE: enter\n", (unsigned)mos_now_ms());
        return MOS_EVT_OK;
    case MOS_SIG_EXIT:
        printf("[t=%u] ACTIVE: exit\n", (unsigned)mos_now_ms());
        return MOS_EVT_OK;
    case SIG_FAULT:
        printf("[t=%u] ACTIVE: caught SIG_FAULT (code=%u)\n",
               (unsigned)mos_now_ms(), (unsigned)e->arg);
        MOS_TRAN(ao, ST_ERROR);
    default:
        return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t st_idle(mos_ao_t *ao, const mos_evt_t *e) {
    device_ctx_t *ctx = (device_ctx_t *)ao->user;
    switch (e->sig) {
    case MOS_SIG_ENTRY:
        printf("[t=%u] IDLE: ready\n", (unsigned)mos_now_ms());
        return MOS_EVT_OK;
    case SIG_START:
        /* 推荐在源事件迁移前先装载定时器，失败时直接收敛到安全态 */
        ctx->work_timer = mos_post_later(ao, 500u, SIG_DONE, 0u, NULL);
        if (ctx->work_timer == 0u) {
            MOS_TRAN(ao, ST_ERROR);
        }
        MOS_TRAN(ao, ST_WORK);
    default:
        return MOS_EVT_SUPER;
    }
}

static mos_evt_rc_t st_work(mos_ao_t *ao, const mos_evt_t *e) {
    device_ctx_t *ctx = (device_ctx_t *)ao->user;
    switch (e->sig) {
    case MOS_SIG_ENTRY:
        printf("[t=%u] WORK: started (timer=%u)\n",
               (unsigned)mos_now_ms(), (unsigned)ctx->work_timer);
        return MOS_EVT_OK;
    case MOS_SIG_EXIT:
        if (ctx->work_timer != 0u) {
            (void)mos_time_cancel(ctx->work_timer);
            ctx->work_timer = 0u;
            printf("[t=%u] WORK: timer cancelled\n", (unsigned)mos_now_ms());
        }
        return MOS_EVT_OK;
    case SIG_DONE:
        ctx->work_timer = 0u;
        ctx->cycles++;
        printf("[t=%u] WORK: done (cycles=%u)\n",
               (unsigned)mos_now_ms(), (unsigned)ctx->cycles);
        MOS_TRAN(ao, ST_IDLE);
    default:
        return MOS_EVT_SUPER; /* 未处理事件（如 SIG_FAULT）冒泡到 ST_ACTIVE */
    }
}

static mos_evt_rc_t st_error(mos_ao_t *ao, const mos_evt_t *e) {
    switch (e->sig) {
    case MOS_SIG_ENTRY:
        printf("[t=%u] ERROR: safe mode\n", (unsigned)mos_now_ms());
        return MOS_EVT_OK;
    case SIG_RESET:
        printf("[t=%u] ERROR: reset -> IDLE\n", (unsigned)mos_now_ms());
        MOS_TRAN(ao, ST_IDLE);
    default:
        return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_dev_states[ST_COUNT] = {
    [ST_ROOT]   = MOS_STATE(MOS_HSM_ROOT_PARENT, st_root),
    [ST_ACTIVE] = MOS_STATE(ST_ROOT, st_active),
    [ST_IDLE]   = MOS_STATE(ST_ACTIVE, st_idle),
    [ST_WORK]   = MOS_STATE(ST_ACTIVE, st_work),
    [ST_ERROR]  = MOS_STATE(ST_ROOT, st_error),
};

static mos_ao_t     g_dev_ao;
static mos_evt_t    g_dev_queue[8];
static device_ctx_t g_dev_ctx;

int main(void) {
    const mos_ao_cfg_t cfg = {
        .name        = "device",
        .user        = &g_dev_ctx,
        .queue_buf   = g_dev_queue,
        .states      = g_dev_states,
        .queue_size  = 8u,
        .state_count = ST_COUNT,
        .initial     = ST_IDLE,
        .prio        = 1u,
        .pthre       = 0u,
    };

    if (!mos_init() || !mos_ao_init(&g_dev_ao, &cfg) || !mos_start()) {
        return 1;
    }

    /* 1. 正常完成一次 500 ms 工作周期 */
    (void)mos_post(&g_dev_ao, SIG_START, 0u, NULL);
    drain_events();
    mos_tick_advance(500u);
    drain_events();

    /* 2. 工作中注入故障（在 ST_WORK 内冒泡给 ST_ACTIVE 处理） */
    (void)mos_post(&g_dev_ao, SIG_START, 0u, NULL);
    drain_events();
    mos_tick_advance(200u);
    (void)mos_post(&g_dev_ao, SIG_FAULT, 42u, NULL);
    drain_events();

    /* 3. 复位恢复 */
    (void)mos_post(&g_dev_ao, SIG_RESET, 0u, NULL);
    drain_events();
    return 0;
}
```

分别在 `COOP` 或 `PREEMPT` 下编译并运行（零额外依赖）：

```bash
gcc -std=c99 -Wall -Wextra -Werror -DMOS_KERNEL=MOS_KERNEL_COOP -I mos \
    mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c quickstart.c -o quickstart && ./quickstart
```

期望输出（切换 `MOS_KERNEL_PREEMPT` 并改链 `mos/mos_preempt.c` 结果一致）：

```text
[t=0] ACTIVE: enter
[t=0] IDLE: ready
[t=0] WORK: started (timer=257)
[t=500] WORK: done (cycles=1)
[t=500] IDLE: ready
[t=500] WORK: started (timer=513)
[t=700] ACTIVE: caught SIG_FAULT (code=42)
[t=700] WORK: timer cancelled
[t=700] ACTIVE: exit
[t=700] ERROR: safe mode
[t=700] ERROR: reset -> IDLE
[t=700] ACTIVE: enter
[t=700] IDLE: ready
```

重点观察 `t=700` 这四行：`SIG_FAULT` 在 `ST_WORK` 未被 `case` 捕获，因返回 `MOS_EVT_SUPER` 自动冒泡到 `ST_ACTIVE`；随后内核先退 `ST_WORK`（可靠取消尚未到期的定时器）、再退 `ST_ACTIVE`（`ST_ROOT` 作为 LCA 保持不变），最后进入 `ST_ERROR`。无论未来在 `ST_ACTIVE` 下新增多少子状态，故障清理路径都只需写一份。

## 4. 四个高频进阶能力

### 发布 / 订阅（解耦多 AO 广播）

```c
enum { TOPIC_SENSOR = 0 };
enum { SIG_DATA = 1 };

(void)mos_subscribe(&g_ao, TOPIC_SENSOR);
(void)mos_publish(TOPIC_SENSOR, SIG_DATA, 25u, NULL);
```

### 延迟事件回放（Defer / Recall）

当 AO 处于“忙于当前事务、暂时不能处理新请求”的状态时，可先把事件存到静态 `mos_defer_t`，待回到空闲态再回放：

```c
static mos_defer_t g_defer;
static mos_evt_t   g_defer_buf[4];

(void)mos_defer_init(&g_defer, g_defer_buf, 4u);  /* 初始化阶段 */
(void)mos_defer(ao, &g_defer, e);                 /* 忙碌态暂存 */
(void)mos_recall(ao, &g_defer);                   /* 空闲态回放一条到队首 */
```

### 历史状态（`MOS_ENABLE_HSM_HISTORY=1`）

开启宏后为 `mos_ao_cfg_t` 传入与 `state_count` 等长的静态 `uint8_t` 数组（独立 HSM 或正交组件优先用带编译期检查的 `MOS_HSM_HIST_BIND_ARR(&hsm, buf)` 或 `mos_ao_comp_init_hist()`）：

```c
static uint8_t g_hist[ST_COUNT];

/* mos_ao_cfg_t 中补齐：.hist_len = (uint8_t)sizeof(g_hist), .hist = g_hist */
MOS_TRAN_HIST(ao, ST_ACTIVE);         /* 深历史恢复到上次叶子状态 */
/* 或 MOS_TRAN_HIST_SHALLOW(ao, ST_ACTIVE); 浅历史恢复到直接子态 */
```

### 正交组件（同一 AO 内管理多个同构子状态机）

当需要复用同一张状态表（例如多路按键、双腿电机）时，不必为每个实例消耗独立 AO 优先级；完整可参考 [`mos/examples/walkbot/`](../mos/examples/walkbot/README.md)：

```c
static mos_hsm_t g_leg_left;

(void)mos_ao_comp_init(&g_ao, &g_leg_left, g_comp_states, COMP_COUNT, COMP_IDLE);
mos_ao_comp_dispatch(ao, e);          /* 在容器 AO 回调中按注册顺序扇出 */
(void)mos_hsm_stop(ao, &g_leg_left);  /* 需要时单独停掉某个组件 */
```

## 5. 移植到 MCU 工程的最小清单

1. **引入源码**：
   - CMake 工程直接 `add_subdirectory()` 并链接 `mos::core`（按需加 `mos::common` 和具体 `mos::mos_*_template`）。
   - Keil（AC5 / AC6）、IAR 或 Makefile 工程加入 `mos_core.c`、`mos_hsm.c` 与 `mos_coop.c` / `mos_preempt.c`，添加头路径 `mos/`；不要把 `mos/tests/`、`mos_common/tests/` 编入目标固件。
2. **库外配置覆盖**：推荐通过 `-DMOS_USER_CONF_FILE="app_mos_conf.h"`，或在 include 路径新建 `mos_user_conf.h`（支持 `__has_include` 时自动生效），设置 `MOS_KERNEL`、`MOS_MAX_AO` 及各类 `MOS_ENABLE_*` 裁剪宏。`mos_common` 同理支持 `MOS_COMMON_USER_CONF_FILE` / `mos_common_user_conf.h`。
3. **接通时基与主循环**：在 `SysTick_Handler` 中依次调用 `mos_isr_enter()` → `mos_tick_advance(1u)` → `mos_isr_exit()`；初始化顺序固定为 `mos_init()` → 各模块 `mos_ao_init()` → `mos_start()` → 主循环调用 `mos_run()`。
4. **按需覆写弱钩子**：覆写 `mos_idle_hook()` 执行 `__WFI()` 省电；覆写 `mos_progress_hook()` 做任务推进喂狗；覆写 `mos_on_overflow()` / `mos_on_assert()` 记录现场。
5. **Cortex-M3 / M4 与 AC6 特别检查**：
   - M0 / M0+ 仅使用 `MOS_PORT_CRIT_PRIMASK`；M3 / M4 启用 `MOS_PORT_CRIT_MODE=1u`（`BASEPRI`）时，把 NVIC 分组设为**全抢占优先级（无子优先级）**，并避免高于 `MOS_PORT_BASEPRI_PRIO` 的零延迟 ISR 调用 MOS API。
   - 使用 `PREEMPT` 时，为 MSP 预留 `ISR + 嵌套 AO` 的栈深度。
   - 使用 Arm Compiler 6（`armclang`）并启用 `mos_common/mos_fault_record.c` 时，在 `.sct` scatter 文件中将 `.bss.noinit` 放进 `UNINIT` 执行域，避免复位启动代码清零故障快照。

## 6. 新手常见踩坑排查

| 现象 | 常见原因 | 处理方式 |
| --- | --- | --- |
| 定时器返回 `0` 或到期事件丢失 | 定时器池容量不足，或目标 AO 队列已满（满队不重试，`MOS_TIMER_MAX_POST_RETRIES` 已移除） | 在迁移前判 `timer_id != 0` 并处理失败；结合 `mos_queue_high_water()` 调大队列容量。 |
| `mos_hsm_transition_to()` 返回 `false` | 在 ISR 中调用、跨 AO 操作别人的 HSM，或状态表未启动 | 仅在目标 HSM 所属 AO 的任务上下文派发回调内发起迁移；跨 AO 改发事件。 |
| 开启 `MOS_ENABLE_HSM_HISTORY=1` 初始化失败 | 传了 `hist` 却忘记配 `hist_len >= state_count`，或 `hist == NULL` 但 `hist_len != 0` | 使用 `MOS_HSM_HIST_BIND_ARR()`，或在 `mos_ao_cfg_t` 中成对设置 `hist` 与 `hist_len`。 |
| 链接时报 `mos_trace_*` 或 `mos_on_assert` 重定义 | 把 `mos_log_trace.c` 和自定义强钩子同时加入了工程 | 仅在需要把 trace 桥接到 `mos_log` 时编入 `mos_log_trace.c`。 |
| 编译 `mos_cal_service.c` 提示找不到 `mos_calendar.h` | 缺少 `mos_common/` 头路径或未启用 `mos_calendar.c` | 不用墙钟日历时移除 `mos_cal_service.c`（保持 `MOS_ENABLE_CAL_SERVICE=0`）；需要时同时加入 `mos_common/`。 |
| 子状态事件没有触发父状态处理 | `default:` 分支误返回了 `MOS_EVT_IGNORED` | 需要冒泡给父状态时返回 `MOS_EVT_SUPER`；`MOS_EVT_IGNORED` 只在根态或明确吞掉事件时使用。 |

## 7. 下一步阅读

- 完整内核语义、裁剪宏与剖析说明：[mos/README.md](../mos/README.md)
- 30 个零依赖通用组件清单与单测入口：[mos_common/README.md](../mos_common/README.md)
- 定时器句柄位宽、回绕与 tickless 移植：[mos_common/TIMERS.md](../mos_common/TIMERS.md)
- 直接复用 12 个外设服务状态机模板：[mos/templates/README.md](../mos/templates/README.md)
- 按外设/场景浏览 16 个示例与 `walkbot/`：[mos/examples/README.md](../mos/examples/README.md)
- 参与贡献与本地验证约定：[CONTRIBUTING.md](../CONTRIBUTING.md)
