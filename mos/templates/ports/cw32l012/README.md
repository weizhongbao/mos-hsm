# CW32L012 普通 Sleep tickless port（COOP/PREEMPT 通用，只此一份）

此目录提供实际寄存器实现，不是空钩子。要求 HCLK=PCLK=96MHz，独占 BTIM2。
不支持 STOP/深睡或运行期改频。模板的看门狗/最大屏蔽中断时间必须保证
至少每 6.5536s 同步一次时钟，建议看门狗周期 <=2s。

1. 将本目录的 mos_cw32_tickless.c 加入工程，并添加本目录、内核和 CW32 标准库/CMSIS 头文件路径。
2. 在 mos_conf.h 设置 MOS_ENABLE_TICKLESS=1；PM lock 默认随之开启。
3. mos_init()、时钟初始化之后，且开放业务中断前调用 mos_cw32_tickless_init()；
   删除原 SysTick_Config，SysTick_Handler 只调用 mos_cw32_tickless_systick_isr()（其内部已用 mos_isr_enter/exit 包裹，COOP/PREEMPT 通用）。
4. 板级 now_ms 使用 mos_cw32_tickless_now_ms()，禁止再次累计 tick。
5. 本文件已导出 mos_tickless_idle_hook；不要再重复定义。可在此钩子按项目健康策略喂狗。
   内核在关中断状态调用 hook，唤醒后先补时间再恢复中断。
6. UART/DMA 等业务需要禁止 CPU 休眠时，启动前 pm_lock，硬件真正停止后配对 pm_unlock。

最短休眠由 MOS_TICKLESS_MIN_SLEEP_MS 控制，默认 2ms；
最长由 MOS_CW32_TICKLESS_MAX_SLEEP_MS 控制，默认 100ms，可调 1..100。
硬件端还扣除不足 1ms 的余量和 100us 唤醒保护后复查门槛。

模板不会自动接管其它芯片的硬件；移植到其它 MCU 必须替换此 port。
开启宏而未链接 port 时，会因缺少 mos_tickless_idle_hook 明确链接失败。

验收还须上板：对照独立计时源检查早醒/回绕后的时钟漂移，检查 PM 锁期间没有 WFI，
并验证 UART 帧、ADC/DAC/DMA 和看门狗。宿主模型和 ARM 编译不能代替这些实测。
