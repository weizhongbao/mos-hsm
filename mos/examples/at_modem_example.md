# AT 调制解调器示例

## 目标
演示 `mos` 风格的主动对象如何管理串口 AT 交互、超时、重试和状态迁移。

## 主动对象
- `at_ao`：AT 控制器
- `uart_ao`：UART 收发适配层
- `timer_ao`：定时事件来源

## 状态设计
- `RESET`：硬件复位中
- `WAIT_SIM`：等待 SIM 就绪
- `WAIT_NET`：等待网络注册
- `READY`：可收发业务指令
- `BUSY`：正在执行请求/响应流程
- `ERROR`：失败或进入保护状态

## 事件定义
- `EVT_AT_BOOT`：上电启动
- `EVT_UART_RX`：收到串口数据
- `EVT_AT_OK`：收到预期响应
- `EVT_AT_FAIL`：收到失败响应
- `EVT_AT_TIMEOUT`：等待超时
- `EVT_RETRY_TIMER`：重试时钟到期

## 流程说明
1. 上电后投递 `EVT_AT_BOOT`。
2. `RESET` 发送复位命令并启动超时。
3. `WAIT_SIM` / `WAIT_NET` 通过 `EVT_UART_RX` 驱动状态推进。
4. `BUSY` 中收到完整响应后回到 `READY`。
5. 超时则进入 `ERROR`，再由重试定时器回到 `RESET`。

## 关键约束
- 串口中断只负责把字节流转成 `EVT_UART_RX`。
- 解析逻辑只在 `AT` 主动对象上下文中执行。
- 任何等待都必须用定时事件，不允许阻塞轮询。

