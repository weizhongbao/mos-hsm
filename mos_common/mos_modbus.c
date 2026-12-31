/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * Modbus RTU PDU/ADU：
 *   前半 — 主站组请求 / 拆响应（含线圈）
 *   后半 — 从站 handle（回调表 + 广播静默 + 异常规范化）
 * 无 UART；CRC 走 mos_crc16_modbus。
 */
#include "mos_modbus.h"

#if MOS_COMMON_ENABLE_MODBUS

#include "mos_crc.h"

#include <stddef.h>
#include <string.h>

/* ---- 字节序与异常规范化 ---- */

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static uint16_t get_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

/* 回调非 02/03/04 时归一为 04（从站设备故障）。 */
static uint8_t normalize_exception(uint8_t exception)
{
    return ((exception == 0x02u) || (exception == 0x03u) ||
            (exception == 0x04u))
               ? exception
               : 0x04u;
}

/* ---- 主站：CRC / 组请求 ---- */

uint16_t mos_modbus_adu_append_crc(uint8_t *adu, uint16_t len, uint16_t cap)
{
    uint16_t crc;

    if((adu == NULL) || (len < 2u) || (len > (MOS_MODBUS_ADU_MAX - 2u)) ||
       (cap < 2u) || (len > (uint16_t)(cap - 2u)))
    {
        return 0u;
    }
    crc = mos_crc16_modbus(adu, len);
    adu[len] = (uint8_t)(crc & 0xFFu);
    adu[len + 1u] = (uint8_t)(crc >> 8);
    return (uint16_t)(len + 2u);
}

bool mos_modbus_adu_check_crc(const uint8_t *adu, uint16_t len)
{
    uint16_t crc;
    uint16_t got;

    if((adu == NULL) || (len < 4u) || (len > MOS_MODBUS_ADU_MAX))
    {
        return false;
    }
    crc = mos_crc16_modbus(adu, (size_t)(len - 2u));
    got = (uint16_t)adu[len - 2u] | ((uint16_t)adu[len - 1u] << 8);
    return crc == got;
}

uint16_t mos_modbus_build_read_bits(uint8_t *adu, uint16_t cap, uint8_t unit,
                                    uint8_t fc, uint16_t addr, uint16_t qty)
{
    if((adu == NULL) || (cap < 8u) || (qty == 0u) || (qty > 2000u) ||
       ((fc != MOS_MODBUS_FC_READ_COILS) &&
        (fc != MOS_MODBUS_FC_READ_DISCRETE)))
    {
        return 0u;
    }
    adu[0] = unit;
    adu[1] = fc;
    put_be16(&adu[2], addr);
    put_be16(&adu[4], qty);
    return mos_modbus_adu_append_crc(adu, 6u, cap);
}

uint16_t mos_modbus_build_read_regs(uint8_t *adu, uint16_t cap, uint8_t unit,
                                    uint8_t fc, uint16_t addr, uint16_t qty)
{
    if((adu == NULL) || (cap < 8u) || (qty == 0u) || (qty > 125u) ||
       ((fc != MOS_MODBUS_FC_READ_HOLDING) && (fc != MOS_MODBUS_FC_READ_INPUT)))
    {
        return 0u;
    }
    adu[0] = unit;
    adu[1] = fc;
    put_be16(&adu[2], addr);
    put_be16(&adu[4], qty);
    return mos_modbus_adu_append_crc(adu, 6u, cap);
}

uint16_t mos_modbus_build_write_coil(uint8_t *adu, uint16_t cap, uint8_t unit,
                                     uint16_t addr, bool on)
{
    if((adu == NULL) || (cap < 8u))
    {
        return 0u;
    }
    adu[0] = unit;
    adu[1] = MOS_MODBUS_FC_WRITE_COIL;
    put_be16(&adu[2], addr);
    put_be16(&adu[4], on ? 0xFF00u : 0x0000u);
    return mos_modbus_adu_append_crc(adu, 6u, cap);
}

uint16_t mos_modbus_build_write_reg(uint8_t *adu, uint16_t cap, uint8_t unit,
                                    uint16_t addr, uint16_t value)
{
    if((adu == NULL) || (cap < 8u))
    {
        return 0u;
    }
    adu[0] = unit;
    adu[1] = MOS_MODBUS_FC_WRITE_REG;
    put_be16(&adu[2], addr);
    put_be16(&adu[4], value);
    return mos_modbus_adu_append_crc(adu, 6u, cap);
}

