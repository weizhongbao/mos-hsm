<p align="center">
  <img src="docs/images/banner.svg" alt="mos-hsm — 纯 C99 静态主动对象与分层状态机框架" width="100%">
</p>

<p align="center">
  <strong>简体中文</strong> &nbsp;|&nbsp; <a href="README_EN.md">English</a>
</p>

<p align="center">
  <a href="https://github.com/weizhongbao/mos-hsm/actions/workflows/ci.yml">
    <img src="https://github.com/weizhongbao/mos-hsm/actions/workflows/ci.yml/badge.svg" alt="CI">
  </a>
</p>

# mos-hsm

纯 C99 编写的静态分配主动对象（Active Object, AO）与分层状态机（HSM）嵌入式框架，面向资源受限 MCU，零动态内存分配。

同一套 API 通过编译期宏 `MOS_KERNEL` 切换两种调度内核：

- `MOS_KERNEL_COOP`（默认）：协作式调度，事件按优先级逐个完成（RTC），事件之间不抢占。
- `MOS_KERNEL_PREEMPT`：抢占式调度，任务上下文 `post()` 后更高优先级 AO 在同一执行流内立即抢占，支持抢占阈值（`pthre`）与调度锁（`mos_sched_lock()`）。

`mos_common/` 对 `mos/` **完全零依赖**，可单独挑取算法/存储模块复用；`mos/` 内核本体（`mos_core.c` / `mos_hsm.c` / `mos_coop.c` / `mos_preempt.c`）也不依赖 `mos_common/`（仅可选模块 `mos_cal_service` 引用了 `mos_common/mos_calendar.h/.c`）。

## 架构与调度概览

![mos-hsm 分层架构与依赖边界](docs/images/architecture.svg)

![MOS_KERNEL_COOP 与 MOS_KERNEL_PREEMPT 调度时序对比](docs/images/coop-vs-preempt.svg)

## 文档索引

- 新手入门指南（含可运行主机示例与排查表）：[docs/getting-started.md](docs/getting-started.md)
- 英文入口页：[README_EN.md](README_EN.md)
- 内核与 HSM 语义说明：[mos/README.md](mos/README.md)
- 无内核依赖通用组件清单：[mos_common/README.md](mos_common/README.md)
- 定时器布局、回绕与 tickless 移植：[mos_common/TIMERS.md](mos_common/TIMERS.md)
- 12 个硬件服务模板接入指南：[mos/templates/README.md](mos/templates/README.md)
- 使用示例与说明：[mos/examples/README.md](mos/examples/README.md)
- 变更记录：[CHANGELOG.md](CHANGELOG.md)
- 贡献指南：[CONTRIBUTING.md](CONTRIBUTING.md)
- 安全策略与漏洞反馈：[SECURITY.md](SECURITY.md)

## 目录结构

```text
mos-hsm/
├── mos/                     # AO + HSM 内核及可选模块（log/shell/pool/heap/ref/cfg_ab/prof/fmt）
│   ├── examples/            # 外设服务、状态机与 walkbot 正交组件示例
│   ├── templates/           # 12 个可裁剪硬件服务模板与移植参考（cw32l012 tickless / cortex_m DWT）
│   └── tests/               # 主机双模式自测套件与 ARM 模板编译脚本
├── mos_common/              # 30 个独立 C99 通用组件（ring/crc/nvs/frb/ota/modbus/pid/sha256 等）
│   └── tests/               # 28 个通用组件主机自测（含 NVS/FRB 掉电模拟）
├── docs/
│   ├── getting-started.md   # 面向新用户的入门教程与进阶片段
│   └── images/              # 5 张 SVG 横幅与架构 / 调度 / HSM / 事件流示意图
├── .github/                 # CI 工作流（Host/CMake/Cortex-M 矩阵）与 Issue / PR 模板
├── CMakeLists.txt           # 导出 mos::core、mos::common、mos::templates 与按需模板 target
├── README_EN.md             # 英文入口文档
├── CHANGELOG.md
├── CONTRIBUTING.md          # 代码规范、本地验证与 PR 提交流程
├── SECURITY.md              # 安全边界说明与私密漏洞上报指引
└── LICENSE                  # MIT + NO CLAUDE License (MITNC-1.0)
```

## 快速开始（宿主机）

在 Linux / macOS（需安装 `gcc` 与 `bash`）下可直接运行全量主机自测（覆盖 `COOP` / `PREEMPT` 双内核、ASan 与 UBSan）：

```bash
bash mos/tests/run_all.sh san
```

也可以单条命令快速编译并运行核心自测：

