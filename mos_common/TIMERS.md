# 定时器容量与 Tickless 移植

开关使用 MOS_ 前缀，放在 `mos/mos_conf.h`；COOP、PREEMPT 两种内核共用同一套定时器实现。

**相对延时 vs 墙钟日历：** 内核 `mos_post_later` / `tick_advance` 只做相对毫秒（上限 `MOS_MAX_DELAY_MS`）。每天/每周等墙钟规则用 `mos_common/mos_calendar` 算下次 UTC，可选 `mos/mos_cal_service` 投递并导出 `next_wake_utc` 给 RTC 深睡；不要用 `UINT32_MAX` 假装“永久日历”。

- TIMER_ID_BITS：16/32，默认 32；8 位编译报错。句柄 = (槽代际 << 8) | (槽号 + 1)，
  取消按低字节直接定位槽，O(1)；位宽只决定代际回绕快慢（16 位为 256 代）。
- ENABLE_TIMER_PERIODIC：默认 1，提供 mos_post_every()；固定节拍、相位不漂移、漏拍跳过
  不补发；每槽多 4 字节 period，设 0 移除。
- 满队处理：到期事件投递失败（目标队列满）不重试。一次性定时器立即释放槽，周期定时器丢当前拍
  并推进到下一相位；累计 timer_drop_count、置 MOS_FAULT_TIMER_DROP、调用 mos_on_overflow。
  原 TIMER_MAX_POST_RETRIES 已移除，定义它会编译报错；队列容量按 q_high_water 配足。
- ENABLE_TICKLESS：默认 0，设为 1 启用专用 tickless_idle_hook（必须由 port 实现，
  缺失将链接失败），增加 idle_timeout(max_sleep_ms)。
  已有 tick_advance(elapsed_ms) 支持一次推进实际经过的毫秒数。
- TICKLESS_MIN_SLEEP_MS：默认 2，窗口更短则 idle_timeout 返回 0。

已装载定时器按到期时刻排成链表，tick 只比较链表头；到期入队后槽位立即释放。
mos_time_cancel() 只能取消尚未到期的定时器，已入队事件不能撤回（返回 false 并照常送达），
应用需用代际号等方式忽略过期事件。事件消费/取消后将应用持有的句柄置 0。
不要把句柄当槽索引。修改位宽属于 ABI 改动，整个工程必须重新编译。

## Tickless 板级接入

### PM 休眠锁

`ENABLE_PM_LOCK` 默认跟随 `ENABLE_TICKLESS`，也可单独设为 1。
启用增加一个 uint8_t 嵌套计数和一个溢出标志；禁用不保留状态，也不导出空 API。
`pm_lock()` 在启动 UART/DMA/ADC/Flash 操作前调用，完成、启动失败、取消或超时
清理路径配对 `pm_unlock()`。必须确认硬件真正停止后再解锁，不能仅因等待超时就释放。
主循环和 ISR 均可调用；它不是资源互斥锁，不负责防止业务重复完成/解锁。
持锁期间 `idle_timeout()` 返回 0；非 tickless 移植可在 idle 中查询 `pm_is_locked()`。

每次 lock/unlock 返回 bool。空计数 unlock 返回 false；超过 255 层 lock 返回 false，
并粘滞禁止休眠，后续 unlock 也返回 false，直到内核重新初始化。不得为清锁而在外设
运行时重新 init。这样避免简单计数饱和后，实际仍有持有者却提前放行休眠。

异步操作用法：

```c
/* 启动路径：仅获得锁后才能启动设备。 */
if (!mos_pm_lock()) { return false; }
if (!uart_start_tx()) {
    (void)mos_pm_unlock(); /* 启动失败且硬件确认未运行。 */
    return false;
}
/* 完成 ISR 或取消清理：确认 UART TC/硬件停止，且该事务只执行一次。 */
(void)mos_pm_unlock();
```

锁只约束遵守查询结果的板级休眠路径，无法拦截直接调用 WFI/STOP。
检查 PM/队列/定时器到执行 WFI 必须处于同一外层临界区，避免检查后被 ISR 加锁。

### 硬件睡眠流程

