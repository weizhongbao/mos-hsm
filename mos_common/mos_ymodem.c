/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * YMODEM 收/发会话：传输层只有"读一字节（带超时）/写一段"两个原语，
 * 文件侧是偏移式回调——模块本身不碰 uart/flash/RTOS，可在 app 线程、
 * bootloader 或裸机循环中复用。状态在 mos_ymodem_t 实例里，单线程持有。
 *
 * 时序约定（与常见终端实现兼容）：
 *   - 块内字节间隔预算 1s，块间握手预算 5s，会话级重试 10 次；
 *   - CRC 错 → NAK；对端重发同块号是正常路径，重 ACK 不写盘；
 *   - CAN 收到一次即中止（协议说两次，但多数实现对一次也停）。
 */
#include "mos_ymodem.h"

#include <string.h>

#include "mos_crc.h"

#if MOS_COMMON_ENABLE_YMODEM


#define YM_SOH          0x01u    /* 128B 数据块 */
#define YM_STX          0x02u    /* 1024B 数据块 */
#define YM_EOT          0x04u
#define YM_ACK          0x06u
#define YM_NAK          0x15u
#define YM_CAN          0x18u
#define YM_C            'C'

#define YM_TIMEOUT_BLOCK_MS    5000u   /* 等块头/握手上限 */
#define YM_TIMEOUT_BYTE_MS     1000u   /* 块内字节间隔上限 */
#define YM_DRAIN_MS            30u     /* 排空残留：安静窗口 */
#define YM_DRAIN_MAX_BYTES     256u    /* 单次排空上限，防持续噪声活锁 */
#define YM_NOISE_MAX_BYTES     1029u   /* 单次等头/等应答可丢弃噪声上限 */

/*
 * 排空残留控制字节。数据块 ACK/'C' 滞后于本端进入下一阶段时会
 * 被误读成下一阶段的应答（实测：末块 ACK 被当成 EOT 应答，接收
 * 端等第二个 EOT 时却收到块 0，双方互刷 NAK/重发形成活锁）。
 * 在关键握手（EOT）前静默读空输入。
 */
static bool ym_drain(const mos_ymodem_io_t *io)
{
    uint8_t byte;
    uint16_t discarded;

    for (discarded = 0u; discarded < YM_DRAIN_MAX_BYTES; ++discarded) {
        if (io->recv_byte(io->user, &byte, YM_DRAIN_MS) != 0) {
            return true;
        }
    }
    return false;
}

/* 组一个包：SOH/STX + 块号 + 反码 + 数据 + CRC16 高字节在前。 */
static size_t ym_build_packet(uint8_t *out, uint8_t header, uint8_t block,
                              const uint8_t *data, size_t data_len,
                              size_t capacity)
{
    size_t padded = (header == YM_STX) ? 1024u : 128u;
    size_t total = padded + 5u;
    uint16_t crc;

    if (capacity < total) {
        return 0u;
    }
    memset(&out[3], 0x1Au, padded);              /* 不足补 CPMEOF */
    if (data != NULL && data_len != 0u) {
        memcpy(&out[3], data,
               (data_len < padded) ? data_len : padded);
    }
    out[0] = header;
    out[1] = block;
    out[2] = (uint8_t)~block;
    crc = mos_crc16_xmodem(&out[3], padded);
    out[3u + padded] = (uint8_t)(crc >> 8u);
    out[4u + padded] = (uint8_t)(crc & 0xFFu);
    return total;
}

/*
 * 原位组包：发送路径的数据已由 read 回调直接落在 out[3..]，
 * 此处只补头/补尾/算 CRC——避免 1KB 中转拷贝，也绕开重叠 memcpy。
 * data_len 为有效字节数，不足包长部分补 0x1A。
 */
static size_t ym_seal_packet(uint8_t *out, uint8_t header, uint8_t block,
                             size_t data_len, size_t capacity)
{
    size_t padded = (header == YM_STX) ? 1024u : 128u;
    size_t total = padded + 5u;
    uint16_t crc;

    if (capacity < total || data_len > padded) {
        return 0u;
    }
    if (data_len < padded) {
        memset(&out[3 + data_len], 0x1Au, padded - data_len);
    }
    out[0] = header;
    out[1] = block;
    out[2] = (uint8_t)~block;
    crc = mos_crc16_xmodem(&out[3], padded);
    out[3u + padded] = (uint8_t)(crc >> 8u);
    out[4u + padded] = (uint8_t)(crc & 0xFFu);
    return total;
}

