# MOS 示例总览

UART 调试壳完整接入示例：`mos_uart_debug_example.c`。

本目录下的示例优先展示 `mos` 的建模方式，而不是做成可直接烧录的整机工程。每个示例都保持静态分配、无堆内存、无阻塞调用，便于移植到 MCU 固件中。

## 文件对应关系

- `mos_at_demo.c`（[详细说明](at_modem_example.md)）
  演示典型的 AT 管理状态机，重点是超时、重试和“请求-等待-失败恢复”流程。
- `mos_button_demo.c`（[详细说明](button_service_example.md)）
  演示按键去抖、长按、双击判定，覆盖 `mos_post_later()` 和 `mos_publish()`。
- `mos_sensor_hub_demo.c`（[详细说明](sensor_hub_example.md)）
  演示周期采样、低功耗切换和结果广播，覆盖 `mos_post_later()`、分层父状态和 `publish/subscribe`。
- `mos_network_node_demo.c`（[详细说明](network_node_example.md)）
  演示离线入网、在线、降级和恢复，重点覆盖 `mos_defer()` / `mos_recall()` 的 backlog 回放。
- `mos_uart_dma_demo.c`
  演示串口 DMA/RX 环形缓冲的写法，重点是 ISR 只搬运数据，AO 负责拼帧和超时收敛。
- `mos_i2c_async_demo.c`
  演示 I2C 异步读事务的写法，重点是请求、完成、中断回调和周期轮询。
- `mos_spi_sensor_demo.c`
  演示 SPI 轮询型传感器驱动，重点是周期触发、完成回调、超时收敛。
- `mos_adc_sample_demo.c`
  演示 ADC 周期采样，重点是定时采样、完成中断和结果广播。
- `mos_uart_fifo_demo.c`
  演示串口普通 FIFO 接收，适合无 DMA 场景和行协议解析。
- `mos_uart_tx_demo.c`
  演示串口发送服务，覆盖 copy、ref、line 三种常见发送方式。
- `mos_rs485_modbus_demo.c`
  即 `templates/mos_modbus_master_template.c`：主站 AO（FC 01/02/03/04/05/06/0F/10）；
  `take_regs` / `take_bits` / `take_adu`。从站见 `templates/mos_modbus_slave_template.c`。
- `mos_can_driver_demo.c`
  演示 CAN 节点写法，覆盖发送队列、心跳、bus-off 恢复和收包排空。
- `mos_nv_param_demo.c`
  演示 Flash/EEPROM 参数服务，覆盖脏标记、延迟合并写和校验重试。
- `mos_watchdog_demo.c`
  演示看门狗聚合喂狗，覆盖 alive 位汇总、缺报统计和 HOLD 保护。
- `mos_keypad_encoder_demo.c`
  演示按键/编码器输入面板，覆盖软去抖和 AB 相位解码。
- `walkbot/`（`walkbot_demo.c`、`robot.c/.h`、`leg.c/.h`，详见 [walkbot/README.md](walkbot/README.md)）
  演示正交组件模式（容器 AO 管理两个复用同一状态表的腿部组件 HSM），附带 `leg.json` / `robot.json` 定义文件；首版未随附代码生成脚本，直接编译源码即可。

## 读取建议

1. 先看状态枚举和 `mos_state_t` 表，理解状态层级。
2. 再看各状态 `on_event` 的源事件处理：定时器应在迁移前装载成功；ENTRY/EXIT 只做硬件动作和定时器取消。
3. 再看初始化路径：各示例的 `*_init()` 用 `mos_ao_cfg_t`（名称、队列、状态表、初始状态、唯一优先级，数值越大越高）调用 `mos_ao_init()` 注册，应用启动时统一 `mos_start()`。
4. 最后看对外接口，例如 `mos_network_send()`、`mos_button_service_input()`，理解上层模块如何只通过事件驱动 AO。
5. 如果关心驱动写法，优先看 `mos_uart_dma_demo.c`、`mos_rs485_modbus_demo.c`、`mos_can_driver_demo.c`、`mos_nv_param_demo.c`、`mos_watchdog_demo.c` 和 `mos_keypad_encoder_demo.c`。

## 复制前必须保留的并发约束

- UART/CAN RX 使用单生产者/单消费者索引：ISR 只写生产序号，AO 只写消费序号。
- 高频通知使用 `mos_notify_isr_once()`，不要复制旧式 `notify_pending` 标志。
- 定时器返回 0 表示装载失败；等待硬件完成的状态必须在启动硬件前处理失败并收敛到安全状态。
- `*_isr()` 入口只允许中断上下文调用，外层中断处理须先 `mos_isr_enter()`、最后 `mos_isr_exit()`（COOP 下为空操作，PREEMPT 下由 exit 激活）；缓冲区内容必须先完成，再发布生产序号和事件。
- 示例里的 best-effort publish 可以丢弃，但产品代码应记录失败或设置故障位。
- `mos_uart_tx_demo_init()` 和 `mos_can_driver_demo_init()` 的发送 timeout 参数单位为毫秒且必须非零；UART timeout 至少覆盖最长帧的 `字节数 × 10 bit ÷ 波特率` 并留余量。
- `mos_network_send()` 返回 true 只表示请求已进入 AO 队列；离线 defer 队列仍可能满并丢弃请求，需检查 `backlog_drop_count`。
- `at_demo_init()` 的 `step_timeout_ms` 单位为毫秒且必须非零；`at_demo_send_command()` 的命令缓冲区须保持有效，直到 AO 处理请求。
- `ADC_DEMO_AVG_WINDOW` 默认 256，须为 2 的幂；ADC 示例发布的是每个窗口的平均值，而非启动以来的全程平均。

## 编译提示

这些示例默认作为“示意模块”存在，适合单独编译成对象文件检查语法。从仓库根目录运行（任选内核）：

```bash
for k in COOP PREEMPT; do
    for f in mos/examples/*.c mos/examples/walkbot/*.c; do
        gcc -std=c99 -Wall -Wextra -Werror -DMOS_KERNEL=MOS_KERNEL_${k} \
            -I mos -I mos_common -I mos/examples/walkbot -c "$f" -o /dev/null
    done
done
```

该检查已集成在 [`.github/workflows/ci.yml`](../../.github/workflows/ci.yml) 的 `examples-cpp-decl` 任务中；主机自测与 ARM 模板交叉编译请分别运行 `bash mos/tests/run_all.sh san` 与 `bash mos/tests/check_templates_arm.sh`。
如果要接入你的工程，把硬件桩函数替换成板级驱动，再由系统主循环持续调用 `mos_run()` 或 `mos_run_once()`。
