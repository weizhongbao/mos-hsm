/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_modbus.h"

#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do                                                                         \
    {                                                                          \
        if(!(cond))                                                            \
        {                                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            return 1;                                                          \
        }                                                                      \
    } while(0)

typedef struct
{
    uint8_t  coils[32];
    uint8_t  discrete[32];
    uint16_t holding[32];
    uint16_t input[32];
} map_t;

static uint8_t bit_get(const uint8_t *pack, uint16_t index)
{
    return (uint8_t)((pack[index / 8u] >> (index % 8u)) & 1u);
}

static void bit_set(uint8_t *pack, uint16_t index, uint8_t on)
{
    if(on != 0u)
    {
        pack[index / 8u] |= (uint8_t)(1u << (index % 8u));
    }
    else
    {
        pack[index / 8u] &= (uint8_t)~(1u << (index % 8u));
    }
}

static uint8_t cb_read_coils(uint16_t start, uint16_t count, uint8_t *bits,
                             void *ctx)
{
    map_t *m = (map_t *)ctx;
    uint16_t i;

    memset(bits, 0, (count + 7u) / 8u);
    for(i = 0u; i < count; i++)
    {
        if(bit_get(m->coils, (uint16_t)(start + i)) != 0u)
        {
            bits[i / 8u] |= (uint8_t)(1u << (i % 8u));
        }
    }
    return 0u;
}

static uint8_t cb_read_discrete(uint16_t start, uint16_t count, uint8_t *bits,
                                void *ctx)
{
    map_t *m = (map_t *)ctx;
    uint16_t i;

    memset(bits, 0, (count + 7u) / 8u);
    for(i = 0u; i < count; i++)
    {
        if(bit_get(m->discrete, (uint16_t)(start + i)) != 0u)
        {
            bits[i / 8u] |= (uint8_t)(1u << (i % 8u));
        }
    }
    return 0u;
}

static uint8_t cb_write_coils(uint16_t start, uint16_t count, const uint8_t *bits,
                              void *ctx)
{
    map_t *m = (map_t *)ctx;
    uint16_t i;

    for(i = 0u; i < count; i++)
    {
        bit_set(m->coils, (uint16_t)(start + i),
                (uint8_t)((bits[i / 8u] >> (i % 8u)) & 1u));
    }
    return 0u;
}

static uint8_t cb_read_holding(uint16_t start, uint16_t count, uint16_t *values,
                               void *ctx)
{
    map_t *m = (map_t *)ctx;
    uint16_t i;

    for(i = 0u; i < count; i++)
    {
        values[i] = m->holding[start + i];
    }
    return 0u;
}

static uint8_t cb_read_input(uint16_t start, uint16_t count, uint16_t *values,
                             void *ctx)
{
    map_t *m = (map_t *)ctx;
    uint16_t i;

    for(i = 0u; i < count; i++)
    {
        values[i] = m->input[start + i];
    }
    return 0u;
}

static uint8_t cb_write_holding(uint16_t start, uint16_t count,
                                const uint16_t *values, void *ctx)
{
    map_t *m = (map_t *)ctx;
    uint16_t i;

    for(i = 0u; i < count; i++)
    {
        m->holding[start + i] = values[i];
    }
    return 0u;
}