/* 读一个块头（SOH/STX/EOT/CAN），垃圾字节直接跳过。 */
static int ym_read_header(mos_ymodem_t *ym, const mos_ymodem_io_t *io,
                                   uint8_t *header, uint32_t timeout_ms)
{
    int st;
    uint8_t byte;

    uint16_t discarded = 0u;

    (void)ym;
    for (;;) {
        st = io->recv_byte(io->user, &byte, timeout_ms);
        if (st != 0) {
            return st;
        }
        if (byte == YM_SOH || byte == YM_STX || byte == YM_EOT ||
            byte == YM_CAN) {
            *header = byte;
            return 0;
        }
        /* 行噪声、上一次会话残帧：有界忽略，超限按超时处理。 */
        if (++discarded >= YM_NOISE_MAX_BYTES) {
            return MOS_YMODEM_ERR_TIMEOUT;
        }
    }
}

/* 读完整数据包（头已消费），校验块号互补与 CRC。 */
static int ym_read_block(mos_ymodem_t *ym, const mos_ymodem_io_t *io,
                                  uint8_t header, uint8_t *block,
                                  uint8_t *data, uint16_t *data_len)
{
    size_t payload = (header == YM_STX) ? 1024u : 128u;
    uint8_t seq;
    uint8_t seq_inv;
    uint8_t crc_hi;
    uint8_t crc_lo;
    uint16_t crc;
    size_t i;
    int st;

    st = io->recv_byte(io->user, &seq, YM_TIMEOUT_BYTE_MS);
    if (st != 0) {
        return st;
    }
    st = io->recv_byte(io->user, &seq_inv, YM_TIMEOUT_BYTE_MS);
    if (st != 0) {
        return st;
    }
    if ((uint8_t)(seq ^ seq_inv) != 0xFFu) {
        ++ym->errors;
        (void)ym_drain(io);
        return MOS_YMODEM_ERR_CRC;
    }
    for (i = 0u; i < payload; ++i) {
        st = io->recv_byte(io->user, &data[i], YM_TIMEOUT_BYTE_MS);
        if (st != 0) {
            return st;
        }
    }
    st = io->recv_byte(io->user, &crc_hi, YM_TIMEOUT_BYTE_MS);
    if (st != 0) {
        return st;
    }
    st = io->recv_byte(io->user, &crc_lo, YM_TIMEOUT_BYTE_MS);
    if (st != 0) {
        return st;
    }
    crc = mos_crc16_xmodem(data, payload);
    if (((uint8_t)(crc >> 8u) != crc_hi) ||
        ((uint8_t)(crc & 0xFFu) != crc_lo)) {
        ++ym->errors;
        return MOS_YMODEM_ERR_CRC;
    }
    *block = seq;
    *data_len = (uint16_t)payload;
    return 0;
}

static int ym_send_byte(const mos_ymodem_io_t *io, uint8_t byte)
{
    return io->send_bytes(io->user, &byte, 1u);
}

void mos_ymodem_abort(mos_ymodem_t *ym, const mos_ymodem_io_t *io)
{
    if ((io != NULL) && (io->send_bytes != NULL)) {
        (void)ym_send_byte(io, YM_CAN);
        (void)ym_send_byte(io, YM_CAN);
    }
    if (ym != NULL) {
        ym->in_progress = false;
    }
}

typedef enum
{
    YM_FILE_HEADER_OK = 0,
    YM_FILE_HEADER_END,
    YM_FILE_HEADER_PROTO
} ym_file_header_result_t;

