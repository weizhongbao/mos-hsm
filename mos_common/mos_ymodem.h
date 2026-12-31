/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_YMODEM_H
#define MOS_YMODEM_H

/*
 * ============================================================
 * MOS Common — YMODEM 文件收发（回调式 I/O，无 RTOS）
 * ============================================================
 *
 * 支持 SOH(128B)/STX(1024B) 数据包与 CRC16-XMODEM 校验。
 * 依赖 mos_crc16_xmodem。返回 0 成功，负数为错误码。
 *
 * 本 API 同步阻塞：每次等待最长 5 秒，连续失败 10 次后返回；正常收发
 * 会阻塞到传输完成。仅从独立任务或已停止的升级模式调用；调用期间 AO
 * 事件不会派发，调用方必须自行喂狗（例如在 recv_byte 回调中）。
 * ============================================================
 */

#include "mos_common_conf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOS_YMODEM_PACKET_DATA_SIZE 1024u
#define MOS_YMODEM_MAX_FILENAME     64u
#define MOS_YMODEM_MAX_RETRIES      10u

enum
{
    MOS_YMODEM_OK = 0,
    MOS_YMODEM_ERR_ARG = -1,
    MOS_YMODEM_ERR_TIMEOUT = -2,
    MOS_YMODEM_ERR_CRC = -3,
    MOS_YMODEM_ERR_ABORT = -4,
    MOS_YMODEM_ERR_IO = -5,
    MOS_YMODEM_ERR_PROTO = -6
};

typedef struct
{
    void *user;
    int (*recv_byte)(void *user, uint8_t *byte, uint32_t timeout_ms);
    int (*send_bytes)(void *user, const uint8_t *data, size_t length);
    int (*file_begin)(void *user, const char *name, uint32_t size);
    int (*file_write)(void *user, uint32_t offset, const uint8_t *data,
                      size_t length);
    int (*file_end)(void *user, uint32_t total_size);
    void (*file_abort)(void *user);
} mos_ymodem_io_t;

typedef int (*mos_ymodem_read_t)(void *user, uint32_t offset, uint8_t *data,
                                 size_t length);

typedef struct
{
    uint8_t  packet[MOS_YMODEM_PACKET_DATA_SIZE + 5u];
    char     filename[MOS_YMODEM_MAX_FILENAME];
    uint32_t file_size;
    uint32_t received;
    uint32_t errors;
    bool     in_progress;
} mos_ymodem_t;

#if MOS_COMMON_ENABLE_YMODEM

int mos_ymodem_receive(mos_ymodem_t *ym, const mos_ymodem_io_t *io);
int mos_ymodem_send(mos_ymodem_t *ym, const mos_ymodem_io_t *io,
                    const char *name, uint32_t size, mos_ymodem_read_t read);
void mos_ymodem_abort(mos_ymodem_t *ym, const mos_ymodem_io_t *io);

#endif /* MOS_COMMON_ENABLE_YMODEM */

#ifdef __cplusplus
}
#endif

#endif /* MOS_YMODEM_H */
