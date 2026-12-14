# 安全策略

## 支持的版本

当前仅对最新发布的 `0.1.x` 版本提供安全修复：

| 版本 | 是否维护 |
| --- | --- |
| `0.1.x` | 支持 |

## 安全边界与重点关注面

`mos-hsm` 是面向裸机 MCU 的静态分配 C99 库，运行在单一地址空间内，不提供内核/用户态隔离或 MPU/MMU 沙箱。处理外部或不可信输入的重点模块包括：

- 协议与帧解析：`mos_common/mos_modbus.h/.c`、`mos_common/mos_ymodem.h/.c`、`mos_common/mos_frame_parser.h/.c`、`mos_common/mos_cobs.h/.c`、`mos_common/mos_tlv.h/.c`
- 序列化与调试入口：`mos_common/mos_json_emit.h/.c`、`mos/mos_shell.h/.c`
- 固件暂存与更新：`mos_common/mos_ota.h/.c`

集成时请注意以下非目标（需由上层产品固件补齐）：

- `mos_ota` 仅使用 CRC 校验镜像写入与拷贝完整性，**不包含**数字签名验签、镜像加密或防回滚机制；面向公网或不可信链路的固件升级必须在上层接入密码学校验。
- `mos_modbus`、`mos_ymodem` 与 `mos_shell` 默认不含传输加密与身份认证；生产固件应限制物理/逻辑访问权限，或按需裁剪 `MOS_SHELL_ENABLE_*` 命令。

## 漏洞上报方式

**请勿在公开 Issue 或 Pull Request 中直接披露尚未修复的安全漏洞。**

1. 推荐通过 GitHub 仓库页面的 **Private Vulnerability Reporting**（`Security` → `Advisories` → `Report a vulnerability`）私密提交。
2. 若希望使用邮件接收，维护者在正式公开仓库前可将此处替换为有效联系地址：`(not configured; use GitHub Private Vulnerability Reporting)`（未配置邮件渠道时请直接使用上一步的 GitHub 私密报告）。

为便于快速定位，上报时请尽量附带：

- 受影响的 `mos-hsm` 版本号或 Commit 哈希
- 目标平台、编译器及关键编译宏（如 `MOS_KERNEL`、`MOS_ENABLE_*`、`MOS_COMMON_ENABLE_*`）
- 漏洞类型与影响范围（如越界读写、整数溢出、死循环、状态机绕过等）
- 最小复现输入或主机端复现用例（基于 `gcc -fsanitize=address,undefined` 最佳）

## 处理与披露说明

本仓库按开源社区最佳努力方式响应安全报告。收到报告后会先确认复现与影响范围，再准备修复补丁与回归测试；在修复版本发布前，请协助保持问题细节非公开。