static ym_file_header_result_t ym_parse_file_header(mos_ymodem_t *ym,
                                                     const uint8_t *data,
                                                     uint16_t data_len)
{
    size_t name_len = 0u;
    size_t size_pos;
    size_t copy_len;
    uint32_t size = 0u;
    bool have_digit = false;

    while((name_len < data_len) && (data[name_len] != 0u))
    {
        ++name_len;
    }
    if(name_len == data_len)
    {
        return YM_FILE_HEADER_PROTO;
    }
    if(name_len == 0u)
    {
        ym->filename[0] = '\0';
        ym->file_size = 0u;
        return YM_FILE_HEADER_END;
    }

    size_pos = name_len + 1u;
    if(size_pos >= data_len)
    {
        return YM_FILE_HEADER_PROTO;
    }
    while(size_pos < data_len)
    {
        uint8_t byte = data[size_pos];
        uint32_t digit;

        if((byte < '0') || (byte > '9'))
        {
            break;
        }
        have_digit = true;
        digit = (uint32_t)(byte - '0');
        if(size > (UINT32_MAX - digit) / 10u)
        {
            return YM_FILE_HEADER_PROTO;
        }
        size = size * 10u + digit;
        ++size_pos;
    }
    if(!have_digit)
    {
        return YM_FILE_HEADER_PROTO;
    }

    copy_len = (name_len < (MOS_YMODEM_MAX_FILENAME - 1u)) ?
               name_len : (MOS_YMODEM_MAX_FILENAME - 1u);
    memcpy(ym->filename, data, copy_len);
    ym->filename[copy_len] = '\0';
    ym->file_size = size;
    return YM_FILE_HEADER_OK;
}

/* 收一个文件的数据块序列直到 EOT 双发完成。 */
static int ym_receive_file(mos_ymodem_t *ym, const mos_ymodem_io_t *io)
{
    uint8_t expected = 1u;
    uint8_t header;
    uint8_t block;
    uint16_t data_len;
    uint32_t retries = 0u;
    uint32_t offset = 0u;
    int st;
    bool first_eot = false;
    bool got_data = false;

    for (;;) {
        st = ym_read_header(ym, io, &header, YM_TIMEOUT_BLOCK_MS);
        if (st != 0) {
            if (++retries >= MOS_YMODEM_MAX_RETRIES) {
                return MOS_YMODEM_ERR_TIMEOUT;
            }
            st = ym_send_byte(io, (got_data || first_eot) ? YM_NAK : YM_C);
            if (st != 0) {
                return st;
            }
            continue;
        }
        if (header == YM_CAN) {
            return MOS_YMODEM_ERR_ABORT;
        }
        if (header == YM_EOT) {
            if (offset != ym->file_size) {
                return MOS_YMODEM_ERR_PROTO;
            }
            if (!first_eot) {
                first_eot = true;
                st = ym_send_byte(io, YM_NAK);
                if (st != 0) {
                    return st;
                }
                continue;
            }
            /* 先落盘/校验 file_end，确认成功后再发第二次 EOT 的 ACK。 */
            if (io->file_end != NULL) {
                st = io->file_end(io->user, offset);
                if (st != 0) {
                    return st;
                }
            }
            st = ym_send_byte(io, YM_ACK);
            if (st != 0) {
                return st;
            }
            ym->received = offset;
            return 0;
        }
        if (header != YM_SOH && header != YM_STX) {
            if (++retries >= MOS_YMODEM_MAX_RETRIES) {
                return MOS_YMODEM_ERR_TIMEOUT;
            }
            continue;
        }
        st = ym_read_block(ym, io, header, &block,
                           &ym->packet[5], &data_len);
        if (st != 0) {
            if (++retries >= MOS_YMODEM_MAX_RETRIES) {
                return MOS_YMODEM_ERR_CRC;
            }
            st = ym_send_byte(io, YM_NAK);
            if (st != 0) {
                return st;
            }
            continue;
        }
        if (block == (uint8_t)(expected - 1u)) {
            if (first_eot) {
                return MOS_YMODEM_ERR_PROTO;
            }
            /* 重发块：对端没收到上个 ACK——只回 ACK 不重复写盘；重发块 0 补发 'C'。 */
            if (++retries >= MOS_YMODEM_MAX_RETRIES) {
                return MOS_YMODEM_ERR_TIMEOUT;
            }
            st = ym_send_byte(io, YM_ACK);
            if (st != 0) {
                return st;
            }
            if (!got_data) {
                st = ym_send_byte(io, YM_C);
                if (st != 0) {
                    return st;
                }
            }
            continue;
        }
        if (block != expected) {
            if (++retries >= MOS_YMODEM_MAX_RETRIES) {
                return MOS_YMODEM_ERR_TIMEOUT;
            }
            st = ym_send_byte(io, YM_NAK);
            if (st != 0) {
                return st;
            }
            continue;
        }
        if (first_eot || (offset >= ym->file_size)) {
            return MOS_YMODEM_ERR_PROTO;
        }
        {
            /* 末块可能超出文件声明尺寸，按 file_size 截尾。 */
            size_t take = data_len;
            if ((uint32_t)take > ym->file_size - offset) {
                take = (size_t)(ym->file_size - offset);
            }
            if (io->file_write != NULL && take != 0u) {
                st = io->file_write(io->user, offset, &ym->packet[5],
                                    take);
                if (st != 0) {
                    return st;
                }
            }
            offset += (uint32_t)take;
        }
        got_data = true;
        expected = (uint8_t)(expected + 1u);
        retries = 0u;
        st = ym_send_byte(io, YM_ACK);
        if (st != 0) {
            return st;
        }
    }
}