uint16_t mos_modbus_build_write_coils(uint8_t *adu, uint16_t cap, uint8_t unit,
                                      uint16_t addr, const uint8_t *bits,
                                      uint16_t qty)
{
    uint16_t byte_count;
    uint16_t pdu_len;

    if((adu == NULL) || (bits == NULL) || (qty == 0u) || (qty > 1968u))
    {
        return 0u;
    }
    byte_count = (uint16_t)((qty + 7u) / 8u);
    pdu_len = (uint16_t)(7u + byte_count);
    if((uint16_t)(pdu_len + 2u) > cap)
    {
        return 0u;
    }
    adu[0] = unit;
    adu[1] = MOS_MODBUS_FC_WRITE_COILS;
    put_be16(&adu[2], addr);
    put_be16(&adu[4], qty);
    adu[6] = (uint8_t)byte_count;
    memcpy(&adu[7], bits, byte_count);
    if((qty & 7u) != 0u)
    {
        adu[7u + byte_count - 1u] &= (uint8_t)((1u << (qty & 7u)) - 1u);
    }
    return mos_modbus_adu_append_crc(adu, pdu_len, cap);
}

uint16_t mos_modbus_build_write_regs(uint8_t *adu, uint16_t cap, uint8_t unit,
                                     uint16_t addr, const uint16_t *values,
                                     uint16_t qty)
{
    uint16_t i;
    uint16_t pdu_len;

    if((adu == NULL) || (values == NULL) || (qty == 0u) || (qty > 123u))
    {
        return 0u;
    }
    pdu_len = (uint16_t)(7u + qty * 2u);
    if((uint16_t)(pdu_len + 2u) > cap)
    {
        return 0u;
    }
    adu[0] = unit;
    adu[1] = MOS_MODBUS_FC_WRITE_REGS;
    put_be16(&adu[2], addr);
    put_be16(&adu[4], qty);
    adu[6] = (uint8_t)(qty * 2u);
    for(i = 0u; i < qty; i++)
    {
        put_be16(&adu[7u + i * 2u], values[i]);
    }
    return mos_modbus_adu_append_crc(adu, pdu_len, cap);
}

/* ---- 主站：拆响应（异常须恰 5 字节且码≠0） ---- */

static int priv_parse_exception(const uint8_t *adu, uint16_t len, uint8_t unit,
                                uint8_t fc, uint8_t *exc_out)
{
    if(exc_out != NULL)
    {
        *exc_out = 0u;
    }
    if(adu == NULL)
    {
        return MOS_MODBUS_ERR_ARG;
    }
    if(!mos_modbus_adu_check_crc(adu, len))
    {
        return MOS_MODBUS_ERR_CRC;
    }
    if((len < 5u) || (adu[0] != unit))
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    if((adu[1] & 0x80u) != 0u)
    {
        if((len != 5u) || ((adu[1] & 0x7Fu) != fc) || (adu[2] == 0u))
        {
            return MOS_MODBUS_ERR_FORMAT;
        }
        if(exc_out != NULL)
        {
            *exc_out = adu[2];
        }
        return MOS_MODBUS_ERR_EXCEPTION;
    }
    return MOS_MODBUS_OK;
}

