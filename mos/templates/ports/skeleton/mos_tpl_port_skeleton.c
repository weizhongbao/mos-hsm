/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#error "复制到工程后逐个实现硬件停止/启动，再删除本行"

#include "../../mos_adc_service_template.h"
#include "../../mos_bus_txn_service_template.h"
#include "../../mos_can_service_template.h"
#include "../../mos_modbus_master_template.h"
#include "../../mos_modbus_slave_template.h"
#include "../../mos_nv_service_template.h"
#include "../../mos_power_service_template.h"
#include "../../mos_rs485_service_template.h"
#include "../../mos_uart_tx_service_template.h"
#include "../../mos_watchdog_service_template.h"

void mos_adc_service_template_port_start(mos_adc_service_template_t *ctx)
{
    (void)ctx;
}

void mos_adc_service_template_port_abort(mos_adc_service_template_t *ctx)
{
    (void)ctx;
}

void mos_bus_txn_service_template_port_start(mos_bus_txn_service_template_t *ctx,
                                             const mos_bus_txn_tpl_req_t *req)
{
    (void)ctx;
    (void)req;
}

void mos_bus_txn_service_template_port_abort(mos_bus_txn_service_template_t *ctx)
{
    (void)ctx;
}

void mos_can_service_template_port_send(mos_can_service_template_t *ctx,
                                        const mos_can_tpl_frame_t *frame)
{
    (void)ctx;
    (void)frame;
}

void mos_can_service_template_port_abort(mos_can_service_template_t *ctx)
{
    (void)ctx;
}

void mos_can_service_template_port_recover(mos_can_service_template_t *ctx)
{
    (void)ctx;
}

void mos_modbus_master_template_port_dir_tx(mos_modbus_master_template_t *ctx)
{
    (void)ctx;
}

void mos_modbus_master_template_port_dir_rx(mos_modbus_master_template_t *ctx)
{
    (void)ctx;
}

void mos_modbus_master_template_port_send(mos_modbus_master_template_t *ctx,
                                          const uint8_t *data, uint16_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
}

void mos_modbus_master_template_port_stop_tx(mos_modbus_master_template_t *ctx)
{
    (void)ctx;
}

void mos_modbus_slave_template_port_dir_tx(mos_modbus_slave_template_t *ctx)
{
    (void)ctx;
}

void mos_modbus_slave_template_port_dir_rx(mos_modbus_slave_template_t *ctx)
{
    (void)ctx;
}

void mos_modbus_slave_template_port_send(mos_modbus_slave_template_t *ctx,
                                         const uint8_t *data, uint16_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
}

void mos_modbus_slave_template_port_stop_tx(mos_modbus_slave_template_t *ctx)
{
    (void)ctx;
}

void mos_nv_service_template_port_begin_write(mos_nv_service_template_t *ctx,
                                              const uint8_t *data, uint16_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
}

void mos_nv_service_template_port_abort_write(mos_nv_service_template_t *ctx)
{
    (void)ctx;
}

void mos_power_service_template_port_enter_sleep(mos_power_service_template_t *ctx)
{
    (void)ctx;
}

void mos_power_service_template_port_leave_sleep(mos_power_service_template_t *ctx)
{
    (void)ctx;
}

void mos_rs485_service_template_port_dir_tx(mos_rs485_service_template_t *ctx)
{
    (void)ctx;
}

void mos_rs485_service_template_port_dir_rx(mos_rs485_service_template_t *ctx)
{
    (void)ctx;
}

void mos_rs485_service_template_port_send(mos_rs485_service_template_t *ctx,
                                          const uint8_t *data, uint16_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
}

void mos_rs485_service_template_port_stop_tx(mos_rs485_service_template_t *ctx)
{
    (void)ctx;
}

void mos_uart_tx_service_template_port_start(mos_uart_tx_service_template_t *ctx,
                                             const uint8_t *data, uint16_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
}

void mos_uart_tx_service_template_port_stop(mos_uart_tx_service_template_t *ctx)
{
    (void)ctx;
}

void mos_watchdog_service_template_port_feed(mos_watchdog_service_template_t *ctx)
{
    (void)ctx;
}
