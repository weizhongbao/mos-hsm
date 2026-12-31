# Changelog

本项目遵循 [Semantic Versioning](https://semver.org/)，首个版本 `0.1.0` 起公开维护变更记录。

## [Unreleased]

### Changed
- 将项目许可协议由 MIT 变更为 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE)（`Copyright (c) 2026 mos-hsm authors`），并将全仓 `.c` / `.h` 许可头统一更新为 `SPDX-License-Identifier: LicenseRef-MITNC-1.0`。
- 统一补齐 `mos_common/` 公共模块与注释：`mos_crc` 新增带初值流式接口并拆分 `CRC16-CCITT-FALSE` / `CRC16-XMODEM`；`mos_ota` 强制 Boot 写后回读 App 区校验 CRC 并补充 `mos_ota_begin_trailer` / `mos_ota_capacity` / `mos_ota_boot_write_result` 与 `MOS_OTA_RESULT_BAD_MODEL`；`mos_nvs` 去除底层内置魔数写入并改用 `MOS_NVS_RESERVED_ID`；清理多处陈旧或内部移植注释。

## [0.1.0] - 2026-12-14

### Added
- 独立拆分 `mos/`（AO + HSM 双内核与可选运行时组件）、`mos/templates/`（12 个硬件服务模板与移植参考）、`mos/examples/` 与 `mos_common/`（30 个无内核依赖 C99 通用组件）。
- 在 `mos/mos.h` 新增语义化版本宏 `MOS_VERSION_MAJOR`、`MOS_VERSION_MINOR`、`MOS_VERSION_PATCH`、`MOS_VERSION_NUMBER` 与 `MOS_VERSION_STR`。
- 在 `mos/mos_conf.h` 与 `mos_common/mos_common_conf.h` 新增无侵入式外部配置钩子 `MOS_USER_CONF_FILE` / `MOS_COMMON_USER_CONF_FILE`（支持 `__has_include` 的编译器自动加载 `mos_user_conf.h` / `mos_common_user_conf.h`）。
- 新增顶层 `README.md`、`README_EN.md`、`docs/getting-started.md`、`docs/images/`（5 张 SVG 横幅与架构/调度/HSM/事件流图）、`LICENSE`（MIT，预留版权人占位）、`CONTRIBUTING.md`、`SECURITY.md`、`CMakeLists.txt`、`.github/workflows/ci.yml`（含 Cortex-M0 / M0+ / M3 / M4 交叉编译矩阵，覆盖 `BASEPRI`、`MOS_PORT_CHECK_ISR_PRIO` 与 M4F hard-float）、`.github/ISSUE_TEMPLATE/`、`.github/PULL_REQUEST_TEMPLATE.md`、`.gitattributes`、`.gitignore`、`.editorconfig`、`.clang-format` 与 `mos/examples/walkbot/README.md`。
- 新增可选无 CMSIS 依赖的 Cortex-M3 / M4 耗时剖析参考头 `mos/templates/ports/cortex_m/mos_cm_dwt_prof.h`。
- 包含 HSM 强化改动：`mos_hsm_transition_to()` 跨 AO / ISR 拒绝守卫、`mos_hsm_hist_bind()` / `mos_ao_comp_init_hist()` / `mos_ao_cfg_t.hist_len` 长度校验与 `MOS_HSM_HIST_BIND_ARR()` 宏、单正交组件停机接口 `mos_hsm_stop()`，以及 `mos_state_t` 的 `flags` / `reserved` 字段与可选 `MOS_STATE_EX(..., MOS_STATE_F_COMPOSITE, ...)` 标志位。

### Changed
- 将原散落在 `mos_common/` 根目录的 6 个自测文件（`mos_button_selftest.c`、`mos_calendar_selftest.c`、`mos_common_batch2_selftest.c`、`mos_common_selftest.c`、`mos_filter_selftest.c`、`mos_session_selftest.c`）统一迁入 `mos_common/tests/`，并同步更新 `mos_common/README.md` 与 `mos/tests/run_all.sh`。
- 为 `mos_port.h`、`mos_prof.h`、`mos_stats.h`、12 个服务模板头及 `mos/templates/ports/cw32l012/mos_cw32_tickless.h` 补齐 `extern "C"` 守卫。
- 为 `mos/` 与 `mos_common/` 下全部 `.c`/`.h` 文件统一添加 `SPDX-License-Identifier: MIT` 头并将文本换行符规范为 LF。
- 将 `mos/mos_core.c`（`priv_post_timer()`）、`mos/mos_port.h`（`MOS_PORT_CM7_R0P1_ERRATA` 三个编译器分支）以及 `mos/templates/`（`mos_modbus_master_template.c`、`mos_rs485_service_template.c`）中的混合声明移至语句块首，全库（含模板与示例）消除 `-Wdeclaration-after-statement` 告警。
- 在 `mos/mos_port.h` 中将 GCC / Clang / AC6 的 `PRIMASK` 关中断合并为单条 `__asm__ volatile`，统一使用 UAL 屏障 `dsb 0xF` / `isb 0xF`，为 AC6（`__ARMCC_VERSION >= 6010050`）显式路由 `__attribute__((weak))` 与 `__builtin_clz`，为 IAR 与 AC5 的 ARMv7-M+ 补齐硬件 `CLZ` 分支（并前置 IAR `<intrinsics.h>` 引入），补充 AC5 `__TARGET_ARCH_*` 架构识别宏。
- 同步加固 `mos_common/` 的 AC6 与 Cortex-M23 兼容性：`mos_common_conf.h` 显式将 AC6 屏障路由至 `__asm__ volatile`（避开旧 `__schedule_barrier()`）；`mos_ping_pong.h/.c` 增加 AC6 判定并为无 `LDREX`/`STREX` 的 ARMv8-M Baseline（M23）改用 `PRIMASK`；`mos_fault_record.h` 的 `MOS_FAULT_HANDLER_DEFINE` 改为无操作数基础汇编 + `extern "C"` trampoline 以适配 Clang / AC6 `naked` 限制；`mos_fault_record.c` 在 AC6 下默认使用 `.bss.noinit` 段（配合 scatter 文件 `UNINIT` 域）并统一 `dsb 0xF`。

- 同步清理 `README.md`、`mos/README.md`、`mos/examples/README.md`、`mos/templates/README.md`、`mos_common/README.md` 与 `mos_common/TIMERS.md`，替换拆仓后失效的旧脚本命令并补齐 `mos_prof.h`、`walkbot/`、示例说明、端口参考、AC5/AC6/IAR 位扫描与 28 个 `mos_common` 自测索引。

- 清理 `mos/tests/` 与 `mos_common/mos_common_conf.h` 中 4 处过期/内部批次注释，并为 `mos_common/mos_ota.h`、`mos_power_gate.h`、`mos_tlv.h`、`mos_filter.h` 补齐中文 API 注释。

### Fixed
- 修正 `mos/tests/check_templates_arm.sh` 中指向兄弟目录 `mos_common` 的 `-I` 路径。