int mos_modbus_parse_read_bits(const uint8_t *adu, uint16_t len, uint8_t unit,
                               uint8_t fc, uint8_t *bits, uint16_t max_bytes,
                               uint16_t expect_qty, uint8_t *exc_out)
{
    uint8_t byte_count;
    uint16_t need;

    if(exc_out != NULL)
    {
        *exc_out = 0u;
    }
    if((adu == NULL) || (bits == NULL) || (max_bytes == 0u) ||
       (expect_qty == 0u) || (expect_qty > 2000u) ||
       ((fc != 0x01u) && (fc != 0x02u)))
    {
        return MOS_MODBUS_ERR_ARG;
    }
    if(!mos_modbus_adu_check_crc(adu, len))
    {
        return MOS_MODBUS_ERR_CRC;
    }
    if(len < 5u || adu[0] != unit)
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    if((adu[1] & 0x80u) != 0u)
    {
        if((len != 5u) || ((adu[1] & 0x7Fu) != fc) || (adu[2] == 0u))
        {
            return MOS_MODBUS_ERR_FORMAT;
        }
        if(exc_out != NULL)
        {
            *exc_out = adu[2];
        }
        return MOS_MODBUS_ERR_EXCEPTION;
    }
    if((adu[1] != fc) || (len < 5u))
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    byte_count = adu[2];
    need = (uint16_t)((expect_qty + 7u) / 8u);
    if((byte_count != need) || ((uint16_t)(3u + byte_count + 2u) != len))
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    if(byte_count > max_bytes)
    {
        return MOS_MODBUS_ERR_SPACE;
    }
    memcpy(bits, &adu[3], byte_count);
    return MOS_MODBUS_OK;
}

int mos_modbus_parse_read_regs(const uint8_t *adu, uint16_t len, uint8_t unit,
                               uint8_t fc, uint16_t *values, uint16_t max_qty,
                               uint16_t expect_qty, uint8_t *exc_out)
{
    uint8_t byte_count;
    uint16_t i;

    if(exc_out != NULL)
    {
        *exc_out = 0u;
    }
    if((adu == NULL) || (values == NULL) || (max_qty == 0u) ||
       (expect_qty == 0u) || (expect_qty > 125u) ||
       ((fc != 0x03u) && (fc != 0x04u)))
    {
        return MOS_MODBUS_ERR_ARG;
    }
    if(!mos_modbus_adu_check_crc(adu, len))
    {
        return MOS_MODBUS_ERR_CRC;
    }
    if(len < 5u || adu[0] != unit)
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    if((adu[1] & 0x80u) != 0u)
    {
        if((len != 5u) || ((adu[1] & 0x7Fu) != fc) || (adu[2] == 0u))
        {
            return MOS_MODBUS_ERR_FORMAT;
        }
        if(exc_out != NULL)
        {
            *exc_out = adu[2];
        }
        return MOS_MODBUS_ERR_EXCEPTION;
    }
    if((adu[1] != fc) || (len < 5u))
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    byte_count = adu[2];
    if((byte_count != (uint8_t)(expect_qty * 2u)) ||
       ((uint16_t)(5u + byte_count) != len))
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    if(expect_qty > max_qty)
    {
        return MOS_MODBUS_ERR_SPACE;
    }
    for(i = 0u; i < expect_qty; i++)
    {
        values[i] = get_be16(&adu[3u + i * 2u]);
    }
    return MOS_MODBUS_OK;
}

int mos_modbus_parse_write_coil(const uint8_t *adu, uint16_t len, uint8_t unit,
                                uint16_t expect_addr, bool expect_on,
                                uint8_t *exc_out)
{
    uint16_t expect_raw = expect_on ? 0xFF00u : 0x0000u;
    int rc = priv_parse_exception(adu, len, unit, MOS_MODBUS_FC_WRITE_COIL,
                                  exc_out);
    if(rc != MOS_MODBUS_OK)
    {
        return rc;
    }
    if((len != 8u) || (adu[1] != MOS_MODBUS_FC_WRITE_COIL))
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    if((get_be16(&adu[2]) != expect_addr) || (get_be16(&adu[4]) != expect_raw))
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    return MOS_MODBUS_OK;
}

int mos_modbus_parse_write_reg(const uint8_t *adu, uint16_t len, uint8_t unit,
                               uint16_t expect_addr, uint16_t expect_value,
                               uint8_t *exc_out)
{
    int rc = priv_parse_exception(adu, len, unit, MOS_MODBUS_FC_WRITE_REG,
                                  exc_out);
    if(rc != MOS_MODBUS_OK)
    {
        return rc;
    }
    if((len != 8u) || (adu[1] != MOS_MODBUS_FC_WRITE_REG))
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    if((get_be16(&adu[2]) != expect_addr) ||
       (get_be16(&adu[4]) != expect_value))
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    return MOS_MODBUS_OK;
}

