/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * RS485 / Modbus RTU 主站示例
 *
 * 完整实现见 templates/mos_modbus_master_template.c：
 *   AO 管方向/超时/重试，报文编解码全部走 mos_modbus。
 *
 * 工程需同时编译：
 *   mos_common/mos_modbus.c
 *   mos_common/mos_crc.c
 *   本模板的 .c 文件及应用提供的硬件 port 实现
 *
 * 下列别名保留旧 demo 命名，便于对照旧文档；新工程请直接用
 * mos_modbus_master_template_*。
 */
#include "../templates/mos_modbus_master_template.h"

typedef mos_modbus_master_template_t mos_rs485_modbus_demo_t;

#define MODBUS_ERR_NONE      MBM_ERR_NONE
#define MODBUS_ERR_TIMEOUT   MBM_ERR_TIMEOUT
#define MODBUS_ERR_CRC       MBM_ERR_CRC
#define MODBUS_ERR_FORMAT    MBM_ERR_FORMAT
#define MODBUS_ERR_OVERFLOW  MBM_ERR_OVERFLOW

static inline bool mos_rs485_modbus_demo_init(mos_rs485_modbus_demo_t *ctx,
                                              mos_evt_t *queue, uint8_t qsize,
                                              uint8_t slave_addr,
                                              uint8_t max_retry)
{
    return mos_modbus_master_template_init(ctx, queue, qsize, 7u, slave_addr,
                                           max_retry, 50u, 200u);
}

static inline bool
mos_rs485_modbus_demo_request_read_holding(mos_rs485_modbus_demo_t *ctx,
                                           uint16_t reg, uint8_t count)
{
    return mos_modbus_master_template_read_holding(ctx, reg, count);
}

static inline bool mos_rs485_modbus_demo_tx_done_isr(mos_rs485_modbus_demo_t *ctx)
{
    return mos_modbus_master_template_tx_done_isr(ctx);
}

static inline bool mos_rs485_modbus_demo_rx_byte_isr(mos_rs485_modbus_demo_t *ctx,
                                                    uint8_t ch)
{
    return mos_modbus_master_template_rx_byte_isr(ctx, ch);
}

static inline bool
mos_rs485_modbus_demo_gap_timeout_isr(mos_rs485_modbus_demo_t *ctx)
{
    return mos_modbus_master_template_gap_timeout_isr(ctx);
}

static inline bool mos_rs485_modbus_demo_take_response(mos_rs485_modbus_demo_t *ctx,
                                                       uint8_t *buf,
                                                       uint8_t buf_size,
                                                       uint8_t *out_len)
{
    uint16_t n = 0u;
    if(!mos_modbus_master_template_take_adu(ctx, buf, buf_size, &n))
    {
        return false;
    }
    if(out_len != NULL)
    {
        *out_len = (uint8_t)n;
    }
    return true;
}

static inline uint16_t
mos_rs485_modbus_demo_first_reg_value(const mos_rs485_modbus_demo_t *ctx)
{
    return ((ctx != NULL) && (ctx->value_count > 0u)) ? ctx->values[0] : 0u;
}

static inline uint8_t
mos_rs485_modbus_demo_last_error(const mos_rs485_modbus_demo_t *ctx)
{
    return mos_modbus_master_template_last_error(ctx);
}
