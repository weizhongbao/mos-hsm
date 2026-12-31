/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_crc.h"

#if MOS_COMMON_ENABLE_CRC

/*
 * 逐字节异或。len==0 时返回 0；data==NULL 同样返回 0，避免空指针解引用。
 */
uint8_t mos_checksum_xor(const void *data, size_t len)
{
    const uint8_t *bytes = (const uint8_t *)data;
    uint8_t value = 0u;
    size_t i;

    if(bytes == NULL) { return 0u; }
    for(i = 0u; i < len; i++) { value ^= bytes[i]; }
    return value;
}

/*
 * 8 位回绕累加（自然溢出）。与 XOR 一样，空指针返回 0。
 */
uint8_t mos_checksum_sum8(const void *data, size_t len)
{
    const uint8_t *bytes = (const uint8_t *)data;
    uint8_t value = 0u;
    size_t i;

    if(bytes == NULL) { return 0u; }
    for(i = 0u; i < len; i++) { value = (uint8_t)(value + bytes[i]); }
    return value;
}

/*
 * CRC-8/SMBus：高位先移，多项式 0x07。crc 与数据字节异或后，最高位为 1
 * 则左移并异或 0x07。
 */
uint8_t mos_crc8_smbus_update(uint8_t crc, const void *data, size_t len)
{
    const uint8_t *bytes = (const uint8_t *)data;
    size_t i;
    uint8_t bit;

    if(bytes == NULL) { return crc; }
    for(i = 0u; i < len; i++)
    {
        crc ^= bytes[i];
        for(bit = 0u; bit < 8u; bit++)
        {
            crc = ((crc & 0x80u) != 0u) ?
                  (uint8_t)((crc << 1u) ^ 0x07u) : (uint8_t)(crc << 1u);
        }
    }
    return crc;
}

/* 一次性 CRC-8/SMBus：等价于从标准初值直接调用 update。 */
uint8_t mos_crc8_smbus(const void *data, size_t len)
{
    return mos_crc8_smbus_update(MOS_CRC8_SMBUS_INIT, data, len);
}

/*
 * CRC-16/Modbus：低位先移。crc 与数据字节异或后，最低位为 1 则右移并
 * 异或反射多项式 0xA001（对应正多项式 0x8005）。
 */
uint16_t mos_crc16_modbus_update(uint16_t crc, const void *data, size_t len)
{
    const uint8_t *bytes = (const uint8_t *)data;
    size_t i;
    uint8_t bit;

    if(bytes == NULL) { return crc; }
    for(i = 0u; i < len; i++)
    {
        crc ^= bytes[i];
        for(bit = 0u; bit < 8u; bit++)
        {
            crc = ((crc & 1u) != 0u) ?
                  (uint16_t)((crc >> 1u) ^ 0xA001u) : (uint16_t)(crc >> 1u);
        }
    }
    return crc;
}

/* 一次性 CRC-16/Modbus：等价于从标准初值直接调用 update。 */
uint16_t mos_crc16_modbus(const void *data, size_t len)
{
    return mos_crc16_modbus_update(MOS_CRC16_MODBUS_INIT, data, len);
}

/*
 * CRC-16/CCITT-FALSE：高位先移。数据字节先送入 crc 高 8 位，最高位为 1
 * 则左移并异或 0x1021。
 */
uint16_t mos_crc16_ccitt_false_update(uint16_t crc, const void *data, size_t len)
{
    const uint8_t *bytes = (const uint8_t *)data;
    size_t i;
    uint8_t bit;

    if(bytes == NULL) { return crc; }
    for(i = 0u; i < len; i++)
    {
        crc ^= (uint16_t)((uint16_t)bytes[i] << 8u);
        for(bit = 0u; bit < 8u; bit++)
        {
            crc = ((crc & 0x8000u) != 0u) ?
                  (uint16_t)((crc << 1u) ^ 0x1021u) : (uint16_t)(crc << 1u);
        }
    }
    return crc;
}

/* 一次性 CRC-16/CCITT-FALSE：等价于从标准初值直接调用 update。 */
uint16_t mos_crc16_ccitt_false(const void *data, size_t len)
{
    return mos_crc16_ccitt_false_update(MOS_CRC16_CCITT_FALSE_INIT, data, len);
}

/*
 * CRC-16/XMODEM：与 CCITT-FALSE 同移位/多项式，初值为 0。
 */
uint16_t mos_crc16_xmodem_update(uint16_t crc, const void *data, size_t len)
{
    return mos_crc16_ccitt_false_update(crc, data, len);
}

uint16_t mos_crc16_xmodem(const void *data, size_t len)
{
    return mos_crc16_xmodem_update(MOS_CRC16_XMODEM_INIT, data, len);
}

/*
 * CRC-32/IEEE 内部状态：低位先移，反射多项式 0xEDB88320。
 * 返回值仍是“未取反”的 state，分段累加时直接传入下一次 update。
 */
uint32_t mos_crc32_ieee_update(uint32_t state, const void *data, size_t len)
{
    const uint8_t *bytes = (const uint8_t *)data;
    size_t i;
    uint8_t bit;

    if(bytes == NULL) { return state; }
    for(i = 0u; i < len; i++)
    {
        state ^= bytes[i];
        for(bit = 0u; bit < 8u; bit++)
        {
            state = ((state & 1u) != 0u) ?
                    (state >> 1u) ^ UINT32_C(0xEDB88320) : state >> 1u;
        }
    }
    return state;
}

/* 一次性 CRC-32/IEEE：内部 state 从初值算完后经 FINAL 取反输出。 */
uint32_t mos_crc32_ieee(const void *data, size_t len)
{
    return MOS_CRC32_IEEE_FINAL(mos_crc32_ieee_update(MOS_CRC32_IEEE_INIT, data, len));
}

#endif /* MOS_COMMON_ENABLE_CRC */