static int priv_parse_write_qty_echo(const uint8_t *adu, uint16_t len,
                                     uint8_t unit, uint8_t fc,
                                     uint16_t expect_addr, uint16_t expect_qty,
                                     uint8_t *exc_out)
{
    int rc = priv_parse_exception(adu, len, unit, fc, exc_out);
    if(rc != MOS_MODBUS_OK)
    {
        return rc;
    }
    if((len != 8u) || (adu[1] != fc))
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    if((get_be16(&adu[2]) != expect_addr) ||
       (get_be16(&adu[4]) != expect_qty))
    {
        return MOS_MODBUS_ERR_FORMAT;
    }
    return MOS_MODBUS_OK;
}

int mos_modbus_parse_write_coils(const uint8_t *adu, uint16_t len, uint8_t unit,
                                uint16_t expect_addr, uint16_t expect_qty,
                                uint8_t *exc_out)
{
    return priv_parse_write_qty_echo(adu, len, unit, MOS_MODBUS_FC_WRITE_COILS,
                                     expect_addr, expect_qty, exc_out);
}

int mos_modbus_parse_write_regs(const uint8_t *adu, uint16_t len, uint8_t unit,
                                uint16_t expect_addr, uint16_t expect_qty,
                                uint8_t *exc_out)
{
    return priv_parse_write_qty_echo(adu, len, unit, MOS_MODBUS_FC_WRITE_REGS,
                                     expect_addr, expect_qty, exc_out);
}

/* ---- 从站：纯 handle（先校验 rsp 容量再写/调回调） ---- */

bool mos_modbus_slave_init(mos_modbus_slave_t *slave, uint8_t unit,
                           const mos_modbus_slave_handlers_t *handlers,
                           void *context)
{
    if((slave == NULL) || (unit == 0u) || (unit > 247u))
    {
        return false;
    }
    memset(slave, 0, sizeof(*slave));
    if(handlers != NULL)
    {
        slave->handlers = *handlers;
    }
    slave->context = context;
    slave->unit = unit;
    return true;
}

/* 响应 ADU = PDU + 2 CRC；不足则拒绝，避免先写后失败。 */
static bool slave_rsp_fits(uint16_t pdu_len, uint16_t rsp_cap)
{
    return ((uint16_t)(pdu_len + 2u) <= rsp_cap);
}

static int slave_finish(uint8_t *rsp, uint16_t pdu_len, uint16_t rsp_cap,
                        uint16_t *rsp_len)
{
    uint16_t n;

    if(!slave_rsp_fits(pdu_len, rsp_cap))
    {
        *rsp_len = 0u;
        return MOS_MODBUS_ERR_SPACE;
    }
    n = mos_modbus_adu_append_crc(rsp, pdu_len, rsp_cap);
    if(n == 0u)
    {
        *rsp_len = 0u;
        return MOS_MODBUS_ERR_SPACE;
    }
    *rsp_len = n;
    return MOS_MODBUS_OK;
}

static int slave_exception(mos_modbus_slave_t *slave, uint8_t unit, uint8_t fc,
                           uint8_t code, uint8_t *rsp, uint16_t rsp_cap,
                           uint16_t *rsp_len)
{
    if(!slave_rsp_fits(3u, rsp_cap))
    {
        *rsp_len = 0u;
        return MOS_MODBUS_ERR_SPACE;
    }
    rsp[0] = unit;
    rsp[1] = (uint8_t)(fc | 0x80u);
    rsp[2] = code;
    slave->stats.exceptions_sent++;
    return slave_finish(rsp, 3u, rsp_cap, rsp_len);
}