idle_timeout 返回最近到期时间与 max_sleep_ms 的较小值。任何 AO 队列非空、
存在已启动且队列非空（就绪）的 AO，或存在已到期定时器时返回 0。无定时器返回安全上限，
且所有返回值 <= MAX_DELAY_MS。调用只能位于 idle 路径，不能在 handler 内睡眠。

板级必须提供睡眠期间继续计时的单调硬件计数器和一次性唤醒源：
1. 保存并屏蔽中断，读取硬件经过时间，补齐 tick_advance。
2. 在同一外层临界区调用 idle_timeout，用 UART/ADC/看门狗允许的最长睡眠限制它。
3. 返回 0 则恢复中断，继续调度。否则关闭周期 tick，配置一次性唤醒再执行 WFI。
   屏蔽中断到 WFI 之间不能留“检查为空后开 IRQ”的竞态窗口。
   Cortex-M 唤醒须验证所选中断在 PRIMASK 下仍能结束 WFI。
4. 从硬件计数器读取实际经过时间（外设可能提前唤醒），按实际值推进时钟；
   未满一毫秒的余数跨次保留，再恢复周期源/中断。
   禁止以原计划睡眠时间补偿，禁止周期 ISR 与唤醒路径重复记时。
5. 任意路径两次时钟同步间隔必须 <= MAX_DELAY_MS；正常睡眠不得越过最近定时器。
   中断中新建相对定时器之前也应先同步内核时钟。
   PREEMPT 的 tickless_idle_hook 由内核暂缓 AO 激活（调用期间 int_nest 加一），hook 内不再调用 isr_enter/exit；
   普通 SysTick ISR 仍须遵守 isr_enter/exit。

CW32L012 参考实现（见 [mos/templates/ports/cw32l012/README.md](../mos/templates/ports/cw32l012/README.md)）：将 `MOS_ENABLE_TICKLESS` 设为 1 并接入 `mos_cw32_tickless.c` 后，
启动后以 BTIM2 的 10kHz 自由计数为时基，SysTick 改为可变间隔唤醒。
默认门槛 2ms（`MOS_TICKLESS_MIN_SLEEP_MS`），最大 100ms（`MOS_CW32_TICKLESS_MAX_SLEEP_MS`，可调 1..100）。
唤醒先补板级/MOS 毫秒时钟再响应 UART/DMA，保留不足 1ms 的余量。
PM 持锁、队列非空或窗口不足不执行 WFI；普通非 tickless idle 也检查 PM 锁。

该实现是普通 Sleep，不是 STOP/深睡；不关闭 UART/ADC/DAC/DMA 的时钟。
BTIM2 被独占，HCLK=PCLK 必须保持 96MHz；BTIM1 注入链不受影响。
BTIM2 6.5536s 回绕，两次同步必须小于该值；节点 2s 硬件狗和最长 100ms 睡眠
约束正常运行。模板项目必须自行维持此同步间隔/看门狗约束，不能关闭计时器后继续补时。
参考依据：[CW32L012 用户手册 3.4](https://www.whxy.com/uploads/files/20260210/CW32L012_UserManual_CN_V1.3.pdf)。

模板的 mos/templates/ports/cw32l012 提供硬件实现（COOP/PREEMPT 通用，SysTick 已用 isr_enter/exit 包裹）。其它 MCU 开启宏
必须提供自己的 tickless_idle_hook；不允许拿空函数充当生产实现。

在仓库根目录运行 `bash mos/tests/run_all.sh san` 会执行 `mos_timer_layout_selftest`、`mos_timer_periodic_selftest`、`mos_timer_purge_selftest` 以及 `MOS_ENABLE_TICKLESS=1` 变体，覆盖句柄代际与冲突、时钟回绕、早醒、PM 锁和满队不重试路径。如需单独编译白盒布局自测（该文件直接 `#include "mos_core.c"`，勿重复传入 `mos_core.c`）：

```bash
gcc -std=c99 -Wall -Wextra -Werror -DMOS_KERNEL=MOS_KERNEL_COOP -I mos -I mos/tests \
    mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/tests/mos_timer_layout_selftest.c -o mos_timer_layout_selftest && ./mos_timer_layout_selftest
```

按需附加 `-DMOS_TIMER_ID_BITS=8|16|32`、`-DMOS_ENABLE_TICKLESS=1` 或切换 `-DMOS_KERNEL=MOS_KERNEL_PREEMPT` 验证不同布局组合。
