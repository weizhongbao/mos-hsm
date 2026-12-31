/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/** @file mos_cw32_tickless.c
 * @brief SysTick 可变唤醒 + BTIM2 10kHz 自由运行计时，仅普通 Sleep。
 * HCLK=PCLK=96MHz；不支持运行期改频/STOP，不影响 BTIM1 DAC 触发。
 * BTIM2 每 6.5536s 回绕；两次同步必须小于此值（硬件狗为 2s）。
 */
#include "mos.h"
#include "mos_cw32_tickless.h"
#if MOS_ENABLE_TICKLESS
#include "cw32l012_btim.h"
#include "cw32l012_sysctrl.h"

#define BSP_TIME_HZ 10000u /* 一个计数为 100us，跨唤醒保留不足 1ms 的部分。 */
static uint16_t s_ms_boundary; /* 最近一次已记入 MOS 的整毫秒硬件计数。 */
static uint32_t s_ms;         /* 与 MOS 同步推进的板级毫秒时钟。 */
static uint32_t s_cycles_per_unit; /* 每 100us 对应的内核时钟数。 */

/* 调用方必须关 IRQ；先更新边界再投递，避免回调读取重复时间。 */
static void time_sync(void)
{
    uint16_t delta = (uint16_t)((uint16_t)CW_BTIM2->CNT - s_ms_boundary);
    uint32_t elapsed = delta / 10u;
    s_ms_boundary = (uint16_t)(s_ms_boundary + elapsed * 10u);
    s_ms += elapsed;
    mos_tick_advance(elapsed); /* elapsed=0 也处理立即到期事件。 */
}

/* 重编程前清除旧 pending；BTIM2 是唯一计时依据，清 pending 不丢时间。 */
static void wake_arm(uint32_t units)
{
    SysTick->CTRL = 0u;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
    SysTick->LOAD = units * s_cycles_per_unit - 1u;
    SysTick->VAL = 0u;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_TICKINT_Msk |
                    SysTick_CTRL_ENABLE_Msk;
}

/* 保持下一毫秒边界附近唤醒，而不是每次早醒都重新延后一个完整毫秒。 */
static void periodic_restore(void)
{
    uint16_t fraction = (uint16_t)((uint16_t)CW_BTIM2->CNT - s_ms_boundary);
    wake_arm(fraction < 10u ? 10u - fraction : 1u);
}

/* 初始化 BTIM2 自由运行计时并唤醒首次 SysTick 周期；要求 HCLK=96MHz。 */
void mos_cw32_tickless_init(void)
{
    BTIM_TimeBaseInitTypeDef init = {0};
    if(SystemCoreClock != 96000000u) { NVIC_SystemReset(); return; }
    /* board clock_init 固定 PCLK=HCLK；不能由业务重新占用 BTIM2。 */
    __SYSCTRL_BTIM123_CLK_ENABLE();
    BTIM_DeInit(CW_BTIM2);
    init.BTIM_Prescaler = (uint16_t)(SystemCoreClock / BSP_TIME_HZ - 1u);
    init.BTIM_Period = UINT16_MAX;
    init.BTIM_Mode = BTIM_MODE_TIMER;
    init.BTIM_CountMode = BTIM_COUNT_MODE_REPETITIVE;
    BTIM_TimeBaseInit(CW_BTIM2, &init);
    BTIM_GenerateEvent(CW_BTIM2, BTIM_EVENTSOURCE_UPDATE); /* 装载 PSC。 */
    BTIM_SetCounter(CW_BTIM2, 0u);
    BTIM_ClearITPendingBit(CW_BTIM2, BTIM_IT_UPDATE);
    s_ms_boundary = 0u;
    s_ms = 0u;
    s_cycles_per_unit = SystemCoreClock / BSP_TIME_HZ;
    BTIM_Cmd(CW_BTIM2, ENABLE);
    NVIC_SetPriority(SysTick_IRQn, (1u << __NVIC_PRIO_BITS) - 1u);
    wake_arm(10u);
}

/* SysTick 处理：PREEMPT 下 isr_enter/exit 让 tick 投递的事件在退出 ISR 后才激活（临界区之外）。 */
void mos_cw32_tickless_systick_isr(void)
{
    mos_crit_token_t key;

    mos_isr_enter();
    key = mos_critical_enter_save();
    time_sync();
    periodic_restore();
    mos_critical_exit_restore(key);
    mos_isr_exit();
}

/* 返回板级毫秒时钟当前值；由 BTIM2 计数同步推进。 */
uint32_t mos_cw32_tickless_now_ms(void) { return s_ms; }

/* 读取 idle_timeout 后重设 SysTick；BTIM2 保持真实时间，提前唤醒用于量化余数补偿。 */
void mos_cw32_tickless_idle(void)
{
    mos_crit_token_t key = mos_critical_enter_save();
    uint32_t wait, units;
    uint16_t fraction;
    if(s_cycles_per_unit == 0u)
    {
        /* 忘记初始化不能悄悄进入无有效唤醒源的睡眠。 */
        NVIC_SystemReset();
        mos_critical_exit_restore(key);
        return;
    }
    time_sync(); /* 先推进实际时间，再检查 PM/队列/定时器。 */
    wait = mos_idle_timeout(MOS_CW32_TICKLESS_MAX_SLEEP_MS);
    if(wait != 0u)
    {
        fraction = (uint16_t)((uint16_t)CW_BTIM2->CNT - s_ms_boundary);
        units = wait * 10u;
        /* 留一个 100us 量化保护，提前唤醒可接受，不能向上延迟截止时间。 */
        if(units > (uint32_t)fraction + 1u &&
           units - fraction - 1u >= MOS_TICKLESS_MIN_SLEEP_MS * 10u)
        {
            wake_arm(units - fraction - 1u);
            SCB->SCR &= ~(SCB_SCR_SLEEPDEEP_Msk | SCB_SCR_SLEEPONEXIT_Msk);
            __DSB();
            __WFI(); /* IRQ 仍屏蔽；pending 唤醒后先补时，再响应外设 ISR。 */
            __ISB();
            SysTick->CTRL = 0u;
            time_sync();
        }
    }
    periodic_restore();
    mos_critical_exit_restore(key);
}
/* tickless=1 时内核要求的强符号。硬件狗可在此按项目策略刷新。 */
void mos_tickless_idle_hook(void) { mos_cw32_tickless_idle(); }
#endif
