# MOS Common

`mos_common` 是 `mos`（COOP/PREEMPT 两种内核）共用的无内核依赖模块，全部由调用方提供存储，
不使用系统堆。支持通过 CMake 链接 `mos::common` 或直接拷贝所需 `.c`/`.h` 入工程；配置项可通过 `-DMOS_COMMON_USER_CONF_FILE="app_common_conf.h"`、在 include 路径放置 `mos_common_user_conf.h`（支持 `__has_include` 时自动加载）或 `-D` 在库外覆盖，无需直接修改 `mos_common_conf.h`。

- `mos_ring`：ISR 单生产者、AO 单消费者的固定元素环形队列；容量必须是 2 的幂。
- `mos_crc`：XOR/SUM8、CRC-8/SMBus、CRC-16/Modbus、CRC-16/CCITT-FALSE、CRC-16/XMODEM、CRC-32/IEEE（均提供一步与带初值流式 `*_init` 接口）。
- `mos_framer`：固定长度、单字节分隔符、空闲超时三种组帧方式。
- `mos_supervisor`：模块报活、失联统计、暂停/恢复和硬件喂狗许可判定。
- `mos_retry`：有限重试、固定/指数退避，乘法上限保护。
- `mos_recorder`：定长 RAM 记录、覆盖最旧、冻结和按时间顺序复制导出。
- `mos_param`：固定描述表参数、范围/跨字段校验、事务式 defaults/load/set 和整包存储。
- `mos_calendar`：公历墙钟规则 → 下一次 UTC 秒（纯计算；ONCE/每天/每周/每月/每年/间隔）。投递与 RTC 见 `mos/mos_cal_service`。
- `mos_button`：单路按键消抖、短按/长按/连发/双击（喂 raw 电平 + now_ms，不碰 GPIO/定时器）。
- `mos_filter`：滑动平均、三点中值、相邻限幅（无浮点）。
- `mos_session`：请求/响应会话状态机（超时、有限重试、可选相关元）；调用方负责发送与 `post_later`。
- `mos_deadline`：多槽作业软超时表（start/cancel/check 位图）；与 supervisor 报活互补，不碰定时器。
- `mos_tlv`：Tag u8 + Len u8 + Value 短载荷编解码（put/find/foreach），可与 framer 组帧。
- `mos_sampler`：多通道采样周期表（poll 到期位图并推进 next_due），传感器 AO 只按位图去采。
- `mos_power_gate`：休眠否决位图（hold/release/can_sleep），电源 AO 据此进 STOP。
- `mos_rec_store`：recorder 整包落盘/装回（magic+count+records+CRC-32），擦写走回调。
- `mos_ota`：暂存区 OTA——镜像写入存储区扇区1起；扇区0为请求头，`result` 缺省 `0xFFFFFFFF`；
  支持 `mos_ota_begin_trailer`（末包附头场景）、`mos_ota_capacity` 与 `MOS_OTA_RESULT_BAD_MODEL`；
  Boot 见待处理请求则擦 App、拷贝并强制经 `app_read_fn` 回读 App 区校验 CRC，再经 `mos_ota_boot_write_result` 写结果（非 A/B 换槽）。
- `mos_battery`：电压查表粗估 SOC（EMA + 充只升/放只降 + 可选 `%/s` 涨降速）；插充电器电压抬升也不会瞬间满电。
- `mos_modbus`：Modbus RTU PDU（主站组/拆 + 从站 `slave_handle`）+ CRC；
  FC 01/02/03/04/05/06/0F/10；位 LSB-first。无 UART。
  AO 模板：`mos_modbus_master_template.c` / `mos_modbus_slave_template.c`
  （主站示例别名 `mos_rs485_modbus_demo.c`）。
- `mos_cobs`：COBS 一次性编解码 + 流式解码器。
- `mos_frame_parser`：头 + 长度场 + 校验的流式组帧/组包（强于简单 delimiter）。
- `mos_ymodem`：YMODEM 同步阻塞收发（回调 I/O），每次等待最长 5 秒、
  连续失败 10 次后返回，正常传输阻塞到完成。仅从独立任务或已停止的升级
  模式调用；调用期间 AO 事件不会派发，调用方须自行喂狗（例如在 `recv_byte`
  回调中）。依赖 CRC16-XMODEM。
- `mos_pid`：定点 PID（毫单位增益，无浮点）。
- `mos_nvs`：Zephyr 风格 NVS 键值（ATE 日志 + GC）；`init` 仅挂载、不写内置魔数（分区魔数/版本由应用层自管）；读写擦经 ops，需 CRC。
- `mos_sha256`：SHA-256 流式 init/update/final + oneshot（FIPS 180-4）。
- `mos_base64`：RFC4648 Base64 编解码（编码 NUL 结尾；`MOS_BASE64_ENCODE_LEN`/`DECODE_MAX`）。
- `mos_fault_record`：故障快照（reason + 寄存器 + 可选字符串 + CRC）；ARM 可挂 HardFault，
  host 用 `mos_fault_record_capture(reason, regs)` 注入；需 CRC。
