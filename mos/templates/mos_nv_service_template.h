/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_NV_SERVICE_TEMPLATE_H
#define MOS_NV_SERVICE_TEMPLATE_H

#include "mos.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef NV_TPL_IMAGE_MAX
#define NV_TPL_IMAGE_MAX 64u
#endif

typedef struct {
    mos_ao_t       ao;                /* 内核 AO 控制块 */
    mos_timer_id_t flush_timer;       /* 合并写入延时句柄 */
    mos_timer_id_t commit_timer;      /* 当前写入超时句柄 */
    uint32_t       flush_generation;  /* 区分重置前已入队的延时事件 */
    uint32_t       commit_generation; /* 区分取消前已入队的写入超时事件 */
    volatile uint32_t commit_seq;     /* 区分当前写入与已入队的旧完成事件 */
    uint8_t        shadow[NV_TPL_IMAGE_MAX]; /* 最新应用配置镜像；AO 写入 */
    uint8_t        write_buf[NV_TPL_IMAGE_MAX]; /* 提交期间稳定的写入副本 */
    uint16_t       image_size;        /* 有效镜像字节数 */
    bool           dirty;             /* 镜像尚未提交；AO 写入 */
    bool           hw_active;         /* 硬件非阻塞写入进行中；AO 写入 */
    bool           force_pending;     /* 提交期间收到强制刷盘请求；AO 写入 */
    bool           timer_handoff;     /* 内部标记：重入 COMMIT 前已装载新超时 */
    uint8_t        max_retry;          /* 单次提交最大重试数 */
    uint8_t        retry_left;         /* 当前事务剩余重试数；AO 写入 */
    uint32_t       flush_delay_ms;     /* 合并写入等待时间，单位毫秒 */
    uint32_t       commit_timeout_ms; /* 单次写入超时时限，单位毫秒 */
    uint32_t       commit_count;       /* 成功提交次数；AO 累计 */
    uint32_t       fail_count;         /* 提交失败次数；AO 累计 */
    uint32_t       timer_fail_count;   /* 定时器/立即刷新投递失败数；AO 饱和累计 */
} mos_nv_service_template_t;

/* 在 AO 任务中启动非阻塞写入，避免 ISR 或状态机调度路径阻塞。 */
void mos_nv_service_template_port_begin_write(mos_nv_service_template_t *ctx,
                                              const uint8_t *data, uint16_t len);
/* 在 AO 任务中非阻塞中止写入；返回后不得再报告该写入 DONE/FAIL，因为序号只过滤已入队事件。 */
void mos_nv_service_template_port_abort_write(mos_nv_service_template_t *ctx);

bool mos_nv_service_template_init(mos_nv_service_template_t *ctx,
                                  mos_evt_t *queue_storage, uint8_t qsize,
                                  uint8_t prio, uint16_t image_size,
                                  uint32_t flush_delay_ms, uint8_t max_retry,
                                  uint32_t commit_timeout_ms);
bool mos_nv_service_template_set(mos_nv_service_template_t *ctx,
                                 uint16_t offset, const void *data, uint16_t len);
bool mos_nv_service_template_force_flush(mos_nv_service_template_t *ctx);
bool mos_nv_service_template_hw_done_isr(mos_nv_service_template_t *ctx);
bool mos_nv_service_template_hw_fail_isr(mos_nv_service_template_t *ctx);

#ifdef __cplusplus
}
#endif

#endif