static int handle_read_bits(mos_modbus_slave_t *slave, const uint8_t *req,
                            uint8_t *rsp, uint16_t rsp_cap, uint16_t *rsp_len,
                            bool discrete, bool broadcast)
{
    uint16_t start = get_be16(&req[2]);
    uint16_t count = get_be16(&req[4]);
    uint16_t bytes = (uint16_t)((count + 7u) / 8u);
    uint8_t *bits = slave->workspace.bits;
    mos_modbus_slave_read_bits_fn cb =
        discrete ? slave->handlers.read_discrete : slave->handlers.read_coils;
    uint8_t exc;

    if(broadcast)
    {
        return MOS_MODBUS_OK;
    }
    if((count == 0u) || (count > 2000u))
    {
        return slave_exception(slave, req[0], req[1], 0x03u, rsp, rsp_cap,
                               rsp_len);
    }
    if(((uint32_t)start + (uint32_t)count) > 0x10000u)
    {
        return slave_exception(slave, req[0], req[1], 0x02u, rsp, rsp_cap,
                               rsp_len);
    }
    if(cb == NULL)
    {
        return slave_exception(slave, req[0], req[1], 0x01u, rsp, rsp_cap,
                               rsp_len);
    }
    if(!slave_rsp_fits((uint16_t)(3u + bytes), rsp_cap))
    {
        *rsp_len = 0u;
        return MOS_MODBUS_ERR_SPACE;
    }
    memset(bits, 0, bytes);
    exc = cb(start, count, bits, slave->context);
    if(exc != 0u)
    {
        return slave_exception(slave, req[0], req[1], normalize_exception(exc),
                               rsp, rsp_cap, rsp_len);
    }
    if((count & 7u) != 0u)
    {
        bits[bytes - 1u] &= (uint8_t)((1u << (count & 7u)) - 1u);
    }
    rsp[0] = req[0];
    rsp[1] = req[1];
    rsp[2] = (uint8_t)bytes;
    memcpy(&rsp[3], bits, bytes);
    return slave_finish(rsp, (uint16_t)(3u + bytes), rsp_cap, rsp_len);
}

static int handle_read_regs(mos_modbus_slave_t *slave, const uint8_t *req,
                            uint8_t *rsp, uint16_t rsp_cap, uint16_t *rsp_len,
                            bool input, bool broadcast)
{
    uint16_t start = get_be16(&req[2]);
    uint16_t count = get_be16(&req[4]);
    uint16_t *values = slave->workspace.regs;
    mos_modbus_slave_read_regs_fn cb =
        input ? slave->handlers.read_input : slave->handlers.read_holding;
    uint16_t i;
    uint8_t exc;

    if(broadcast)
    {
        return MOS_MODBUS_OK;
    }
    if((count == 0u) || (count > 125u))
    {
        return slave_exception(slave, req[0], req[1], 0x03u, rsp, rsp_cap,
                               rsp_len);
    }
    if(((uint32_t)start + (uint32_t)count) > 0x10000u)
    {
        return slave_exception(slave, req[0], req[1], 0x02u, rsp, rsp_cap,
                               rsp_len);
    }
    if(cb == NULL)
    {
        return slave_exception(slave, req[0], req[1], 0x01u, rsp, rsp_cap,
                               rsp_len);
    }
    if(!slave_rsp_fits((uint16_t)(3u + count * 2u), rsp_cap))
    {
        *rsp_len = 0u;
        return MOS_MODBUS_ERR_SPACE;
    }
    exc = cb(start, count, values, slave->context);
    if(exc != 0u)
    {
        return slave_exception(slave, req[0], req[1], normalize_exception(exc),
                               rsp, rsp_cap, rsp_len);
    }
    rsp[0] = req[0];
    rsp[1] = req[1];
    rsp[2] = (uint8_t)(count * 2u);
    for(i = 0u; i < count; i++)
    {
        put_be16(&rsp[3u + i * 2u], values[i]);
    }
    return slave_finish(rsp, (uint16_t)(3u + count * 2u), rsp_cap, rsp_len);
}

