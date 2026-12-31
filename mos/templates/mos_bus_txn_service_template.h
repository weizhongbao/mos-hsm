/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_BUS_TXN_SERVICE_TEMPLATE_H
#define MOS_BUS_TXN_SERVICE_TEMPLATE_H

#include "mos.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef BUS_TPL_QDEPTH
#define BUS_TPL_QDEPTH 4u
#endif

enum
{
    BUS_TPL_ST_OK = 0u,
    BUS_TPL_ST_ERROR,
    BUS_TPL_ST_TIMEOUT
};

typedef struct
{
    const uint8_t *tx;   /* 借用；完成前调用方保持有效；读可为 NULL */
    uint8_t       *rx;   /* 借用；完成前调用方保持有效；写可为 NULL */
    uint16_t       len;
    uint16_t       addr; /* 7/8/16 位设备或寄存器地址，由 hw 解释 */
    uint32_t       tag;  /* 调用方关联元，原样进结果邮箱 */
    uint8_t        used; /* 1=已预留，完成前不可复用 */
} mos_bus_txn_tpl_req_t;

typedef struct
{
    mos_ao_t              ao;
    mos_timer_id_t        timeout_timer;
    uint32_t              timeout_generation;
    uint32_t              timeout_ms;
    volatile uint32_t     txn_seq; /* 区分当前事务与超时前已入队的完成事件 */
    mos_bus_txn_tpl_req_t slots[BUS_TPL_QDEPTH];
    uint8_t               head; /* 下一消费下标；AO 写 */
    uint8_t               tail; /* 下一生产下标；任务写（与 AO 同线程或互斥） */
    uint8_t               count;
    uint8_t               active; /* 当前 BUSY 槽下标；仅 BUSY 有效 */
    bool                  active_valid;
    volatile bool         response_ready;
    uint8_t               result_status;
    uint16_t              result_len;
    uint32_t              result_tag;
    uint32_t              result_overwrite_count; /* 未取邮箱结果被覆盖数 */
    uint32_t              ok_count;
    uint32_t              timeout_count;
    uint32_t              error_count;
    uint32_t              queue_drop_count;
    uint32_t              timer_fail_count;
} mos_bus_txn_service_template_t;

/* 在 AO 任务中启动非阻塞硬件事务，避免 ISR 执行驱动工作。 */
void mos_bus_txn_service_template_port_start(mos_bus_txn_service_template_t *ctx,
                                             const mos_bus_txn_tpl_req_t *req);
/* 最终完成时 BUSY EXIT 也会调用；硬件空闲时须幂等返回。返回后不得再报告被中止事务的完成/错误，因为序号只过滤已入队事件。 */
void mos_bus_txn_service_template_port_abort(mos_bus_txn_service_template_t *ctx);

bool mos_bus_txn_service_template_init(mos_bus_txn_service_template_t *ctx,
                                       mos_evt_t *queue_storage, uint8_t qsize,
                                       uint8_t prio, uint32_t timeout_ms);
bool mos_bus_txn_service_template_submit_xfer(mos_bus_txn_service_template_t *ctx,
                                              const uint8_t *tx, uint8_t *rx,
                                              uint16_t len, uint16_t addr,
                                              uint32_t tag);
bool mos_bus_txn_service_template_submit_read(mos_bus_txn_service_template_t *ctx,
                                              uint8_t *rx, uint16_t len,
                                              uint16_t addr, uint32_t tag);
bool mos_bus_txn_service_template_submit_write(mos_bus_txn_service_template_t *ctx,
                                               const uint8_t *tx, uint16_t len,
                                               uint16_t addr, uint32_t tag);
bool mos_bus_txn_service_template_done_isr(mos_bus_txn_service_template_t *ctx);
bool mos_bus_txn_service_template_error_isr(mos_bus_txn_service_template_t *ctx);
bool mos_bus_txn_service_template_take_result(mos_bus_txn_service_template_t *ctx,
                                              uint8_t *status, uint16_t *len,
                                              uint32_t *tag);

#ifdef __cplusplus
}
#endif

#endif
