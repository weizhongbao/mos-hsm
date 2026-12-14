# MOS 模板接入说明

1. 将所需模板的 `.c` 加入工程，并包含对应 `.h`。
2. 在应用中实现头文件声明的所有硬件 `port` 函数；未实现的端口会导致链接失败。
3. 提供 AO 队列并调用模板 `init()`，完成应用初始化后调用 `mos_start()`。

AO 优先级由 `init()` 的 `prio` 参数提供。所有 `*_isr()` 入口都必须在外层中断处理的 `mos_isr_enter()` 与 `mos_isr_exit()` 之间调用。硬件端口在 AO 任务上下文调用，不得阻塞；`stop`/`abort` 返回后硬件必须已停止，驱动不得再报告被停止操作的完成或错误事件，因为序号只能过滤已排队事件。正常完成路径也可能调用 `stop`/`abort`，端口在硬件已空闲时必须幂等返回。方向切换到 RX 前必须先停止 TX。

`mos_services_template.c` 是应用组合示例，不是另一个可直接接入的单项服务。

## 容量宏

宏可在编译选项中覆盖；下表为默认值：

| 模板 | 容量宏 |
|---|---|
| UART 接收 | `UART_TPL_FRAME_MAX=128` |
| UART 发送 | `UART_TX_TPL_DEPTH=4`，`UART_TX_TPL_COPY_MAX=64` |
| CAN | `CAN_TPL_TX_DEPTH=8`，`CAN_TPL_RX_DEPTH=8` |
| 总线事务 | `BUS_TPL_QDEPTH=4` |
| Modbus 主站 | `MBM_REG_MAX=64`，`MBM_BIT_MAX=64` |
| NV | `NV_TPL_IMAGE_MAX=64` |
| RS485 | `RS485_TPL_FRAME_MAX=128` |
| Stream | `STREAM_TPL_RX_CAPACITY=128`，`STREAM_TPL_FRAME_MAX=128` |

## 服务接口

### ADC 周期采样

- 文件：`mos_adc_service_template.h/.c`。
- 初始化：`init(ctx, queue, qsize, prio, poll_period_ms, timeout_ms)`；时间单位为毫秒。
- 硬件端口：`port_start(ctx)`、`port_abort(ctx)`。
- ISR：`complete_isr(ctx, ok, sample)`。
- 任务上下文接口：`last_sample()` 读取最近一次成功采样值。
- 错误计数：`err_count` 统计转换错误、转换超时及启动前超时装载失败；`timer_fail_count` 为定时器装载失败数，`ok_count` 为成功转换数。

### 总线事务

- 文件：`mos_bus_txn_service_template.h/.c`。
- 初始化：`init(ctx, queue, qsize, prio, timeout_ms)`；时间单位为毫秒。
- 硬件端口：`port_start(ctx, req)`、`port_abort(ctx)`。
- ISR：`done_isr(ctx)`、`error_isr(ctx)`。
- 任务上下文接口：`submit_*()` / `take_result()` 会与 AO 读写共享队列及邮箱状态，不加锁；必须由单一任务调用或由调用方串行化，不能从 ISR 调用。结果是单一邮箱，未取结果会被覆盖并由 `result_overwrite_count` 计数。
- 计数：`queue_drop_count` 为请求失败数，`timeout_count`、`error_count`、`timer_fail_count` 分别统计超时、硬件错误、定时器失败。

### CAN

- 文件：`mos_can_service_template.h/.c`。
- 初始化：`init(ctx, queue, qsize, prio, heartbeat_ms, recover_ms, tx_timeout_ms)`；时间单位为毫秒。TX 超时估算，未实测；至少覆盖最长帧发送时间及驱动调度余量。
- 硬件端口：`port_send(ctx, frame)`、`port_abort(ctx)`、`port_recover(ctx)`。
- ISR：`rx_isr(ctx, frame)`、`tx_done_isr(ctx)`、`tx_error_isr(ctx)`、`bus_off_isr(ctx)`。
- 任务上下文接口：`send()` 修改发送队列；必须由单一任务调用或由调用方串行化，不可从 ISR 调用。
- 计数：`tx_error_count`、`tx_timeout_count`、`rx_drop_count`、`bus_off_count`、`timer_fail_count` 记录发送错误/超时、RX 丢弃、bus-off 和定时器失败。

