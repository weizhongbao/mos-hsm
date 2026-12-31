# 贡献指南

感谢你关注并参与 `mos-hsm`。为保持框架面向资源受限 MCU 的静态、可预测与易移植特性，提交 Issue 或 Pull Request 前请先了解以下约定。

## 代码与仓库约定

- **语言标准**：全部源码保持纯 C99，在 `gcc -std=c99 -Wall -Wextra -Werror` 下零告警通过。
- **块首声明**：`mos/` 核心、`mos_common/` 与移植头文件请兼容 `-Wdeclaration-after-statement`（避免语句与变量声明混排）。
- **零动态内存分配**：`mos/` 核心与 `mos_common/` 禁止调用系统堆（`malloc` / `calloc` / `realloc` / `free`），所需缓冲区一律由调用方静态传入。
- **模块边界**：保持 `mos_common/` 对 `mos/` 完全零依赖；可选配置宏必须使用 `#ifndef` 包裹默认值，方便通过 `MOS_USER_CONF_FILE` / `MOS_COMMON_USER_CONF_FILE`、`__has_include` 或 `-D` 在库外覆盖。
- **双内核与 C++ 兼容**：内核或模板改动需同时检查 `MOS_KERNEL_COOP` 与 `MOS_KERNEL_PREEMPT`；新增公开头文件需补齐 `#ifdef __cplusplus extern "C"` 守卫。
- **移植层兼容**：修改 `mos/mos_port.h` 或底层原子/汇编片段时，请兼顾 GCC / Clang、Arm Compiler 6 (`armclang`)、Arm Compiler 5 (`armcc`) 与 IAR (`__ICCARM__`)，并避免破坏 Cortex-M0 / M0+ / M23 等无 `CLZ` / `BASEPRI` / `LDREX` 核心的回退路径。
- **许可头与换行符**：新增 `.c` / `.h` 文件首行统一添加 `/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */`；全仓文本文件统一使用 **LF** 换行符（遵循 `.gitattributes`）。

## 提交前本地验证

在仓库根目录运行与变更相关的检查（对应 [`.github/workflows/ci.yml`](.github/workflows/ci.yml)）：

```bash
# 1. 全量主机自测（COOP / PREEMPT + ASan / UBSan + mos_common 全部 28 个自测）
bash mos/tests/run_all.sh san

# 2. 示例编译检查（含 walkbot 正交组件示例）
for k in COOP PREEMPT; do
    for f in mos/examples/*.c mos/examples/walkbot/*.c; do
        gcc -std=c99 -Wall -Wextra -Werror -DMOS_KERNEL=MOS_KERNEL_${k}             -I mos -I mos_common -I mos/examples/walkbot -c "$f" -o /dev/null
    done
done

# 3. 核心 C90 风格块首声明检查
for k in COOP PREEMPT; do
    gcc -std=c99 -Wall -Wextra -Wdeclaration-after-statement -Werror         -DMOS_KERNEL=MOS_KERNEL_${k} -DMOS_ENABLE_HSM_HISTORY=1         -I mos -fsyntax-only mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c
done
```

若改动涉及服务模板或 Cortex-M 移植层，且本机安装了 `arm-none-eabi-gcc`，建议补充运行：

```bash
bash mos/tests/check_templates_arm.sh
```

若需要覆盖率数据，可运行 `bash mos/tests/run_all.sh cov`（输出位于 `build/stageA/cov_<timestamp>/`）。

## Pull Request 流程

1. 尽量让单个 PR 只聚焦一个缺陷修复或明确的特性，避免把无关格式化改动混入核心逻辑。
2. 修复 Bug 或新增边界保护时，请同步在 `mos/tests/` 或 `mos_common/tests/` 补充回归自测。
3. 改动公开 API、配置宏、移植约定或自测入口时，请同步更新对应 README 与 [`CHANGELOG.md`](CHANGELOG.md)。
4. 如实填写 PR 模板中的验证项；若缺少商业编译器（如 AC6 / AC5 / IAR）或目标硬件，请在 PR 说明中注明已验证与未实测范围。

## 许可说明

向本仓库提交贡献即表示你同意所提交代码在项目现有的 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE)（`LicenseRef-MITNC-1.0`）下发布。
