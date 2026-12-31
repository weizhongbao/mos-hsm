## 变更摘要

<!-- 简要说明本次 PR 解决的问题、改动动机与关键实现；如关联 Issue，请填写 Fixes #<编号>。 -->

## 变更类型

- [ ] Bug 修复
- [ ] 功能新增 / 裁剪项扩展
- [ ] 移植与编译器适配（GCC / Clang / AC6 / AC5 / IAR / 其他架构）
- [ ] 测试补充
- [ ] 文档与示例更新
- [ ] 构建或 CI 调整

## 本地验证

<!-- 请勾选实际执行过的项目，并在下方补充工具链版本或未实测说明（例如缺少 AC6 / IAR / 实板硬件）。 -->

- [ ] `bash mos/tests/run_all.sh san` 通过
- [ ] 示例在 `COOP` 与 `PREEMPT` 下编译通过（含 `mos/examples/walkbot/*.c`）
- [ ] 核心源码通过 `-Wdeclaration-after-statement -Werror` 检查
- [ ] `bash mos/tests/check_templates_arm.sh` 通过（涉及模板/移植改动时）
- [ ] 目标板或商业编译器实测（如适用，请在下方说明）

## 检查清单

- [ ] 纯 C99 实现，核心与 `mos_common` 未引入动态内存分配
- [ ] 保持 `mos_common/` 对 `mos/` 零依赖
- [ ] 新增公开头文件包含 `extern "C"` 守卫
- [ ] 新增 `.c` / `.h` 首行包含 `/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */`，且全文件使用 LF 换行
- [ ] 已同步更新相关文档 / `CHANGELOG.md`（如适用）