static int handle_write_single(mos_modbus_slave_t *slave, const uint8_t *req,
                               uint8_t *rsp, uint16_t rsp_cap, uint16_t *rsp_len,
                               bool coil, bool broadcast)
{
    uint16_t address = get_be16(&req[2]);
    uint16_t raw = get_be16(&req[4]);
    uint8_t bits[1];
    uint16_t value = raw;
    uint8_t exc;

    if(coil)
    {
        if((raw != 0xFF00u) && (raw != 0x0000u))
        {
            if(broadcast)
            {
                return MOS_MODBUS_OK;
            }
            return slave_exception(slave, req[0], req[1], 0x03u, rsp, rsp_cap,
                                   rsp_len);
        }
        if(slave->handlers.write_coils == NULL)
        {
            if(broadcast)
            {
                return MOS_MODBUS_OK;
            }
            return slave_exception(slave, req[0], req[1], 0x01u, rsp, rsp_cap,
                                   rsp_len);
        }
        if(!broadcast && !slave_rsp_fits(6u, rsp_cap))
        {
            *rsp_len = 0u;
            return MOS_MODBUS_ERR_SPACE;
        }
        bits[0] = (raw == 0xFF00u) ? 1u : 0u;
        exc = slave->handlers.write_coils(address, 1u, bits, slave->context);
    }
    else
    {
        if(slave->handlers.write_holding == NULL)
        {
            if(broadcast)
            {
                return MOS_MODBUS_OK;
            }
            return slave_exception(slave, req[0], req[1], 0x01u, rsp, rsp_cap,
                                   rsp_len);
        }
        if(!broadcast && !slave_rsp_fits(6u, rsp_cap))
        {
            *rsp_len = 0u;
            return MOS_MODBUS_ERR_SPACE;
        }
        exc = slave->handlers.write_holding(address, 1u, &value, slave->context);
    }
    if(broadcast)
    {
        return MOS_MODBUS_OK;
    }
    if(exc != 0u)
    {
        return slave_exception(slave, req[0], req[1], normalize_exception(exc),
                               rsp, rsp_cap, rsp_len);
    }
    memcpy(rsp, req, 6u);
    return slave_finish(rsp, 6u, rsp_cap, rsp_len);
}

static int handle_write_multiple(mos_modbus_slave_t *slave, const uint8_t *req,
                                 uint16_t req_len, uint8_t *rsp,
                                 uint16_t rsp_cap, uint16_t *rsp_len,
                                 bool coils, bool broadcast)
{
    uint16_t start = get_be16(&req[2]);
    uint16_t count = get_be16(&req[4]);
    uint8_t byte_count = req[6];
    uint16_t expected_bytes;
    uint8_t *bits = slave->workspace.bits;
    uint16_t *registers = slave->workspace.regs;
    uint16_t i;
    uint8_t exc;

    if((count == 0u) || (count > (coils ? 1968u : 123u)))
    {
        if(broadcast)
        {
            return MOS_MODBUS_OK;
        }
        return slave_exception(slave, req[0], req[1], 0x03u, rsp, rsp_cap,
                               rsp_len);
    }
    if(((uint32_t)start + (uint32_t)count) > 0x10000u)
    {
        if(broadcast)
        {
            return MOS_MODBUS_OK;
        }
        return slave_exception(slave, req[0], req[1], 0x02u, rsp, rsp_cap,
                               rsp_len);
    }
    expected_bytes =
        coils ? (uint16_t)((count + 7u) / 8u) : (uint16_t)(count * 2u);
    if((byte_count != expected_bytes) ||
       (req_len != (uint16_t)(9u + expected_bytes)))
    {
        if(broadcast)
        {
            return MOS_MODBUS_OK;
        }
        return slave_exception(slave, req[0], req[1], 0x03u, rsp, rsp_cap,
                               rsp_len);
    }
    if(coils)
    {
        if(slave->handlers.write_coils == NULL)
        {
            if(broadcast)
            {
                return MOS_MODBUS_OK;
            }
            return slave_exception(slave, req[0], req[1], 0x01u, rsp, rsp_cap,
                                   rsp_len);
        }
        if(!broadcast && !slave_rsp_fits(6u, rsp_cap))
        {
            *rsp_len = 0u;
            return MOS_MODBUS_ERR_SPACE;
        }
        memcpy(bits, &req[7], expected_bytes);
        if((count & 7u) != 0u)
        {
            bits[expected_bytes - 1u] &=
                (uint8_t)((1u << (count & 7u)) - 1u);
        }
        exc = slave->handlers.write_coils(start, count, bits, slave->context);
    }
    else
    {
        if(slave->handlers.write_holding == NULL)
        {
            if(broadcast)
            {
                return MOS_MODBUS_OK;
            }
            return slave_exception(slave, req[0], req[1], 0x01u, rsp, rsp_cap,
                                   rsp_len);
        }
        if(!broadcast && !slave_rsp_fits(6u, rsp_cap))
        {
            *rsp_len = 0u;
            return MOS_MODBUS_ERR_SPACE;
        }
        for(i = 0u; i < count; i++)
        {
            registers[i] = get_be16(&req[7u + i * 2u]);
        }
        exc = slave->handlers.write_holding(start, count, registers,
                                            slave->context);
    }
    if(broadcast)
    {
        return MOS_MODBUS_OK;
    }
    if(exc != 0u)
    {
        return slave_exception(slave, req[0], req[1], normalize_exception(exc),
                               rsp, rsp_cap, rsp_len);
    }
    rsp[0] = req[0];
    rsp[1] = req[1];
    put_be16(&rsp[2], start);
    put_be16(&rsp[4], count);
    return slave_finish(rsp, 6u, rsp_cap, rsp_len);
}

