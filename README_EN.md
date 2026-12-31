<p align="center">
  <img src="docs/images/banner.svg" alt="mos-hsm — Pure C99 Static Active Object &amp; Hierarchical State Machine Framework" width="100%">
</p>

<p align="center">
  <a href="README.md">简体中文</a> &nbsp;|&nbsp; <strong>English</strong>
</p>

<p align="center">
  <a href="https://github.com/weizhongbao/mos-hsm/actions/workflows/ci.yml">
    <img src="https://github.com/weizhongbao/mos-hsm/actions/workflows/ci.yml/badge.svg" alt="CI">
  </a>
</p>

# mos-hsm

A pure C99, statically allocated **Active Object (AO)** and **Hierarchical State Machine (HSM)** framework for resource-constrained microcontrollers — zero dynamic memory allocation across the core and utility library.

Select between two scheduling kernels at compile time via `MOS_KERNEL` without changing application code:

- `MOS_KERNEL_COOP` *(default)*: Cooperative scheduler dispatching queued events strictly by priority, Run-to-Completion (RTC), with no preemption between events.
- `MOS_KERNEL_PREEMPT`: Single-stack preemptive RTC scheduler. Task-context `mos_post()` synchronously preempts into a higher-priority AO (honoring preemption threshold `pthre` and `mos_sched_lock()`); ISR-triggered activation runs synchronously in the outermost `mos_isr_exit()` with no `PendSV` assembly required.

`mos_common/` has **zero dependency** on `mos/`, so you can cherry-pick individual protocol, storage, or control modules for any C99 firmware project. The core kernel (`mos_core.c`, `mos_hsm.c`, `mos_coop.c`, `mos_preempt.c`) likewise does not depend on `mos_common/` (only the optional `mos_cal_service` module includes `mos_common/mos_calendar.h/.c`).

## Architecture Overview

![mos-hsm layered architecture](docs/images/architecture.svg)

## COOP vs. PREEMPT

![MOS_KERNEL_COOP vs MOS_KERNEL_PREEMPT timeline](docs/images/coop-vs-preempt.svg)

## Documentation

> Note: Detailed module manuals and the step-by-step tutorial are currently written in Simplified Chinese and will be progressively expanded in English.

- Getting-started tutorial (walkthrough + runnable host demo, Chinese): [docs/getting-started.md](docs/getting-started.md)
- Kernel & HSM semantics manual (Chinese): [mos/README.md](mos/README.md)
- Standalone `mos_common` module catalog (30 modules, Chinese): [mos_common/README.md](mos_common/README.md)
- Timer layout, wrap-around & tickless porting notes (Chinese): [mos_common/TIMERS.md](mos_common/TIMERS.md)
- 12 reusable hardware service templates (Chinese): [mos/templates/README.md](mos/templates/README.md)
- Modeling examples & notes (Chinese): [mos/examples/README.md](mos/examples/README.md)
- Changelog (Chinese): [CHANGELOG.md](CHANGELOG.md)
- Contributing guide (Chinese): [CONTRIBUTING.md](CONTRIBUTING.md)
- Security policy & vulnerability reporting (Chinese): [SECURITY.md](SECURITY.md)

## Repository Layout

```text
mos-hsm/
├── mos/                     # AO + HSM dual-kernel core and optional runtime modules
│   ├── examples/            # 16 C99 demos, 4 notes, and walkbot/ orthogonal component demo
│   ├── templates/           # 12 hardware service templates & port refs (cw32l012 / cortex_m DWT)
│   └── tests/               # Host COOP/PREEMPT selftests & ARM Cortex-M0+ template build script
├── mos_common/              # 30 zero-dependency C99 utility modules (ring/crc/nvs/frb/ota/modbus/...)
│   └── tests/               # 28 host selftests (including NVS/FRB power-fail simulation)
├── docs/
│   ├── getting-started.md   # Step-by-step getting-started tutorial (Chinese)
│   └── images/              # SVG banner and architecture / scheduling / HSM / event-flow diagrams
├── .github/                 # CI workflows (Host / CMake / Cortex-M matrix) & Issue / PR templates
├── CMakeLists.txt           # Exports mos::core, mos::common, mos::templates & per-template targets
├── README.md                # Primary README (Simplified Chinese)
├── README_EN.md             # This file
├── CHANGELOG.md
├── CONTRIBUTING.md
├── SECURITY.md
└── LICENSE                  # MIT + NO CLAUDE License (MITNC-1.0)
```

## Quick Start (Host)

On Linux / macOS / WSL (requires `gcc` and `bash`), run the full host suite across both `COOP` and `PREEMPT` with ASan and UBSan enabled (covering both `mos/tests/` and all 28 tests in `mos_common/tests/`):

```bash
bash mos/tests/run_all.sh san
```

Or compile and run the core selftest with a single command:

```bash
gcc -std=c99 -Wall -Wextra -I mos -I mos/tests mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/tests/mos_selftest.c -o mos_selftest && ./mos_selftest
```

## Integration

### 1. CMake (Recommended for Git Submodule / FetchContent)

```cmake
set(MOS_KERNEL "COOP" CACHE STRING "" FORCE) # or PREEMPT
set(MOS_USER_CONF_FILE "app_mos_conf.h" CACHE STRING "" FORCE)
add_subdirectory(third_party/mos-hsm)

target_link_libraries(firmware PRIVATE mos::core mos::common)
# Link individual service templates on demand and implement their port callbacks:
# target_link_libraries(firmware PRIVATE mos::mos_uart_service_template)
```

Both `mos_conf.h` and `mos_common_conf.h` support non-intrusive external overrides (no need to edit vendored files):

