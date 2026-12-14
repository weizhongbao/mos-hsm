# walkbot 示例

双腿行走机器人正交组件模式示例：容器 AO（`robot`）通过 `mos_ao_comp_init()` 管理两个复用同一状态表（`g_leg_states`）的腿部组件 HSM（`leg`）。

- `leg.json` / `robot.json` 为对应的状态机定义示例输入，`leg.c/.h` 与 `robot.c/.h` 中保留了 `USER CODE BEGIN` / `USER CODE END` 区块标记。
- 本仓库首版未随附状态机代码生成脚本，直接编译本目录与 `mos/` 源码即可构建，无需额外生成步骤。