```bash
gcc -std=c99 -Wall -Wextra -I mos -I mos/tests mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/tests/mos_selftest.c -o mos_selftest && ./mos_selftest
```

## 接入方式

### 1. CMake（推荐，适用于 Git submodule / FetchContent）

```cmake
set(MOS_KERNEL "COOP" CACHE STRING "" FORCE) # 或 PREEMPT
set(MOS_USER_CONF_FILE "app_mos_conf.h" CACHE STRING "" FORCE)
add_subdirectory(third_party/mos-hsm)

target_link_libraries(firmware PRIVATE mos::core mos::common)
# 如需具体服务模板，按需链接并在应用中实现对应 port 回调：
# target_link_libraries(firmware PRIVATE mos::mos_uart_service_template)
```

`mos_conf.h` 与 `mos_common_conf.h` 均支持三种覆盖方式（无需修改库内源码）：

1. 通过 `-DMOS_USER_CONF_FILE="app_mos_conf.h"` / `-DMOS_COMMON_USER_CONF_FILE="app_common_conf.h"` 指定外部配置头。
2. 在编译器支持 `__has_include` 时，直接将 `mos_user_conf.h` / `mos_common_user_conf.h` 放到工程 include 路径中自动加载。
3. 在编译选项中使用 `-D` 单独覆盖同名宏。

### 2. 手动拷贝到 Keil / IAR / Makefile 工程

将内核必需的 `mos_core.c`、`mos_hsm.c`、`mos_coop.c` / `mos_preempt.c`（以及实际使用的可选模块，如 `mos_log.c`、`mos_shell.c`、`mos_pool.c`）与 `mos/` 头文件路径加入工程；注意 `mos_log_trace.c` 会以强符号覆盖内核 `mos_trace_*` / `mos_on_assert` 弱钩子，仅在需要日志 trace 桥接时加入，`mos_cal_service.c` 需同时提供 `mos_common/` 头路径与 `mos_calendar.c`。`mos_common/*.c` 可直接按需加入（全部自测均位于各自的 `tests/` 目录）。

## MCU 最小示例

```c
#include "mos.h"

enum { SIG_BLINK = 1 };
enum { ST_ROOT = 0, ST_OFF, ST_ON, ST_COUNT };

static mos_evt_rc_t st_root(mos_ao_t *ao, const mos_evt_t *e) {
    (void)ao; (void)e;
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t st_off(mos_ao_t *ao, const mos_evt_t *e) {
    if (e->sig == MOS_SIG_ENTRY) {
        (void)mos_post_later(ao, 500u, SIG_BLINK, 0u, NULL);
        return MOS_EVT_OK;
    }
    if (e->sig == SIG_BLINK) {
        MOS_TRAN(ao, ST_ON);
    }
    return MOS_EVT_IGNORED;
}

static mos_evt_rc_t st_on(mos_ao_t *ao, const mos_evt_t *e) {
    if (e->sig == MOS_SIG_ENTRY) {
        (void)mos_post_later(ao, 500u, SIG_BLINK, 0u, NULL);
        return MOS_EVT_OK;
    }
    if (e->sig == SIG_BLINK) {
        MOS_TRAN(ao, ST_OFF);
    }
    return MOS_EVT_IGNORED;
}

static const mos_state_t g_blink_states[ST_COUNT] = {
    [ST_ROOT] = MOS_STATE(MOS_HSM_ROOT_PARENT, st_root),
    [ST_OFF]  = MOS_STATE(ST_ROOT, st_off),
    [ST_ON]   = MOS_STATE(ST_ROOT, st_on),
};

static mos_ao_t  g_blink_ao;
static mos_evt_t g_blink_queue[8];

void SysTick_Handler(void) {
    mos_isr_enter();
    mos_tick_advance(1u);
    mos_isr_exit();
}

int main(void) {
    mos_ao_cfg_t cfg = {
        .name        = "blink",
        .user        = NULL,
        .queue_buf   = g_blink_queue,
        .states      = g_blink_states,
        .queue_size  = 8u,
        .state_count = ST_COUNT,
        .initial     = ST_OFF,
        .prio        = 1u,
        .pthre       = 0u,
    };
    mos_init();
    if (!mos_ao_init(&g_blink_ao, &cfg)) {
        for (;;) {}
    }
    mos_start();
    for (;;) {
        mos_run();
    }
}
```

## 编译器与移植支持

