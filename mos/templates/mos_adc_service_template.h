/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_ADC_SERVICE_TEMPLATE_H
#define MOS_ADC_SERVICE_TEMPLATE_H

#include "mos.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    mos_ao_t       ao;               /* 内核 AO 控制块 */
    mos_timer_id_t poll_timer;       /* 周期采样定时器句柄 */
    mos_timer_id_t timeout_timer;    /* 当前转换超时句柄 */
    uint32_t       poll_generation;   /* 区分取消前已入队的采样事件 */
    uint32_t       timeout_generation;/* 区分取消前已入队的超时事件 */
    volatile uint32_t conv_seq;       /* 区分当前转换与已入队的旧完成事件 */
    volatile bool  hw_active;         /* 当前转换进行中，过滤空闲态误触发中断 */
    volatile bool  sample_latched;    /* 已锁存本轮样本，避免重复中断覆写 isr_sample */
    volatile uint32_t isr_sample;     /* 暂存 ISR 样本，供 AO 消费 */
    uint32_t       poll_period_ms;   /* 采样周期，单位毫秒 */
    uint32_t       timeout_ms;       /* 转换超时，单位毫秒 */
    uint32_t       last_sample;      /* 最近一次采样值；AO 写入 */
    uint32_t       ok_count;         /* 成功采样次数；AO 累计 */
    uint32_t       err_count;        /* 转换失败次数；AO 累计 */
    uint32_t       timer_fail_count; /* 定时器装载失败次数；AO 饱和累计 */
} mos_adc_service_template_t;

/* 该回调在 AO 任务中调用且不能阻塞，避免延长调度路径。 */
void mos_adc_service_template_port_start(mos_adc_service_template_t *ctx);
/* 该回调在 AO 任务中调用且不能阻塞；返回后不得再报告被中止转换的完成事件，因为序号只过滤已入队事件。 */
void mos_adc_service_template_port_abort(mos_adc_service_template_t *ctx);

bool mos_adc_service_template_init(mos_adc_service_template_t *ctx,
                                   mos_evt_t *queue_storage, uint8_t qsize,
                                   uint8_t prio, uint32_t poll_period_ms,
                                   uint32_t timeout_ms);
bool mos_adc_service_template_complete_isr(mos_adc_service_template_t *ctx,
                                           bool ok, uint32_t sample);
uint32_t mos_adc_service_template_last_sample(const mos_adc_service_template_t *ctx);

#ifdef __cplusplus
}
#endif

#endif