int mos_ymodem_receive(mos_ymodem_t *ym, const mos_ymodem_io_t *io)
{
    uint8_t header;
    uint8_t block;
    uint16_t data_len;
    uint32_t c_retries = 0u;
    bool file_open = false;
    int st;

    if (ym == NULL) {
        return MOS_YMODEM_ERR_ARG;
    }
    if (io == NULL || io->recv_byte == NULL || io->send_bytes == NULL) {
        st = MOS_YMODEM_ERR_ARG;
        goto fail;
    }
    memset(ym, 0, sizeof(*ym));
    ym->in_progress = true;

    for (;;) {
        /* 每轮文件都以 'C' 握手开块 0；超时按次重发，耗尽即弃。 */
        st = ym_send_byte(io, YM_C);
        if (st != 0) {
            goto fail;
        }
        st = ym_read_header(ym, io, &header, YM_TIMEOUT_BLOCK_MS);
        if (st != 0) {
            if (++c_retries >= MOS_YMODEM_MAX_RETRIES) {
                st = MOS_YMODEM_ERR_TIMEOUT;
                goto fail;
            }
            continue;
        }
        if (header == YM_CAN) {
            st = MOS_YMODEM_ERR_ABORT;
            goto fail;
        }
        if (header != YM_SOH && header != YM_STX) {
            if (++c_retries >= MOS_YMODEM_MAX_RETRIES) {
                st = MOS_YMODEM_ERR_TIMEOUT;
                goto fail;
            }
            continue;
        }
        st = ym_read_block(ym, io, header, &block,
                           &ym->packet[5], &data_len);
        if (st != 0) {
            if (++c_retries >= MOS_YMODEM_MAX_RETRIES) {
                st = MOS_YMODEM_ERR_TIMEOUT;
                goto fail;
            }
            st = ym_send_byte(io, YM_NAK);
            if (st != 0) {
                goto fail;
            }
            continue;
        }
        if (block != 0u) {
            if (++c_retries >= MOS_YMODEM_MAX_RETRIES) {
                st = MOS_YMODEM_ERR_TIMEOUT;
                goto fail;
            }
            st = ym_send_byte(io, YM_NAK);
            if (st != 0) {
                goto fail;
            }
            continue;
        }
        {
            ym_file_header_result_t result =
                ym_parse_file_header(ym, &ym->packet[5], data_len);

            if (result == YM_FILE_HEADER_PROTO) {
                st = MOS_YMODEM_ERR_PROTO;
                goto fail;
            }
            if (result == YM_FILE_HEADER_END) {
                /* 空文件名 = 批传结束：ACK 后退出。 */
                st = ym_send_byte(io, YM_ACK);
                if (st != 0) {
                    goto fail;
                }
                ym->in_progress = false;
                return MOS_YMODEM_OK;
            }
        }
        st = ym_send_byte(io, YM_ACK);
        if (st != 0) {
            goto fail;
        }

        if (io->file_begin != NULL) {
            st = io->file_begin(io->user, ym->filename, ym->file_size);
            if (st != 0) {
                goto fail;
            }
            file_open = true;
        }
        st = ym_send_byte(io, YM_C);
        if (st != 0) {
            goto fail;
        }
        st = ym_receive_file(ym, io);
        if (st != 0) {
            goto fail;
        }
        file_open = false;
        c_retries = 0u;                          /* 下一文件重新计 */
    }

fail:
    if (file_open && (io != NULL) && (io->file_abort != NULL)) {
        io->file_abort(io->user);
        file_open = false;
    }
    if((io != NULL) && (io->send_bytes != NULL))
    {
        mos_ymodem_abort(ym, io);
    }
    else
    {
        ym->in_progress = false;
    }
    return st;
}