- `mos_json_emit`：有界缓冲 JSON 生成器（对象/数组/键值/转义；溢出后拒绝继续写）；
  默认无浮点，用 `mos_json_emit_fixed` 输出定点小数；`JSON_EMIT_FLOAT=1` 才开 float。
- `mos_frb`：Flash 环形记录缓冲（扇区槽 + CRC16/Modbus；标记只清位）；读写擦经 ops，需 CRC。
- `mos_ping_pong`：DMA 双半区缓冲（FREE/READY/HELD）；ISR `mark_ready`/`swap_from_isr`，
  AO `acquire_ready`→处理→`release`；覆盖非 FREE 累加 `overrun_count`。GCC/Clang/AC6（具备 32 位硬件原子时）用 `__atomic_*`，AC5/IAR 及 Cortex-M0/M0+/M23 用 `PRIMASK` 临界区。

配置开关：含 `MODBUS`/`COBS`/`FRAME_PARSER`/`YMODEM`/`PID`/`NVS`/`SHA256`/`BASE64`/`FAULT_RECORD`/`JSON_EMIT`/`FRB`/`PING_PONG` 等；
协议类、NVS、fault_record、FRB 需 CRC。置 0 会移除对应函数；只加入用到的 .c，不要把 selftest 加入目标固件。
均不使用 malloc；默认无浮点（`JSON_EMIT_FLOAT` 可选）；由一个 AO 独占，或调用方统一加锁（calendar/filter/tlv 等纯计算可重入）。

## 参数 / 记录 / 重试组合示例

`mos/templates/mos_services_template.c` 演示 `mos_param`、`mos_recorder` 与 `mos_retry` 三者组合，
包含 `param list|get|set|save|load|default` Shell 命令及 A/B 存储适配。
复制时把演示配置替换为完整业务 struct，A/B 的 payload_size/版本必须匹配；
默认值由应用初始化。参数表使用 offsetof，支持 uint8_t、uint16_t、int32_t
及 uint8_t 布尔字段；描述符类型必须与字段类型一致。

参数模块需要当前镜像和同大小 scratch 两份存储；init 校验当前镜像，
不会自动覆盖成默认值。set/defaults/load 先在 scratch 上完成整包校验，
失败保持当前镜像及 dirty。save 返回负数保留 dirty，正数表示已保存但有告警，
清 dirty 并将告警传回。load 只有返回 0 才应用；适配器必须拒绝静默默认结果。
未描述的 struct 字节在 set/defaults 中保留；持久化依然是原始整包 struct，
没有引入 TLV、文件系统或自动格式迁移。

```c
/* 一轮事务开始/成功后重置；初次请求不计入 3 次重试。 */
mos_retry_init(&retry, 3, 20, 500, 2);
if(mos_retry_fail(&retry, &delay_ms)) {
    /* delay 为 20、40、80；由 AO 申请定时器，必须检查句柄失败。 */
}
/* 新事务开始时 mos_retry_reset(&retry)。 */
```

记录器按最旧到最新 read，冻结后 put 返回 false。它是普通 RAM，
不承诺掉电或复位保留；导出/写入应在同一上下文完成。
模板中重试耗尽会冻结记录器，应用显式 clear 或解除冻结后开始下一轮采集。

## UART/协议组合

```c
MOS_RING_DEF(g_uart_rx, uint8_t, 128);
static uint8_t g_frame_mem[128];
static mos_framer_t g_framer;

void uart_rx_isr(uint8_t ch)
{
    (void)mos_ring_push(&g_uart_rx, &ch);
    (void)mos_notify_isr_once(&uart_ao, UART_EVT_RX);
}

/* AO 收到 UART_EVT_RX 后： */
while(mos_ring_pop(&g_uart_rx, &ch))
{
    if(mos_framer_put(&g_framer, ch) == MOS_FRAMER_FRAME_READY)
    {
        /* 处理或复制完整帧，然后 release。 */
        mos_framer_release(&g_framer);
    }
}
```

## Supervisor/看门狗组合

```c
static mos_supervisor_slot_t g_health_slots[3];
static mos_supervisor_t g_health;

mos_supervisor_init(&g_health, g_health_slots, 3);
mos_supervisor_register(&g_health, 0, 500, true, now_ms);
mos_supervisor_alive(&g_health, 0, now_ms);

if(mos_supervisor_check(&g_health, now_ms, &missing_mask))
{
    hardware_watchdog_feed();
}
```

`mos_ring` 是严格 SPSC：生产者不得修改 `tail`，消费者不得修改 `head`，
同一队列不能有多个 ISR 生产者。容量必须是 2 的幂（1..32768），槽下标用
序号按位掩码，才能在 `uint16` 序号回绕后仍写到正确槽位。`mos_framer` 返回完整帧后，在调用
`mos_framer_release()` 前会拒绝新输入，避免缓冲区在消费期间被覆盖。
`mos_supervisor` 本身不加锁，建议由一个 supervisor AO 独占，其他模块通过
事件上报 alive；不要让多个抢占上下文直接修改同一 supervisor 对象。

## 自测