### Modbus RTU 主站

- 文件：`mos_modbus_master_template.h/.c`；另需 `mos_common/mos_modbus.c` 与 `mos_common/mos_crc.c`。
- 初始化：`init(ctx, queue, qsize, prio, slave_addr, max_retry, rsp_timeout_ms, tx_timeout_ms)`；时间单位为毫秒。
- 硬件端口：`port_dir_tx(ctx)`、`port_dir_rx(ctx)`、`port_send(ctx, data, len)`、`port_stop_tx(ctx)`。
- ISR：`tx_done_isr(ctx)`、`rx_byte_isr(ctx, byte)`、`gap_timeout_isr(ctx)`。
- TX 超时估算：`tx_timeout_ms` 至少按最长 ADU 字节数 × 10 bit ÷ 波特率加驱动余量；`rsp_timeout_ms` 估算，未实测，应覆盖远端处理和 RTU 响应间隔。
- 任务上下文接口：`read_*()`、`write_*()` 和 `take_*()` 共享请求/结果状态，不加锁；必须由单一任务调用或由调用方串行化，不可从 ISR 调用。
- 计数：`timeout_count`、`crc_error_count`、`format_error_count`、`exception_count`、`overflow_count`、`timer_fail_count` 记录相应错误。

### Modbus RTU 从站

- 文件：`mos_modbus_slave_template.h/.c`；另需 `mos_common/mos_modbus.c` 与 `mos_common/mos_crc.c`。
- 初始化：`init(ctx, queue, qsize, prio, unit, handlers, handler_ctx, tx_timeout_ms)`；时间单位为毫秒。
- 硬件端口：`port_dir_tx(ctx)`、`port_dir_rx(ctx)`、`port_send(ctx, data, len)`、`port_stop_tx(ctx)`。
- ISR：`rx_byte_isr(ctx, byte)`、`gap_timeout_isr(ctx)`、`tx_done_isr(ctx)`；ISR 外层需调用 `mos_isr_enter/exit`。
- `tx_timeout_ms` 为发送时限；估算值，未实测，应覆盖最长响应发送时间和余量。
- 从站回调运行在 AO 任务上下文，不应阻塞。
- 计数：`tx_timeout_count`、`overflow_count`、`timer_fail_count`、`handle_error_count` 记录发送超时、RX 溢出、计时器失败和请求处理错误。

### NV 参数

- 文件：`mos_nv_service_template.h/.c`。
- 初始化：`init(ctx, queue, qsize, prio, image_size, flush_delay_ms, max_retry, commit_timeout_ms)`；image_size 单位为字节，时间单位为毫秒。
- 硬件端口：`port_begin_write(ctx, data, len)`、`port_abort_write(ctx)`。
- ISR：`hw_done_isr(ctx)`、`hw_fail_isr(ctx)`。
- 任务上下文接口：`set()` 更新镜像，`force_flush()` 请求立即提交；与 AO 共享状态，需由单一任务调用或由调用方串行化。
- 计数：`commit_count`、`fail_count`、`timer_fail_count` 分别表示完成提交、提交失败和定时器失败。

### RS485 原始帧

- 文件：`mos_rs485_service_template.h/.c`。
- 初始化：`init(ctx, queue, qsize, prio, max_retry, rsp_timeout_ms, tx_timeout_ms)`；时间单位为毫秒，两个超时均须非零。
- 硬件端口：`port_dir_tx(ctx)`、`port_dir_rx(ctx)`、`port_send(ctx, data, len)`、`port_stop_tx(ctx)`。
- ISR：`tx_done_isr(ctx)`、`rx_frame_isr(ctx, data, len)`。
- TX 超时估算，未实测：按最长帧字节数 × 10 bit ÷ 波特率加驱动余量；响应超时按远端处理时间和响应间隔估算，未实测。
- 任务上下文接口：`request()` / `take_response()` 与 AO 共享缓冲状态；由单一任务调用或由调用方串行化，不可从 ISR 调用。
- 计数：`ok_count`、`timeout_count`、`tx_timeout_count`、`overflow_count`、`timer_fail_count`。