1. Pass `-DMOS_USER_CONF_FILE="app_mos_conf.h"` / `-DMOS_COMMON_USER_CONF_FILE="app_common_conf.h"`.
2. On compilers supporting `__has_include`, place `mos_user_conf.h` / `mos_common_user_conf.h` anywhere on your include path for automatic inclusion.
3. Override individual `#ifndef`-guarded macros via `-D` compiler flags.

### 2. Manual Copy (Keil MDK / IAR / Makefile)

Add `mos_core.c`, `mos_hsm.c`, `mos_coop.c` / `mos_preempt.c` (plus any optional modules you use, such as `mos_log.c`, `mos_shell.c`, or `mos_pool.c`) and include directory `mos/`. Note two caveats:

- `mos_log_trace.c` provides strong definitions that override the kernel's weak `mos_trace_*` / `mos_on_assert` hooks — include it only when bridging trace output to `mos_log`.
- `mos_cal_service.c` requires the `mos_common/` include path and `mos_common/mos_calendar.c`.
- All unit tests live under `mos/tests/` and `mos_common/tests/` so you can safely add library `.c` files without pulling tests into firmware.

## Minimal MCU Example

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

## Compiler & Port Support

| Compiler / Target | Status | Notes |
| --- | --- | --- |
| GCC / Clang (ARM Cortex-M & Host) | Supported | Inline `PRIMASK` critical section by default on Cortex-M; optional `BASEPRI` on ARMv7-M+ |
| Arm Compiler 6 / AC6 (`armclang`, `__ARMCC_VERSION >= 6010050`) | Supported | Uses GNU/Clang path (`__attribute__((weak))`, `__asm__ volatile`, `dsb/isb 0xF`, `__builtin_clz`) |
| Arm Compiler 5 / AC5 (`armcc`, `__CC_ARM`) | Supported | Built-in `__TARGET_ARCH_*` / `__TARGET_CPU_*` detection, critical sections, and `__clz()` |
| IAR EWARM (`__ICCARM__`) | Supported | `<intrinsics.h>` critical sections and ARMv7-M+ `__CLZ()` |
| MSVC (`_MSC_VER`) | Not ported | No MSVC branch in `mos/mos_port.h` yet |
| Non-Cortex-M architectures | Custom port | Define `MOS_PORT_ARCH_CUSTOM` and supply critical-section symbols |

### Key Cortex-M0 / M3 / M4 & AC6 Notes

- **Single header, no assembly port files**: `mos/mos_port.h` covers Cortex-M0 / M0+ / M1 / M3 / M4 / M7 / M23 / M33 (`MOS_PORT_ARCH_ARM_PRIMASK` is kept as the macro name for backward compatibility and also houses `BASEPRI` mode for ARMv7-M+). `MOS_PORT_MSB32()` uses hardware `CLZ` on ARMv7-M+ across GCC / Clang / AC6, IAR, and AC5, and automatically falls back to a 16-byte nibble lookup table on Cortex-M0 / M0+.
- **Synchronous `PREEMPT` activation in `mos_isr_exit()`**: Because preemption nests on a single stack without `PendSV`, a higher-priority AO readied from an ISR executes inside the outermost `mos_isr_exit()` at that interrupt's priority using MSP. Keep handlers short and size MSP for `ISR + nested AO` depth.
- **`BASEPRI` & NVIC priority grouping (M3 / M4+)**: Cortex-M0 / M0+ only allow `MOS_PORT_CRIT_PRIMASK` (selecting `BASEPRI` raises a compile-time `#error`). When enabling `MOS_PORT_CRIT_MODE=1u` (`BASEPRI`) and `MOS_PORT_CHECK_ISR_PRIO=1u`, configure NVIC priority grouping for **preempt priority bits only (zero subpriority bits)**, and ensure urgent ISRs with numerically smaller priority than `MOS_PORT_BASEPRI_PRIO` never call MOS / `mos_common` APIs that enter critical sections.
- **Optional DWT cycle profiler**: For `MOS_ENABLE_PROF=1` on Cortex-M3 / M4, see the zero-CMSIS reference header [`mos/templates/ports/cortex_m/mos_cm_dwt_prof.h`](mos/templates/ports/cortex_m/mos_cm_dwt_prof.h) (M0 / M0+ lack DWT; use a hardware timer instead).
- **AC6 (`armlink`) note**: When keeping reset snapshots with `mos_common/mos_fault_record.c`, AC6 defaults to section `.bss.noinit`; place it in an `UNINIT` execution region inside your `.sct` scatter file so startup code does not zero-initialize it. `MOS_FAULT_HANDLER_DEFINE` uses operand-less basic asm plus an `extern "C"` trampoline to satisfy Clang / AC6 `naked` function restrictions.
- **Tickless reference**: [`mos/templates/ports/cw32l012/`](mos/templates/ports/cw32l012/README.md) provides a plain-Sleep tickless reference requiring vendor headers `cw32l012_btim.h` and `cw32l012_sysctrl.h` (vendor SDK not bundled).

## Version & License

- Version macro: `MOS_VERSION_STR` (`"0.1.0"`), defined in `mos/mos.h`.
- When `MOS_ENABLE_HSM_HISTORY=1`, always supply the buffer length via `mos_ao_cfg_t.hist_len`, `mos_ao_comp_init_hist()`, or `mos_hsm_hist_bind()` (prefer the compile-time-checked `MOS_HSM_HIST_BIND_ARR()`).
- Licensed under the [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE) (`SPDX-License-Identifier: LicenseRef-MITNC-1.0`, source-available; grants MIT-style rights including commercial use to everyone except Excluded Parties defined in Section 2).