/* 由调用方决定是否把 'C' 作为当前块的重发应答。 */
static int ym_send_and_wait(mos_ymodem_t *ym, const mos_ymodem_io_t *io,
                                     size_t packet_len, bool accept_c,
                                     uint8_t *answer)
{
    uint8_t byte;
    uint32_t retries = 0u;
    int st;

    for (;;) {
        st = io->send_bytes(io->user, ym->packet, packet_len);
        if (st != 0) {
            return st;
        }
        {
            uint16_t discarded = 0u;
            for (;;) {
                st = io->recv_byte(io->user, &byte, YM_TIMEOUT_BLOCK_MS);
                if (st != 0) {
                    break;
                }
                if (byte == YM_ACK || byte == YM_NAK || byte == YM_CAN ||
                    (accept_c && (byte == YM_C))) {
                    *answer = byte;
                    return 0;
                }
                if (++discarded >= YM_NOISE_MAX_BYTES) {
                    break;
                }
            }
        }
        if (++retries >= MOS_YMODEM_MAX_RETRIES) {
            return MOS_YMODEM_ERR_TIMEOUT;
        }
        /* 超时静默重发——有的实现对握手字节抖动不敏感。 */
    }
}

/* 等对端的 'C'（CRC 模式请求）；兼容偶发 NAK/垃圾字节。 */
static int ym_wait_c(mos_ymodem_t *ym, const mos_ymodem_io_t *io)
{
    uint8_t byte;
    uint32_t retries = 0u;
    uint16_t discarded = 0u;

    (void)ym;
    for (;;) {
        int st = io->recv_byte(io->user, &byte,
                                        YM_TIMEOUT_BLOCK_MS);
        if (st != 0) {
            if (++retries >= MOS_YMODEM_MAX_RETRIES) {
                return MOS_YMODEM_ERR_TIMEOUT;
            }
            continue;
        }
        if (byte == YM_CAN) {
            return MOS_YMODEM_ERR_ABORT;
        }
        if (byte == YM_C) {
            return 0;
        }
        if (++discarded >= YM_NOISE_MAX_BYTES) {
            discarded = 0u;
            if (++retries >= MOS_YMODEM_MAX_RETRIES) {
                return MOS_YMODEM_ERR_TIMEOUT;
            }
        }
    }
}