### Stream 分帧

- 文件：`mos_stream_service_template.h/.c`；依赖 `mos_common` ring/framer。
- 初始化：`init(ctx, queue, qsize, prio, on_frame, user)`；`on_frame` 不能为 NULL，回调在 AO 任务中执行。
- ISR：`rx_isr(ctx, byte)`；仅一个 RX ISR 可作为环形缓冲生产者。
- 帧回调运行在 AO 任务上下文，不应阻塞。
- 计数：`handled_frame_count` 为交付给回调的帧数。

### UART 接收

- 文件：`mos_uart_service_template.h/.c`。
- 初始化：`init(ctx, queue, qsize, prio, rx_storage, rx_size)`；容量以字节计，`rx_size` 必须为 2 的幂。
- ISR：`feed_isr(ctx, data, len)`、`timeout_isr(ctx)`；ISR 外层需调用 `mos_isr_enter/exit`。
- 任务上下文接口：`take_frame()` 读取 AO 维护的单槽帧结果；同一任务调用或由调用方串行化。
- 计数：`dropped_bytes` 统计丢弃字节，`overflow_count` 统计接收环溢出。

### UART 发送

- 文件：`mos_uart_tx_service_template.h/.c`。
- 初始化：`init(ctx, queue, qsize, prio, tx_timeout_ms)`；时间单位为毫秒。
- 硬件端口：`port_start(ctx, data, len)`、`port_stop(ctx)`。
- ISR：`tx_done_isr(ctx)`、`tx_error_isr(ctx)`。
- TX 超时估算，未实测：最长帧字节数 × 10 bit ÷ 波特率加 DMA/中断调度余量。
- 任务上下文接口：`send_copy()` 与 AO 共享队列索引/计数而不加锁；由单一任务调用或由调用方串行化，不可从 ISR 调用。
- 计数：`error_count`、`tx_timeout_count`、`drop_count` 统计发送错误、超时和队列拒绝。

### Watchdog 聚合

- 文件：`mos_watchdog_service_template.h/.c`。
- 初始化：`init(ctx, queue, qsize, prio, required_mask, window_ms, max_miss)`；窗口时间单位为毫秒。
- 硬件端口：`port_feed(ctx)`。
- 任务上下文接口：`alive()` 投递模块存活位图；不能从 ISR 调用。
- 计数：`feed_count`、`miss_window_count`、`timer_fail_count` 记录喂狗、缺失窗口和定时器失败。

### 电源管理

- 文件：`mos_power_service_template.h/.c`；依赖 `mos_common/mos_power_gate`。
- 初始化：`init(ctx, queue, queue_size, prio, poll_ms, gate_capacity)`；`poll_ms` 单位为毫秒，0 表示仅事件驱动。
- 硬件端口：`port_enter_sleep(ctx)`、`port_leave_sleep(ctx)`。
- 任务上下文接口：`hold()`、`release()`、`wake()` 更新 gate 状态；同一任务调用或由调用方串行化。
- 计数：`sleep_enter_count`、`wake_count`、`timer_fail_count`。

优先级、容量和超时参数由目标工程配置；上述超时算法均为估算，未实测，需在具体硬件上验证。

## 端口

- `ports/cw32l012/`：CW32L012 普通 Sleep tickless port，COOP / PREEMPT 通用，详见 [ports/cw32l012/README.md](ports/cw32l012/README.md)（依赖厂商库头文件，本仓库未打包 SDK）。
- [`ports/cortex_m/mos_cm_dwt_prof.h`](ports/cortex_m/mos_cm_dwt_prof.h)：可选、零 CMSIS 依赖的 Cortex-M3 / M4 `DWT->CYCCNT` 耗时剖析参考头（用于 `MOS_ENABLE_PROF=1`；M0 / M0+ / M1 / M23 无该单元会触发编译期 `#error`）。
- [`ports/skeleton/mos_tpl_port_skeleton.c`](ports/skeleton/mos_tpl_port_skeleton.c)：10 个常用硬件服务模板的 port 回调空骨架，复制到工程补齐硬件启停实现后删除文件首行 `#error`。