| 编译器 / 平台 | 状态 | 说明 |
| --- | --- | --- |
| GCC / Clang（ARM Cortex-M & 宿主机） | 支持 | Cortex-M 默认内联 PRIMASK 临界区，可选 BASEPRI |
| Arm Compiler 6 / AC6 (`armclang`, `__ARMCC_VERSION >= 6010050`) | 支持 | 走 GNU/Clang 语义路径（`__attribute__((weak))`、`__asm__ volatile`、`dsb/isb 0xF` 与 `CLZ`） |
| Arm Compiler 5 / AC5 (`armcc`, `__CC_ARM`) | 支持 | 内置 `__TARGET_ARCH_*` / `__TARGET_CPU_*` 识别、临界区与 `__clz()` 分支 |
| IAR EWARM (`__ICCARM__`) | 支持 | 通过 `<intrinsics.h>` 提供临界区与 ARMv7-M+ 的 `__CLZ()` 分支 |
| MSVC (`_MSC_VER`) | 未适配 | `mos/mos_port.h` 暂不含 MSVC 分支 |
| 非 Cortex-M 架构 | 自定义 port | 定义 `MOS_PORT_ARCH_CUSTOM` 并提供临界区强符号 |

### Cortex-M0 / M3 / M4 移植要点

- **单头文件覆盖，无需独立汇编 port**：`mos/mos_port.h` 统一支持 Cortex-M0 / M0+ / M1 / M3 / M4 / M7 / M23 / M33（宏名 `MOS_PORT_ARCH_ARM_PRIMASK` 为兼容旧配置保留，同时包含 ARMv7-M 及以上的 `BASEPRI` 模式）。`MOS_PORT_MSB32()` 在 GCC / Clang / AC6、IAR 与 AC5 的 ARMv7-M+ 上走硬件 `CLZ`，在 M0 / M0+ 自动回退到 16 字节查表。
- **`PREEMPT` 在 `mos_isr_exit()` 内同步激活**：抢占模式为单栈 RTC 嵌套执行，不经 `PendSV` 退回 Thread 模式。中断投递触发的高优先级 AO 会在最外层 `mos_isr_exit()` 中运行，沿用对应中断优先级与 MSP 栈；请保持 handler 短小，并为 MSP 预留 `ISR + 嵌套 AO` 栈深度。
- **M3 / M4 的 `BASEPRI` 与 NVIC 分组约定**：M0 / M0+ 仅支持 `MOS_PORT_CRIT_PRIMASK`（误配 `BASEPRI` 会触发编译期 `#error`）；M3 / M4 启用 `MOS_PORT_CRIT_MODE=1u`（`BASEPRI`）及 `MOS_PORT_CHECK_ISR_PRIO=1u` 时，请将 NVIC 优先级分组设为**全抢占优先级（无子优先级）**，并确保优先级数值小于 `MOS_PORT_BASEPRI_PRIO` 的高紧急度 ISR 不调用会进入临界区的 MOS / `mos_common` API。
- **可选外设参考**：`MOS_ENABLE_PROF=1` 时，M3 / M4 可直接参考零 CMSIS 依赖的 [`mos/templates/ports/cortex_m/mos_cm_dwt_prof.h`](mos/templates/ports/cortex_m/mos_cm_dwt_prof.h)（M0 / M0+ 无 DWT，需改用通用定时器）。
- **AC6 (`armlink`) 额外提示**：若启用 `mos_common/mos_fault_record.c` 跨复位保存快照，AC6 下默认段为 `.bss.noinit`，需在 `.sct` scatter 文件中将其放入 `UNINIT` 执行域以免启动代码清零；`MOS_FAULT_HANDLER_DEFINE` 已改用无操作数基础汇编 + trampoline 以兼容 Clang / AC6 的 `naked` 函数限制。
- **Tickless 参考**：`mos/templates/ports/cw32l012/` 为普通 Sleep tickless 寄存器参考实现，依赖厂商库头文件 `cw32l012_btim.h` 与 `cw32l012_sysctrl.h`（本仓库未打包厂商 SDK）。

## 版本与协议

- 当前版本宏：`MOS_VERSION_STR`（`"0.1.0"`），定义于 `mos/mos.h`。
- 若启用了 `MOS_ENABLE_HSM_HISTORY=1`，需通过 `mos_ao_cfg_t.hist_len`、`mos_ao_comp_init_hist()` 或 `mos_hsm_hist_bind()` 传入历史缓冲长度（推荐使用带编译期校验的 `MOS_HSM_HIST_BIND_ARR()`）。
- 本项目采用 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE)（SPDX: `LicenseRef-MITNC-1.0`）发布，允许除 Excluded Party 外的个人与机构自由使用、修改与商用（属 source-available 许可，非 OSI 认证开源许可）。