int mos_modbus_slave_handle(mos_modbus_slave_t *slave, const uint8_t *req,
                            uint16_t req_len, uint8_t *rsp, uint16_t rsp_cap,
                            uint16_t *rsp_len)
{
    uint8_t function;
    bool broadcast;

    if(rsp_len != NULL)
    {
        *rsp_len = 0u;
    }
    if((slave == NULL) || (req == NULL) || (rsp == NULL) || (rsp_len == NULL) ||
       (rsp_cap < 5u))
    {
        return MOS_MODBUS_ERR_ARG;
    }

    slave->stats.rx_frames++;
    if(req_len < 4u)
    {
        return MOS_MODBUS_OK;
    }
    if(!mos_modbus_adu_check_crc(req, req_len))
    {
        slave->stats.crc_errors++;
        return MOS_MODBUS_OK;
    }
    if((req[0] != 0u) && (req[0] != slave->unit))
    {
        slave->stats.address_mismatch++;
        return MOS_MODBUS_OK;
    }
    broadcast = (req[0] == 0u);
    if(broadcast)
    {
        slave->stats.broadcasts++;
    }
    function = req[1];

    switch(function)
    {
        case MOS_MODBUS_FC_READ_COILS:
        case MOS_MODBUS_FC_READ_DISCRETE:
        case MOS_MODBUS_FC_READ_HOLDING:
        case MOS_MODBUS_FC_READ_INPUT:
            if(req_len != 8u)
            {
                if(broadcast)
                {
                    return MOS_MODBUS_OK;
                }
                return slave_exception(slave, req[0], function, 0x03u, rsp,
                                       rsp_cap, rsp_len);
            }
            if((function == MOS_MODBUS_FC_READ_COILS) ||
               (function == MOS_MODBUS_FC_READ_DISCRETE))
            {
                return handle_read_bits(
                    slave, req, rsp, rsp_cap, rsp_len,
                    function == MOS_MODBUS_FC_READ_DISCRETE, broadcast);
            }
            return handle_read_regs(slave, req, rsp, rsp_cap, rsp_len,
                                    function == MOS_MODBUS_FC_READ_INPUT,
                                    broadcast);

        case MOS_MODBUS_FC_WRITE_COIL:
        case MOS_MODBUS_FC_WRITE_REG:
            if(req_len != 8u)
            {
                if(broadcast)
                {
                    return MOS_MODBUS_OK;
                }
                return slave_exception(slave, req[0], function, 0x03u, rsp,
                                       rsp_cap, rsp_len);
            }
            return handle_write_single(slave, req, rsp, rsp_cap, rsp_len,
                                       function == MOS_MODBUS_FC_WRITE_COIL,
                                       broadcast);

        case MOS_MODBUS_FC_WRITE_COILS:
        case MOS_MODBUS_FC_WRITE_REGS:
            if(req_len < 9u)
            {
                if(broadcast)
                {
                    return MOS_MODBUS_OK;
                }
                return slave_exception(slave, req[0], function, 0x03u, rsp,
                                       rsp_cap, rsp_len);
            }
            return handle_write_multiple(
                slave, req, req_len, rsp, rsp_cap, rsp_len,
                function == MOS_MODBUS_FC_WRITE_COILS, broadcast);

        default:
            if(broadcast)
            {
                return MOS_MODBUS_OK;
            }
            return slave_exception(slave, req[0], function, 0x01u, rsp, rsp_cap,
                                   rsp_len);
    }
}

#else

typedef int mos_modbus_unused_t;

#endif /* MOS_COMMON_ENABLE_MODBUS */