推荐使用仓库根目录的统一脚本一次性运行全部主机自测（含 `mos_common/tests/` 全部 28 个自测、ASan / UBSan、`mos_ymodem_loop_selftest` 的 `-pthread` 以及 `mos_nvs_powerfail_selftest` 的多扇区/写块几何组合）：

```bash
bash mos/tests/run_all.sh san
```

如需在 `mos_common/` 目录下单独编译运行某个自测（Linux / macOS / WSL / MinGW）：

```bash
cd mos_common
CFLAGS="-std=c99 -Wall -Wextra -Werror -I ."
gcc $CFLAGS tests/mos_common_selftest.c mos_crc.c mos_framer.c mos_ring.c mos_supervisor.c -o mos_common_selftest && ./mos_common_selftest
gcc $CFLAGS tests/mos_common_batch2_selftest.c mos_param.c mos_recorder.c mos_retry.c -o mos_common_batch2_selftest && ./mos_common_batch2_selftest
gcc $CFLAGS tests/mos_base64_selftest.c mos_base64.c -o mos_base64_selftest && ./mos_base64_selftest
gcc $CFLAGS tests/mos_battery_selftest.c mos_battery.c -o mos_battery_selftest && ./mos_battery_selftest
gcc $CFLAGS tests/mos_button_selftest.c mos_button.c -o mos_button_selftest && ./mos_button_selftest
gcc $CFLAGS tests/mos_calendar_selftest.c mos_calendar.c -o mos_calendar_selftest && ./mos_calendar_selftest
gcc $CFLAGS tests/mos_cobs_selftest.c mos_cobs.c -o mos_cobs_selftest && ./mos_cobs_selftest
gcc $CFLAGS tests/mos_deadline_selftest.c mos_deadline.c -o mos_deadline_selftest && ./mos_deadline_selftest
gcc $CFLAGS tests/mos_fault_record_selftest.c mos_fault_record.c mos_crc.c -o mos_fault_record_selftest && ./mos_fault_record_selftest
gcc $CFLAGS tests/mos_filter_selftest.c mos_filter.c -o mos_filter_selftest && ./mos_filter_selftest
gcc $CFLAGS tests/mos_frame_parser_selftest.c mos_frame_parser.c mos_crc.c -o mos_frame_parser_selftest && ./mos_frame_parser_selftest
gcc $CFLAGS tests/mos_frb_selftest.c mos_frb.c mos_crc.c -o mos_frb_selftest && ./mos_frb_selftest
gcc $CFLAGS tests/mos_frb_powerfail_selftest.c mos_frb.c mos_crc.c -o mos_frb_powerfail_selftest && ./mos_frb_powerfail_selftest
gcc $CFLAGS tests/mos_json_emit_selftest.c mos_json_emit.c -o mos_json_emit_selftest && ./mos_json_emit_selftest
gcc $CFLAGS tests/mos_modbus_selftest.c mos_modbus.c mos_crc.c -o mos_modbus_selftest && ./mos_modbus_selftest
gcc $CFLAGS tests/mos_nvs_selftest.c mos_nvs.c mos_crc.c -o mos_nvs_selftest && ./mos_nvs_selftest
gcc $CFLAGS -DSS=256u -DSC=2u -DWBS=8u tests/mos_nvs_powerfail_selftest.c mos_nvs.c mos_crc.c -o mos_nvs_powerfail_selftest && ./mos_nvs_powerfail_selftest
gcc $CFLAGS tests/mos_ota_selftest.c mos_ota.c mos_crc.c -o mos_ota_selftest && ./mos_ota_selftest
gcc $CFLAGS tests/mos_pid_selftest.c mos_pid.c -o mos_pid_selftest && ./mos_pid_selftest
gcc $CFLAGS tests/mos_ping_pong_selftest.c mos_ping_pong.c -o mos_ping_pong_selftest && ./mos_ping_pong_selftest
gcc $CFLAGS tests/mos_power_gate_selftest.c mos_power_gate.c -o mos_power_gate_selftest && ./mos_power_gate_selftest
gcc $CFLAGS tests/mos_rec_store_selftest.c mos_rec_store.c mos_recorder.c mos_crc.c -o mos_rec_store_selftest && ./mos_rec_store_selftest
gcc $CFLAGS tests/mos_sampler_selftest.c mos_sampler.c -o mos_sampler_selftest && ./mos_sampler_selftest
gcc $CFLAGS tests/mos_session_selftest.c mos_session.c -o mos_session_selftest && ./mos_session_selftest
gcc $CFLAGS tests/mos_sha256_selftest.c mos_sha256.c -o mos_sha256_selftest && ./mos_sha256_selftest
gcc $CFLAGS tests/mos_tlv_selftest.c mos_tlv.c -o mos_tlv_selftest && ./mos_tlv_selftest
gcc $CFLAGS tests/mos_ymodem_selftest.c mos_ymodem.c mos_crc.c -o mos_ymodem_selftest && ./mos_ymodem_selftest
gcc $CFLAGS -pthread tests/mos_ymodem_loop_selftest.c mos_ymodem.c mos_crc.c -o mos_ymodem_loop_selftest && ./mos_ymodem_loop_selftest
```