int mos_ymodem_send(mos_ymodem_t *ym, const mos_ymodem_io_t *io,
                         const char *name, uint32_t size,
                         mos_ymodem_read_t read)
{
    uint8_t header_field[128];
    uint8_t answer;
    uint8_t block = 1u;
    uint32_t offset = 0u;
    uint32_t retries;
    size_t packet_len;
    int st;

    if (ym == NULL) {
        return MOS_YMODEM_ERR_ARG;
    }
    if (io == NULL || io->recv_byte == NULL || io->send_bytes == NULL ||
        name == NULL || name[0] == '\0' || (size != 0u && read == NULL)) {
        st = MOS_YMODEM_ERR_ARG;
        goto fail;
    }
    memset(ym, 0, sizeof(*ym));
    ym->in_progress = true;
    ym->file_size = size;
    strncpy(ym->filename, name, MOS_YMODEM_MAX_FILENAME - 1u);

    /* ---- 块 0：文件名 + ASCII 尺寸 ---- */
    memset(header_field, 0, sizeof(header_field));
    strncpy((char *)header_field, name, sizeof(header_field) - 12u);
    {
        /* 手工十进制化避免拉 stdio。 */
        char digits[12];
        size_t pos = sizeof(digits);
        uint32_t v = size;

        do {
            digits[--pos] = (char)('0' + (v % 10u));
            v /= 10u;
        } while (v != 0u);
        memcpy(&header_field[strlen((char *)header_field) + 1u],
               &digits[pos], sizeof(digits) - pos);
    }

    st = ym_wait_c(ym, io);
    if (st != 0) {
        goto fail;
    }
    packet_len = ym_build_packet(ym->packet, YM_SOH, 0u,
                                 header_field, sizeof(header_field),
                                 sizeof(ym->packet));
    if (packet_len == 0u) {
        st = MOS_YMODEM_ERR_ARG;
        goto fail;
    }

    retries = 0u;
    for (;;) {
        st = ym_send_and_wait(ym, io, packet_len, true, &answer);
        if (st != 0) {
            goto fail;
        }
        if (answer == YM_CAN) {
            st = MOS_YMODEM_ERR_ABORT;
            goto fail;
        }
        if (answer == YM_ACK) {
            break;
        }
        if (++retries >= MOS_YMODEM_MAX_RETRIES) {
            st = MOS_YMODEM_ERR_TIMEOUT;
            goto fail;
        }
    }

    st = ym_wait_c(ym, io);
    if (st != 0) {
        goto fail;
    }

    /* ---- 数据块 ---- */
    while (offset < size) {
        size_t chunk = size - offset;
        if (chunk > MOS_YMODEM_PACKET_DATA_SIZE) {
            chunk = MOS_YMODEM_PACKET_DATA_SIZE;
        }
        /* 数据直接读进 out[3..]（包内载荷位），组包只补头尾。 */
        st = read(io->user, offset, &ym->packet[3], chunk);
        if (st != 0) {
            goto fail;
        }
        packet_len = ym_seal_packet(ym->packet,
                                    (chunk > 128u) ? YM_STX : YM_SOH,
                                    block, chunk, sizeof(ym->packet));
        retries = 0u;
        for (;;) {
            st = ym_send_and_wait(ym, io, packet_len, false, &answer);
            if (st != 0) {
                goto fail;
            }
            if (answer == YM_CAN) {
                st = MOS_YMODEM_ERR_ABORT;
                goto fail;
            }
            if (answer == YM_ACK) {
                break;
            }
            if (++retries >= MOS_YMODEM_MAX_RETRIES) {
                st = MOS_YMODEM_ERR_TIMEOUT;
                goto fail;
            }
        }
        offset += (uint32_t)chunk;
        ++block;
    }

    /* ---- EOT 双发 + 空块 0 收尾 ----
     * 先排空残留 ACK/'C'，再按 NAK→重发→ACK 节奏握手；重试有上限，
     * 对端消失或线路持续噪声时不能无限刷 EOT。 */
    if (!ym_drain(io)) {
        st = MOS_YMODEM_ERR_TIMEOUT;
        goto fail;
    }
    {
        uint32_t eot_retries = 0u;

        for (;;) {
            st = ym_send_byte(io, YM_EOT);
            if (st != 0) {
                goto fail;
            }
            st = io->recv_byte(io->user, &answer, YM_TIMEOUT_BLOCK_MS);
            if (st != 0) {
                if (++eot_retries >= MOS_YMODEM_MAX_RETRIES) {
                    st = MOS_YMODEM_ERR_TIMEOUT;
                    goto fail;
                }
                continue;
            }
            if (answer == YM_CAN) {
                st = MOS_YMODEM_ERR_ABORT;
                goto fail;
            }
            if (answer == YM_ACK) {
                break;
            }
            if (++eot_retries >= MOS_YMODEM_MAX_RETRIES) {
                st = MOS_YMODEM_ERR_TIMEOUT;
                goto fail;
            }
        }
    }

    memset(header_field, 0, sizeof(header_field));
    packet_len = ym_build_packet(ym->packet, YM_SOH, 0u,
                                 header_field, sizeof(header_field),
                                 sizeof(ym->packet));
    if (packet_len == 0u) {
        st = MOS_YMODEM_ERR_ARG;
        goto fail;
    }
    retries = 0u;
    for (;;) {
        st = ym_send_and_wait(ym, io, packet_len, true, &answer);
        if (st != 0) {
            goto fail;
        }
        if (answer == YM_ACK) {
            break;
        }
        if (answer == YM_CAN) {
            st = MOS_YMODEM_ERR_ABORT;
            goto fail;
        }
        if (++retries >= MOS_YMODEM_MAX_RETRIES) {
            st = MOS_YMODEM_ERR_TIMEOUT;
            goto fail;
        }
    }

    ym->received = size;
    ym->in_progress = false;
    return MOS_YMODEM_OK;

fail:
    if((io != NULL) && (io->send_bytes != NULL))
    {
        mos_ymodem_abort(ym, io);
    }
    else
    {
        ym->in_progress = false;
    }
    return st;
}

#else
typedef int mos_ymodem_unused_t;
#endif /* MOS_COMMON_ENABLE_YMODEM */