int main(void)
{
    uint8_t adu[64];
    uint16_t len;
    uint16_t vals[4];
    uint8_t exc = 0u;
    uint16_t wr[2] = { 0x1234u, 0x5678u };
    uint8_t bits[4];

    len = mos_modbus_build_read_regs(adu, sizeof(adu), 1u,
                                     MOS_MODBUS_FC_READ_HOLDING, 0x10u, 2u);
    CHECK(len == 8u);
    CHECK(mos_modbus_adu_check_crc(adu, len));

    {
        uint8_t rsp[] = { 1u, 0x03u, 4u, 0x12u, 0x34u, 0x56u, 0x78u, 0u, 0u };
        uint16_t n = mos_modbus_adu_append_crc(rsp, 7u, sizeof(rsp));
        CHECK(n == 9u);
        CHECK(mos_modbus_parse_read_regs(rsp, n, 1u, 0x03u, vals, 4u, 2u,
                                         &exc) == MOS_MODBUS_OK);
        CHECK(vals[0] == 0x1234u && vals[1] == 0x5678u);
        CHECK(mos_modbus_parse_read_regs(rsp, n, 1u, 0x03u, vals, 4u, 4u,
                                         &exc) == MOS_MODBUS_ERR_FORMAT);
        CHECK(mos_modbus_parse_read_regs(rsp, n, 1u, 0x03u, vals, 1u, 2u,
                                         &exc) == MOS_MODBUS_ERR_SPACE);
    }

    len = mos_modbus_build_write_reg(adu, sizeof(adu), 1u, 5u, 0xABu);
    CHECK(len == 8u);
    len = mos_modbus_build_write_regs(adu, sizeof(adu), 1u, 5u, wr, 2u);
    CHECK(len == 13u);
    CHECK(mos_modbus_adu_check_crc(adu, len));

    len = mos_modbus_build_write_coil(adu, sizeof(adu), 1u, 3u, true);
    CHECK(len == 8u);
    CHECK(mos_modbus_parse_write_coil(adu, len, 1u, 3u, true, &exc) ==
          MOS_MODBUS_OK);
    bits[0] = 0x05u; /* coil0=1, coil2=1 */
    len = mos_modbus_build_write_coils(adu, sizeof(adu), 1u, 0u, bits, 3u);
    CHECK(len == 10u);
    CHECK(mos_modbus_parse_write_coils(adu, len, 1u, 0u, 3u, &exc) ==
          MOS_MODBUS_ERR_FORMAT); /* 写多响应不是请求本身 */

    {
        uint8_t echo[16];
        uint16_t n = mos_modbus_build_write_reg(echo, sizeof(echo), 1u, 5u,
                                                0xABu);
        CHECK(mos_modbus_parse_write_reg(echo, n, 1u, 5u, 0xABu, &exc) ==
              MOS_MODBUS_OK);
        {
            uint8_t body[16] = { 1u, 0x10u, 0u, 5u, 0u, 2u };
            n = mos_modbus_adu_append_crc(body, 6u, sizeof(body));
            CHECK(mos_modbus_parse_write_regs(body, n, 1u, 5u, 2u, &exc) ==
                  MOS_MODBUS_OK);
        }
        {
            uint8_t body[16] = { 1u, 0x0Fu, 0u, 0u, 0u, 3u };
            n = mos_modbus_adu_append_crc(body, 6u, sizeof(body));
            CHECK(mos_modbus_parse_write_coils(body, n, 1u, 0u, 3u, &exc) ==
                  MOS_MODBUS_OK);
        }
        /* 合法 5 字节异常 */
        {
            uint8_t body[16] = { 1u, 0x86u, 2u };
            n = mos_modbus_adu_append_crc(body, 3u, sizeof(body));
            CHECK(n == 5u);
            CHECK(mos_modbus_parse_write_reg(body, n, 1u, 5u, 0xABu, &exc) ==
                  MOS_MODBUS_ERR_EXCEPTION);
            CHECK(exc == 2u);
            body[1] = 0x90u;
            n = mos_modbus_adu_append_crc(body, 3u, sizeof(body));
            CHECK(mos_modbus_parse_write_regs(body, n, 1u, 5u, 2u, &exc) ==
                  MOS_MODBUS_ERR_EXCEPTION);
        }
        /* 超长异常帧须 FORMAT */
        {
            uint8_t body[16] = { 1u, 0x86u, 2u, 0u };
            n = mos_modbus_adu_append_crc(body, 4u, sizeof(body));
            CHECK(n == 6u);
            CHECK(mos_modbus_parse_write_reg(body, n, 1u, 5u, 0xABu, &exc) ==
                  MOS_MODBUS_ERR_FORMAT);
        }
        /* 异常码 0 非法 */
        {
            uint8_t body[16] = { 1u, 0x86u, 0u };
            n = mos_modbus_adu_append_crc(body, 3u, sizeof(body));
            CHECK(mos_modbus_parse_write_reg(body, n, 1u, 5u, 0xABu, &exc) ==
                  MOS_MODBUS_ERR_FORMAT);
            body[1] = 0x83u;
            n = mos_modbus_adu_append_crc(body, 3u, sizeof(body));
            CHECK(mos_modbus_parse_read_regs(body, n, 1u, 0x03u, vals, 4u, 2u,
                                             &exc) == MOS_MODBUS_ERR_FORMAT);
        }
    }

    /* 从站：主从互打 + 广播不回包 + 缺回调异常 01 */
    {
        map_t map;
        mos_modbus_slave_t slave;
        mos_modbus_slave_handlers_t h = {
            .read_coils = cb_read_coils,
            .read_discrete = cb_read_discrete,
            .write_coils = cb_write_coils,
            .read_holding = cb_read_holding,
            .read_input = cb_read_input,
            .write_holding = cb_write_holding};
        uint8_t req[64];
        uint8_t rsp[64];
        uint16_t rsp_len = 0u;
        uint8_t out_bits[4];

        memset(&map, 0, sizeof(map));
        map.holding[1] = 0xA55Au;
        map.input[0] = 0x1111u;
        bit_set(map.coils, 0u, 1u);
        bit_set(map.coils, 2u, 1u);
        bit_set(map.discrete, 1u, 1u);

        CHECK(mos_modbus_slave_init(&slave, 1u, &h, &map));

        len = mos_modbus_build_read_regs(req, sizeof(req), 1u,
                                         MOS_MODBUS_FC_READ_HOLDING, 1u, 1u);
        CHECK(mos_modbus_slave_handle(&slave, req, len, rsp, sizeof(rsp),
                                      &rsp_len) == MOS_MODBUS_OK);
        CHECK(rsp_len == 7u);
        CHECK(mos_modbus_parse_read_regs(rsp, rsp_len, 1u, 0x03u, vals, 4u,
                                         1u, &exc) == MOS_MODBUS_OK);
        CHECK(vals[0] == 0xA55Au);

        len = mos_modbus_build_read_bits(req, sizeof(req), 1u,
                                         MOS_MODBUS_FC_READ_COILS, 0u, 3u);
        CHECK(mos_modbus_slave_handle(&slave, req, len, rsp, sizeof(rsp),
                                      &rsp_len) == MOS_MODBUS_OK);
        CHECK(mos_modbus_parse_read_bits(rsp, rsp_len, 1u, 0x01u, out_bits,
                                         sizeof(out_bits), 3u,
                                         &exc) == MOS_MODBUS_OK);
        CHECK((out_bits[0] & 0x05u) == 0x05u);

        len = mos_modbus_build_write_coil(req, sizeof(req), 1u, 5u, true);
        CHECK(mos_modbus_slave_handle(&slave, req, len, rsp, sizeof(rsp),
                                      &rsp_len) == MOS_MODBUS_OK);
        CHECK(rsp_len == 8u);
        CHECK(bit_get(map.coils, 5u) == 1u);

        len = mos_modbus_build_write_regs(req, sizeof(req), 1u, 2u, wr, 2u);
        CHECK(mos_modbus_slave_handle(&slave, req, len, rsp, sizeof(rsp),
                                      &rsp_len) == MOS_MODBUS_OK);
        CHECK(map.holding[2] == 0x1234u && map.holding[3] == 0x5678u);

        /* 广播写：执行但不回包 */
        len = mos_modbus_build_write_coil(req, sizeof(req), 0u, 7u, true);
        CHECK(mos_modbus_slave_handle(&slave, req, len, rsp, sizeof(rsp),
                                      &rsp_len) == MOS_MODBUS_OK);
        CHECK(rsp_len == 0u);
        CHECK(bit_get(map.coils, 7u) == 1u);
        CHECK(slave.stats.broadcasts >= 1u);

        /* 站号不符：静默 */
        len = mos_modbus_build_read_regs(req, sizeof(req), 2u,
                                         MOS_MODBUS_FC_READ_HOLDING, 0u, 1u);
        CHECK(mos_modbus_slave_handle(&slave, req, len, rsp, sizeof(rsp),
                                      &rsp_len) == MOS_MODBUS_OK);
        CHECK(rsp_len == 0u);

        /* 缺回调 → 异常 01 */
        {
            mos_modbus_slave_handlers_t empty;
            mos_modbus_slave_t s2;
            memset(&empty, 0, sizeof(empty));
            CHECK(mos_modbus_slave_init(&s2, 1u, &empty, &map));
            len = mos_modbus_build_read_regs(req, sizeof(req), 1u,
                                             MOS_MODBUS_FC_READ_HOLDING, 0u,
                                             1u);
            CHECK(mos_modbus_slave_handle(&s2, req, len, rsp, sizeof(rsp),
                                          &rsp_len) == MOS_MODBUS_OK);
            CHECK(rsp_len == 5u);
            CHECK(rsp[1] == 0x83u && rsp[2] == 0x01u);
        }

        /* 响应缓冲过小：拒写且不调用写回调（写回显需 8 字节） */
        {
            uint16_t before = map.holding[4];
            uint8_t tiny[8];
            len = mos_modbus_build_write_reg(req, sizeof(req), 1u, 4u, 0x9999u);
            CHECK(mos_modbus_slave_handle(&slave, req, len, tiny, 7u, &rsp_len) ==
                  MOS_MODBUS_ERR_SPACE);
            CHECK(rsp_len == 0u);
            CHECK(map.holding[4] == before);
            memset(tiny, 0xA5u, sizeof(tiny));
            len = mos_modbus_build_read_regs(req, sizeof(req), 1u,
                                             MOS_MODBUS_FC_READ_HOLDING, 0u,
                                             4u); /* 正常响应 3+8+2=13 */
            CHECK(mos_modbus_slave_handle(&slave, req, len, tiny, 8u, &rsp_len) ==
                  MOS_MODBUS_ERR_SPACE);
            CHECK(rsp_len == 0u);
            CHECK(tiny[0] == 0xA5u);
        }
    }

    printf("PASS mos_modbus_selftest\n");
    return 0;
}
