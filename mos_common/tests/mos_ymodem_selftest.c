/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_ymodem.h"
#include "mos_crc.h"

#include <stdio.h>
#include <string.h>

#define TEST_SOH 0x01u
#define TEST_EOT 0x04u
#define TEST_ACK 0x06u
#define TEST_NAK 0x15u
#define TEST_CAN 0x18u
#define TEST_C   0x43u

typedef struct
{
    uint8_t input[4096];
    size_t input_len;
    size_t input_pos;
    uint8_t output[4096];
    size_t output_len;
    uint8_t responses[128];
    size_t response_len;
    size_t response_pos;
    int response_mode;
    unsigned begin_calls;
    unsigned write_calls;
    unsigned end_calls;
    unsigned abort_calls;
    unsigned ack_count;
    unsigned nak_count;
    unsigned can_count;
    unsigned c_count;
    unsigned recv_calls;
    unsigned send_calls;
    unsigned fail_send_call;
    unsigned header_packets;
    unsigned data_packets;
    unsigned eot_count;
    size_t response_gate_pos;
    uint32_t begin_size;
    uint32_t end_size;
    int begin_result;
    int write_result;
    int end_result;
    int read_result;
    int fail_send_result;
} script_t;

#define CHECK(cond)                                                            \
    do                                                                         \
    {                                                                          \
        if(!(cond))                                                            \
        {                                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            return 1;                                                          \
        }                                                                      \
    } while(0)

static int script_recv(void *user, uint8_t *byte, uint32_t timeout_ms)
{
    script_t *script = (script_t *)user;

    (void)timeout_ms;
    ++script->recv_calls;
    if(script->response_mode)
    {
        if((script->response_gate_pos != 0u) &&
           (script->response_pos >= script->response_gate_pos) &&
           (script->eot_count == 0u))
        {
            return MOS_YMODEM_ERR_TIMEOUT;
        }
        if(script->response_pos >= script->response_len)
        {
            return MOS_YMODEM_ERR_TIMEOUT;
        }
        *byte = script->responses[script->response_pos++];
        return MOS_YMODEM_OK;
    }
    if(script->input_pos >= script->input_len)
    {
        return MOS_YMODEM_ERR_TIMEOUT;
    }
    *byte = script->input[script->input_pos++];
    return MOS_YMODEM_OK;
}

static int script_send(void *user, const uint8_t *data, size_t length)
{
    script_t *script = (script_t *)user;

    ++script->send_calls;
    if((script->fail_send_call != 0u) &&
       (script->send_calls == script->fail_send_call))
    {
        return script->fail_send_result;
    }
    if((length > sizeof(script->output) - script->output_len))
    {
        return MOS_YMODEM_ERR_IO;
    }
    memcpy(&script->output[script->output_len], data, length);
    script->output_len += length;
    if((length >= 5u) &&
       ((data[0] == TEST_SOH) || (data[0] == 0x02u)))
    {
        if(data[1] == 0u)
        {
            ++script->header_packets;
        }
        else
        {
            ++script->data_packets;
        }
    }
    if(length == 1u)
    {
        if(data[0] == TEST_ACK)
        {
            ++script->ack_count;
        }
        else if(data[0] == TEST_NAK)
        {
            ++script->nak_count;
        }
        else if(data[0] == TEST_CAN)
        {
            ++script->can_count;
        }
        else if(data[0] == TEST_EOT)
        {
            ++script->eot_count;
        }
        else if(data[0] == TEST_C)
        {
            ++script->c_count;
        }
    }
    else if((length == 2u) && (data[0] == TEST_CAN) &&
            (data[1] == TEST_CAN))
    {
        script->can_count += 2u;
    }
    return MOS_YMODEM_OK;
}

static int script_begin(void *user, const char *name, uint32_t size)
{
    script_t *script = (script_t *)user;

    (void)name;
    ++script->begin_calls;
    script->begin_size = size;
    return script->begin_result;
}

static int script_write(void *user, uint32_t offset, const uint8_t *data,
                        size_t length)
{
    script_t *script = (script_t *)user;

    (void)offset;
    (void)data;
    (void)length;
    ++script->write_calls;
    return script->write_result;
}

static int script_end(void *user, uint32_t total_size)
{
    script_t *script = (script_t *)user;

    ++script->end_calls;
    script->end_size = total_size;
    return script->end_result;
}

static int script_read(void *user, uint32_t offset, uint8_t *data,
                       size_t length)
{
    script_t *script = (script_t *)user;

    (void)offset;
    memset(data, 0x5Au, length);
    return script->read_result;
}

static void script_abort(void *user)
{
    script_t *script = (script_t *)user;

    ++script->abort_calls;
}

static void script_read_setup(script_t *script, mos_ymodem_io_t *io)
{
    io->user = script;
    io->recv_byte = script_recv;
    io->send_bytes = script_send;
    io->file_begin = script_begin;
    io->file_write = script_write;
    io->file_end = script_end;
    io->file_abort = script_abort;
}

static void script_response_setup(script_t *script, mos_ymodem_io_t *io,
                                  const uint8_t *responses, size_t count)
{
    memset(script, 0, sizeof(*script));
    script->response_mode = 1;
    memcpy(script->responses, responses, count);
    script->response_len = count;
    io->user = script;
    io->recv_byte = script_recv;
    io->send_bytes = script_send;
    io->file_begin = NULL;
    io->file_write = NULL;
    io->file_end = NULL;
    io->file_abort = NULL;
}

static void script_append_packet(script_t *script, uint8_t block,
                                 const uint8_t *data)
{
    uint8_t *packet = &script->input[script->input_len];
    uint16_t crc;

    packet[0] = TEST_SOH;
    packet[1] = block;
    packet[2] = (uint8_t)~block;
    memcpy(&packet[3], data, 128u);
    crc = mos_crc16_xmodem(&packet[3], 128u);
    packet[131] = (uint8_t)(crc >> 8);
    packet[132] = (uint8_t)crc;
    script->input_len += 133u;
}

static int receiver_initial_retry_case(unsigned mode)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t data[128] = {0};
    unsigned i;
    unsigned expected_recv_calls;
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    if(mode == 0u)
    {
        for(i = 0u; i < MOS_YMODEM_MAX_RETRIES; ++i)
        {
            script.input[script.input_len++] = TEST_EOT;
        }
        expected_recv_calls = MOS_YMODEM_MAX_RETRIES;
    }
    else
    {
        for(i = 0u; i < MOS_YMODEM_MAX_RETRIES; ++i)
        {
            script_append_packet(&script, (mode == 1u) ? 0u : 1u, data);
            if(mode == 1u)
            {
                script.input[script.input_len - 1u] ^= 1u;
            }
        }
        expected_recv_calls = MOS_YMODEM_MAX_RETRIES * 133u;
    }

    result = mos_ymodem_receive(&ym, &io);
    if((result != MOS_YMODEM_ERR_TIMEOUT) ||
       (script.recv_calls != expected_recv_calls) ||
       (script.c_count != MOS_YMODEM_MAX_RETRIES) ||
       (script.begin_calls != 0u) || (script.can_count != 2u) ||
       ym.in_progress)
    {
        printf("FAIL ymodem initial retry mode=%u rc=%d recv=%u C=%u begin=%u can=%u\n",
               mode, result, script.recv_calls, script.c_count,
               script.begin_calls, script.can_count);
        return 0;
    }
    return 1;
}

static int receiver_block0_abort_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    script.input[script.input_len++] = TEST_CAN;
    result = mos_ymodem_receive(&ym, &io);
    if((result != MOS_YMODEM_ERR_ABORT) || (script.recv_calls != 1u) ||
       (script.c_count != 1u) || (script.can_count != 2u) ||
       (script.begin_calls != 0u) || ym.in_progress)
    {
        printf("FAIL ymodem receiver block0 CAN rc=%d recv=%u C=%u can=%u begin=%u active=%u\n",
               result, script.recv_calls, script.c_count, script.can_count,
               script.begin_calls, ym.in_progress ? 1u : 0u);
        return 0;
    }
    return 1;
}

static int receiver_file_retry_case(int duplicate)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t header[128] = {0};
    uint8_t data[128] = {0};
    unsigned i;
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    memcpy(header, "f.bin", 5u);
    header[6] = '1';
    header[7] = '2';
    header[8] = '9';
    script_read_setup(&script, &io);
    script_append_packet(&script, 0u, header);
    if(duplicate)
    {
        script_append_packet(&script, 1u, data);
        for(i = 0u; i < MOS_YMODEM_MAX_RETRIES; ++i)
        {
            script_append_packet(&script, 1u, data);
        }
    }
    else
    {
        data[0] = 0xA5u;
        for(i = 0u; i < MOS_YMODEM_MAX_RETRIES; ++i)
        {
            script_append_packet(&script, 2u, data);
        }
    }

    result = mos_ymodem_receive(&ym, &io);
    if((result != MOS_YMODEM_ERR_TIMEOUT) ||
       (script.recv_calls != (133u +
           (duplicate ? 11u : MOS_YMODEM_MAX_RETRIES) * 133u)) ||
       (script.begin_calls != 1u) || (script.abort_calls != 1u) ||
       (script.can_count != 2u) || ym.in_progress)
    {
        printf("FAIL ymodem file retry duplicate=%d rc=%d recv=%u begin=%u abort=%u can=%u\n",
               duplicate, result, script.recv_calls, script.begin_calls,
               script.abort_calls, script.can_count);
        return 0;
    }
    return 1;
}

static int receiver_header_case(const char *name, const uint8_t *data,
                                int expected_result)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    script_append_packet(&script, 0u, data);
    result = mos_ymodem_receive(&ym, &io);
    if((result != expected_result) || (script.begin_calls != 0u) ||
       (script.ack_count != 0u) || (script.can_count != 2u) ||
       ym.in_progress)
    {
        printf("FAIL ymodem header %s rc=%d begin=%u ack=%u can=%u active=%u\n",
               name, result, script.begin_calls, script.ack_count,
               script.can_count, ym.in_progress ? 1u : 0u);
        return 0;
    }
    return 1;
}

static int receiver_zero_file_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t header[128] = {0};
    uint8_t empty[128] = {0};
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    memcpy(header, "empty.bin", 9u);
    memcpy(&header[10], "0", 1u);
    header[11] = 'x';
    script_read_setup(&script, &io);
    script_append_packet(&script, 0u, header);
    script.input[script.input_len++] = TEST_EOT;
    script.input[script.input_len++] = TEST_EOT;
    script_append_packet(&script, 0u, empty);

    result = mos_ymodem_receive(&ym, &io);
    if((result != MOS_YMODEM_OK) || (script.begin_calls != 1u) ||
       (script.begin_size != 0u) || (script.end_calls != 1u) ||
       (script.end_size != 0u) || (script.abort_calls != 0u) ||
       ym.in_progress)
    {
        printf("FAIL ymodem zero file rc=%d begin=%u end=%u abort=%u\n",
               result, script.begin_calls, script.end_calls,
               script.abort_calls);
        return 0;
    }
    return 1;
}

static int receiver_long_zero_header_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t header[128];
    uint8_t empty[128] = {0};
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    memset(header, '0', sizeof(header));
    header[0] = 'f';
    header[1] = '\0';
    script_read_setup(&script, &io);
    script_append_packet(&script, 0u, header);
    script.input[script.input_len++] = TEST_EOT;
    script.input[script.input_len++] = TEST_EOT;
    script_append_packet(&script, 0u, empty);

    result = mos_ymodem_receive(&ym, &io);
    return (result == MOS_YMODEM_OK) && (script.begin_calls == 1u) &&
           (script.begin_size == 0u) && (script.end_calls == 1u) &&
           (script.abort_calls == 0u) && !ym.in_progress;
}

static int receiver_open_file_failure_case(const char *name,
                                           int end_failure)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t header[128] = {0};
    uint8_t block[128] = {0};
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    memcpy(header, "f.bin", 5u);
    header[6] = '0';
    if(!end_failure)
    {
        header[6] = '1';
        block[0] = 0xA5u;
        script.write_result = -77;
    }
    else
    {
        script.end_result = -78;
    }
    script_read_setup(&script, &io);
    script_append_packet(&script, 0u, header);
    if(end_failure)
    {
        script.input[script.input_len++] = TEST_EOT;
        script.input[script.input_len++] = TEST_EOT;
    }
    else
    {
        script_append_packet(&script, 1u, block);
    }

    result = mos_ymodem_receive(&ym, &io);
    if((result != (end_failure ? -78 : -77)) ||
       (script.begin_calls != 1u) || (script.abort_calls != 1u) ||
       (script.can_count != 2u) || ym.in_progress)
    {
        printf("FAIL ymodem open file %s rc=%d begin=%u abort=%u can=%u active=%u\n",
               name, result, script.begin_calls, script.abort_calls,
               script.can_count, ym.in_progress ? 1u : 0u);
        return 0;
    }
    return 1;
}

static int receiver_premature_eot_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t header[128] = {0};
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    memcpy(header, "f.bin", 5u);
    header[6] = '1';
    script_read_setup(&script, &io);
    script_append_packet(&script, 0u, header);
    script.input[script.input_len++] = TEST_EOT;

    result = mos_ymodem_receive(&ym, &io);
    if((result != MOS_YMODEM_ERR_PROTO) || (script.begin_calls != 1u) ||
       (script.end_calls != 0u) || (script.abort_calls != 1u) ||
       (script.can_count != 2u) || ym.in_progress)
    {
        printf("FAIL ymodem premature EOT rc=%d begin=%u end=%u abort=%u can=%u\n",
               result, script.begin_calls, script.end_calls,
               script.abort_calls, script.can_count);
        return 0;
    }
    return 1;
}

static int receiver_coverage_case(unsigned mode)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t header[128] = {0};
    uint8_t data[128] = {0};
    unsigned i;
    unsigned expected_begin = 1u;
    unsigned expected_abort = 1u;
    int expected_result = -88;
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    memcpy(header, "f.bin", 5u);
    header[6] = (mode == 0u || mode == 1u || mode == 2u ||
                 mode == 3u || mode == 4u || mode == 5u) ? '1' : '0';
    script_read_setup(&script, &io);
    script.fail_send_result = -88;
    if(mode <= 7u)
    {
        script_append_packet(&script, 0u, header);
    }
    if(mode == 0u)
    {
        script.fail_send_call = 4u;
        expected_result = -88;
    }
    else if(mode == 1u)
    {
        script.input[script.input_len++] = TEST_CAN;
        expected_result = MOS_YMODEM_ERR_ABORT;
    }
    else if(mode == 2u)
    {
        for(i = 0u; i < MOS_YMODEM_MAX_RETRIES; ++i)
        {
            script_append_packet(&script, 1u, data);
            script.input[script.input_len - 1u] ^= 1u;
        }
        expected_result = MOS_YMODEM_ERR_CRC;
    }
    else if(mode == 3u)
    {
        script_append_packet(&script, 2u, data);
        script.fail_send_call = 4u;
    }
    else if(mode == 4u)
    {
        script_append_packet(&script, 1u, data);
        script.fail_send_call = 4u;
    }
    else if(mode == 5u)
    {
        script_append_packet(&script, 1u, data);
        script_append_packet(&script, 1u, data);
        script.fail_send_call = 5u;
    }
    else if(mode == 6u || mode == 7u)
    {
        script.input[script.input_len++] = TEST_EOT;
        script.input[script.input_len++] = TEST_EOT;
        script.fail_send_call = (mode == 6u) ? 4u : 5u;
    }
    else if(mode == 8u)
    {
        script_append_packet(&script, 0u, header);
        script.input[script.input_len - 1u] ^= 1u;
        script.fail_send_call = 2u;
        expected_begin = 0u;
        expected_abort = 0u;
    }
    else if(mode == 9u)
    {
        script.fail_send_call = 1u;
        expected_begin = 0u;
        expected_abort = 0u;
    }
    else if(mode == 10u)
    {
        script.begin_result = -89;
        script_append_packet(&script, 0u, header);
        expected_result = -89;
        expected_abort = 0u;
    }
    else
    {
        script.end_result = -78;
        io.file_abort = NULL;
        script_append_packet(&script, 0u, header);
        script.input[script.input_len++] = TEST_EOT;
        script.input[script.input_len++] = TEST_EOT;
        expected_result = -78;
        expected_abort = 0u;
    }
    result = mos_ymodem_receive(&ym, &io);
    if((result != expected_result) ||
       (script.begin_calls != expected_begin) ||
       (script.abort_calls != expected_abort) ||
       (script.can_count != 2u) || ym.in_progress)
    {
        printf("FAIL ymodem receiver coverage mode=%u rc=%d begin=%u abort=%u can=%u\n",
               mode, result, script.begin_calls, script.abort_calls,
               script.can_count);
        return 0;
    }
    return 1;
}

static int receiver_send_failure_case(unsigned mode)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t header[128] = {0};
    uint8_t data[128] = {0};
    unsigned expected_begin = (mode == 2u || mode == 3u ||
                               mode == 5u || mode == 6u) ? 1u : 0u;
    unsigned expected_abort = (mode == 2u || mode == 3u || mode == 5u) ?
                              1u : 0u;
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    script.fail_send_result = -90;
    if(mode == 1u)
    {
        script_append_packet(&script, 0u, data);
        script.fail_send_call = 2u;
    }
    else
    {
        memcpy(header, "f.bin", 5u);
        header[6] = (mode == 3u) ? '1' : '0';
        if(mode == 4u)
        {
            script_append_packet(&script, 1u, header);
            script.fail_send_call = 2u;
        }
        else
        {
            script_append_packet(&script, 0u, header);
            if(mode == 0u)
            {
                script.fail_send_call = 2u;
            }
            else if(mode == 2u)
            {
                script.fail_send_call = 3u;
            }
            else if(mode == 5u)
            {
                script.fail_send_call = 4u;
            }
            else if(mode == 6u)
            {
                io.file_abort = NULL;
                script.fail_send_call = 3u;
            }
            else
            {
                script_append_packet(&script, 1u, data);
                script.input[script.input_len - 1u] ^= 1u;
                script.fail_send_call = 4u;
            }
        }
    }
    result = mos_ymodem_receive(&ym, &io);
    if((result != -90) || (script.begin_calls != expected_begin) ||
       (script.abort_calls != expected_abort) || (script.can_count != 2u) ||
       ym.in_progress)
    {
        printf("FAIL ymodem receiver send failure mode=%u rc=%d begin=%u abort=%u can=%u\n",
               mode, result, script.begin_calls, script.abort_calls,
               script.can_count);
        return 0;
    }
    return 1;
}

static int receiver_data_timeout_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t header[128] = {0};
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    memcpy(header, "f.bin", 5u);
    header[6] = '0';
    script_read_setup(&script, &io);
    script_append_packet(&script, 0u, header);
    result = mos_ymodem_receive(&ym, &io);
    if((result != MOS_YMODEM_ERR_TIMEOUT) || (script.begin_calls != 1u) ||
       (script.abort_calls != 1u) || (script.can_count != 2u) ||
       (script.c_count != (MOS_YMODEM_MAX_RETRIES + 1u)) ||
       ym.in_progress)
    {
        printf("FAIL ymodem data timeout rc=%d begin=%u abort=%u C=%u can=%u\n",
               result, script.begin_calls, script.abort_calls,
               script.c_count, script.can_count);
        return 0;
    }
    return 1;
}

static int sender_block0_abort_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    const uint8_t responses[] = {TEST_C, TEST_CAN};
    int result;

    memset(&ym, 0, sizeof(ym));
    script_response_setup(&script, &io, responses, sizeof(responses));
    result = mos_ymodem_send(&ym, &io, "f.bin", 0u, NULL);
    if((result != MOS_YMODEM_ERR_ABORT) || (script.header_packets != 1u) ||
       (script.response_pos != script.response_len) ||
       (script.can_count != 2u) || ym.in_progress)
    {
        printf("FAIL ymodem sender block0 CAN rc=%d headers=%u responses=%u/%u can=%u\n",
               result, script.header_packets, (unsigned)script.response_pos,
               (unsigned)script.response_len, script.can_count);
        return 0;
    }
    return 1;
}

static int sender_data_send_failure_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    const uint8_t responses[] = {TEST_C, TEST_ACK, TEST_C};
    int result;

    memset(&ym, 0, sizeof(ym));
    script_response_setup(&script, &io, responses, sizeof(responses));
    script.fail_send_call = 2u;
    script.fail_send_result = -88;
    result = mos_ymodem_send(&ym, &io, "f.bin", 1u, script_read);
    if((result != -88) || (script.header_packets != 1u) ||
       (script.data_packets != 0u) || (script.can_count != 2u) ||
       ym.in_progress)
    {
        printf("FAIL ymodem sender data send failure rc=%d headers=%u data=%u can=%u\n",
               result, script.header_packets, script.data_packets,
               script.can_count);
        return 0;
    }
    return 1;
}

static int sender_final_header_send_failure_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    const uint8_t responses[] = {TEST_C, TEST_ACK, TEST_C, TEST_ACK};
    int result;

    memset(&ym, 0, sizeof(ym));
    script_response_setup(&script, &io, responses, sizeof(responses));
    script.response_gate_pos = 3u;
    script.fail_send_call = 3u;
    script.fail_send_result = -88;
    result = mos_ymodem_send(&ym, &io, "f.bin", 0u, NULL);
    if((result != -88) || (script.header_packets != 1u) ||
       (script.eot_count != 1u) ||
       (script.response_pos != script.response_len) ||
       (script.can_count != 2u) || ym.in_progress)
    {
        printf("FAIL ymodem final header send failure rc=%d headers=%u eot=%u responses=%u/%u can=%u\n",
               result, script.header_packets, script.eot_count,
               (unsigned)script.response_pos, (unsigned)script.response_len,
               script.can_count);
        return 0;
    }
    return 1;
}

static int sender_header_retry_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    const uint8_t responses[] = {
        TEST_C, TEST_C, TEST_ACK, TEST_C, TEST_ACK, TEST_ACK
    };
    int result;

    memset(&ym, 0, sizeof(ym));
    script_response_setup(&script, &io, responses, sizeof(responses));
    script.response_gate_pos = 4u;
    result = mos_ymodem_send(&ym, &io, "f.bin", 0u, NULL);
    if((result != MOS_YMODEM_OK) || (script.header_packets != 3u) ||
       (script.eot_count != 1u) ||
       (script.response_pos != script.response_len) || ym.in_progress)
    {
        printf("FAIL ymodem sender block0 C rc=%d headers=%u eot=%u responses=%u/%u\n",
               result, script.header_packets, script.eot_count,
               (unsigned)script.response_pos, (unsigned)script.response_len);
        return 0;
    }
    return 1;
}

static int sender_final_header_c_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    const uint8_t responses[] = {
        TEST_C, TEST_ACK, TEST_C, TEST_ACK, 0x55u, TEST_C, TEST_ACK
    };
    int result;

    memset(&ym, 0, sizeof(ym));
    script_response_setup(&script, &io, responses, sizeof(responses));
    script.response_gate_pos = 3u;
    result = mos_ymodem_send(&ym, &io, "f.bin", 0u, NULL);
    if((result != MOS_YMODEM_OK) || (script.header_packets != 3u) ||
       (script.eot_count != 1u) ||
       (script.response_pos != script.response_len) || ym.in_progress)
    {
        printf("FAIL ymodem final header C rc=%d headers=%u eot=%u responses=%u/%u\n",
               result, script.header_packets, script.eot_count,
               (unsigned)script.response_pos, (unsigned)script.response_len);
        return 0;
    }
    return 1;
}

static int sender_eot_response_retry_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t responses[16];
    size_t count = 0u;
    unsigned i;
    int result;

    responses[count++] = TEST_C;
    responses[count++] = TEST_ACK;
    responses[count++] = TEST_C;
    for(i = 0u; i < MOS_YMODEM_MAX_RETRIES; ++i)
    {
        responses[count++] = 0x55u;
    }
    script_response_setup(&script, &io, responses, count);
    script.response_gate_pos = 3u;
    memset(&ym, 0, sizeof(ym));
    result = mos_ymodem_send(&ym, &io, "f.bin", 0u, NULL);
    if((result != MOS_YMODEM_ERR_TIMEOUT) ||
       (script.eot_count != MOS_YMODEM_MAX_RETRIES) ||
       (script.can_count != 2u) || ym.in_progress ||
       (script.response_pos != script.response_len))
    {
        printf("FAIL ymodem EOT response retry rc=%d eot=%u responses=%u/%u can=%u\n",
               result, script.eot_count, (unsigned)script.response_pos,
               (unsigned)script.response_len, script.can_count);
        return 0;
    }
    return 1;
}

static int sender_retry_limit_case(int data_block, int eot_noise)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t responses[32];
    size_t count = 0u;
    unsigned expected;
    unsigned i;
    int result;

    memset(&ym, 0, sizeof(ym));
    responses[count++] = TEST_C;
    if(data_block || eot_noise)
    {
        responses[count++] = TEST_ACK;
        responses[count++] = TEST_C;
    }
    expected = MOS_YMODEM_MAX_RETRIES;
    for(i = 0u; i < expected; ++i)
    {
        responses[count++] = data_block ? TEST_NAK :
                             (eot_noise ? 0x55u : TEST_NAK);
    }
    responses[count++] = TEST_CAN;
    script_response_setup(&script, &io, responses, count);
    if(data_block)
    {
        result = mos_ymodem_send(&ym, &io, "f.bin", 1u, script_read);
    }
    else
    {
        result = mos_ymodem_send(&ym, &io, "f.bin", 0u, NULL);
    }
    if((result != MOS_YMODEM_ERR_TIMEOUT) || (script.can_count != 2u) ||
       ym.in_progress ||
       (data_block && (script.data_packets != expected)) ||
       (!data_block && eot_noise && (script.eot_count != expected)) ||
       (!data_block && !eot_noise &&
        (script.header_packets != expected)))
    {
        printf("FAIL ymodem retry data=%d eot_noise=%d rc=%d header=%u data=%u eot=%u can=%u\n",
               data_block, eot_noise, result, script.header_packets,
               script.data_packets, script.eot_count, script.can_count);
        return 0;
    }
    return 1;
}

static int sender_coverage_case(unsigned mode)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    uint8_t responses[16];
    size_t count = 0u;
    unsigned i;
    int result;
    int expected_result = MOS_YMODEM_ERR_TIMEOUT;
    unsigned expected_can = 2u;

    memset(&ym, 0, sizeof(ym));
    if(mode == 0u)
    {
        responses[count++] = 0x55u;
    }
    else if(mode == 1u)
    {
        responses[count++] = TEST_CAN;
        expected_result = MOS_YMODEM_ERR_ABORT;
    }
    else if(mode == 2u)
    {
        responses[count++] = TEST_C;
        responses[count++] = TEST_ACK;
    }
    else if(mode == 3u || mode == 4u)
    {
        responses[count++] = TEST_C;
        if(mode == 4u)
        {
            expected_result = -88;
        }
    }
    else if(mode == 5u || mode == 6u || mode == 7u)
    {
        responses[count++] = TEST_C;
        responses[count++] = TEST_ACK;
        responses[count++] = TEST_C;
        if(mode == 5u)
        {
            expected_result = -89;
        }
        else if(mode == 6u)
        {
            expected_result = -88;
        }
    }
    else
    {
        responses[count++] = TEST_C;
        responses[count++] = TEST_ACK;
        responses[count++] = TEST_C;
        if(mode == 8u)
        {
            responses[count++] = TEST_CAN;
            expected_result = MOS_YMODEM_ERR_ABORT;
        }
        else
        {
            responses[count++] = TEST_ACK;
            if(mode == 9u)
            {
                responses[count++] = TEST_NAK;
                responses[count++] = TEST_ACK;
                expected_result = MOS_YMODEM_OK;
                expected_can = 0u;
            }
            else if(mode == 10u)
            {
                responses[count++] = TEST_CAN;
                expected_result = MOS_YMODEM_ERR_ABORT;
            }
            else
            {
                for(i = 0u; i < MOS_YMODEM_MAX_RETRIES; ++i)
                {
                    responses[count++] = TEST_NAK;
                }
            }
        }
    }
    script_response_setup(&script, &io, responses, count);
    if(mode >= 7u)
    {
        script.response_gate_pos = 3u;
    }
    if(mode == 4u || mode == 6u)
    {
        script.fail_send_call = (mode == 4u) ? 1u : 2u;
        script.fail_send_result = -88;
    }
    if(mode == 5u)
    {
        script.read_result = -89;
    }
    if(mode == 7u)
    {
        script.response_gate_pos = 3u;
    }
    if(mode == 5u)
    {
        result = mos_ymodem_send(&ym, &io, "f.bin", 1u, script_read);
    }
    else
    {
        result = mos_ymodem_send(&ym, &io, "f.bin", 0u, NULL);
    }
    if((result != expected_result) || (script.can_count != expected_can) ||
       ym.in_progress)
    {
        printf("FAIL ymodem sender coverage mode=%u rc=%d eot=%u can=%u\n",
               mode, result, script.eot_count, script.can_count);
        return 0;
    }
    if((mode == 3u) && (script.header_packets != MOS_YMODEM_MAX_RETRIES))
    {
        return 0;
    }
    if((mode == 7u) && (script.eot_count != MOS_YMODEM_MAX_RETRIES))
    {
        return 0;
    }
    if((mode == 9u) && (script.header_packets != 3u))
    {
        return 0;
    }
    if((mode == 11u) && (script.header_packets !=
                         MOS_YMODEM_MAX_RETRIES + 1u))
    {
        return 0;
    }
    return 1;
}

static int ymodem_argument_case(void)
{
    script_t script;
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    int result;

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    if(mos_ymodem_receive(NULL, &io) != MOS_YMODEM_ERR_ARG)
    {
        return 0;
    }
    ym.in_progress = true;
    if((mos_ymodem_receive(&ym, NULL) != MOS_YMODEM_ERR_ARG) ||
       ym.in_progress)
    {
        return 0;
    }

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    io.recv_byte = NULL;
    result = mos_ymodem_receive(&ym, &io);
    if((result != MOS_YMODEM_ERR_ARG) || (script.can_count != 2u) ||
       ym.in_progress)
    {
        return 0;
    }
    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    io.send_bytes = NULL;
    if((mos_ymodem_receive(&ym, &io) != MOS_YMODEM_ERR_ARG) ||
       (script.can_count != 0u) || ym.in_progress)
    {
        return 0;
    }

    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    if(mos_ymodem_send(NULL, &io, "f.bin", 0u, NULL) !=
       MOS_YMODEM_ERR_ARG)
    {
        return 0;
    }
    ym.in_progress = true;
    if((mos_ymodem_send(&ym, NULL, "f.bin", 0u, NULL) !=
        MOS_YMODEM_ERR_ARG) || ym.in_progress)
    {
        return 0;
    }
    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    io.recv_byte = NULL;
    if((mos_ymodem_send(&ym, &io, "f.bin", 0u, NULL) !=
        MOS_YMODEM_ERR_ARG) || (script.can_count != 2u))
    {
        return 0;
    }
    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    io.send_bytes = NULL;
    if((mos_ymodem_send(&ym, &io, "f.bin", 0u, NULL) !=
        MOS_YMODEM_ERR_ARG) || (script.can_count != 0u) || ym.in_progress)
    {
        return 0;
    }
    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    if((mos_ymodem_send(&ym, &io, NULL, 0u, NULL) !=
        MOS_YMODEM_ERR_ARG) || (script.can_count != 2u))
    {
        return 0;
    }
    memset(&script, 0, sizeof(script));
    memset(&ym, 0, sizeof(ym));
    script_read_setup(&script, &io);
    if((mos_ymodem_send(&ym, &io, "f.bin", 1u, NULL) !=
        MOS_YMODEM_ERR_ARG) || (script.can_count != 2u))
    {
        return 0;
    }
    return 1;
}

/* XMODEM CRC of "123456789" = 0x31C3 */
static int fake_recv(void *user, uint8_t *byte, uint32_t timeout_ms)
{
    (void)user;
    (void)byte;
    (void)timeout_ms;
    return MOS_YMODEM_ERR_TIMEOUT;
}

static int fake_send(void *user, const uint8_t *data, size_t length)
{
    (void)user;
    (void)data;
    (void)length;
    return MOS_YMODEM_OK;
}

int main(void)
{
    mos_ymodem_t ym;
    mos_ymodem_io_t io;
    const char *s = "123456789";
    uint8_t missing_size[128] = {0};
    uint8_t overflow_size[128] = {0};
    uint8_t missing_name_nul[128];
    uint8_t missing_size_at_end[128];
    unsigned i;
    int failures = 0;

    CHECK(mos_crc16_xmodem(s, 9u) == 0x31C3u);

    memset(&ym, 0, sizeof(ym));
    io.user = NULL;
    io.recv_byte = fake_recv;
    io.send_bytes = fake_send;
    io.file_begin = NULL;
    io.file_write = NULL;
    io.file_end = NULL;
    io.file_abort = NULL;
    mos_ymodem_abort(&ym, &io);
    CHECK(ym.in_progress == false);

    memcpy(missing_size, "f.bin", 5u);
    memcpy(overflow_size, "f.bin", 5u);
    memcpy(&overflow_size[6], "4294967296", 10u);
    memset(missing_name_nul, 'A', sizeof(missing_name_nul));
    memset(missing_size_at_end, 'A', sizeof(missing_size_at_end));
    missing_size_at_end[sizeof(missing_size_at_end) - 1u] = '\0';
    if(!receiver_header_case("missing size", missing_size,
                             MOS_YMODEM_ERR_PROTO))
    {
        ++failures;
    }
    if(!receiver_header_case("size overflow", overflow_size,
                             MOS_YMODEM_ERR_PROTO))
    {
        ++failures;
    }
    if(!receiver_header_case("missing filename NUL", missing_name_nul,
                             MOS_YMODEM_ERR_PROTO))
    {
        ++failures;
    }
    if(!receiver_header_case("missing size at end", missing_size_at_end,
                             MOS_YMODEM_ERR_PROTO))
    {
        ++failures;
    }
    if(!receiver_zero_file_case())
    {
        ++failures;
    }
    if(!receiver_long_zero_header_case())
    {
        ++failures;
    }
    if(!receiver_initial_retry_case(0u))
    {
        ++failures;
    }
    if(!receiver_initial_retry_case(1u))
    {
        ++failures;
    }
    if(!receiver_initial_retry_case(2u))
    {
        ++failures;
    }
    if(!receiver_block0_abort_case())
    {
        ++failures;
    }
    if(!receiver_file_retry_case(0))
    {
        ++failures;
    }
    if(!receiver_file_retry_case(1))
    {
        ++failures;
    }
    if(!receiver_premature_eot_case())
    {
        ++failures;
    }
    for(i = 0u; i < 12u; ++i)
    {
        if(!receiver_coverage_case(i))
        {
            ++failures;
        }
    }
    for(i = 0u; i < 7u; ++i)
    {
        if(!receiver_send_failure_case(i))
        {
            ++failures;
        }
    }
    if(!receiver_data_timeout_case())
    {
        ++failures;
    }
    if(!receiver_open_file_failure_case("file_write", 0))
    {
        ++failures;
    }
    if(!receiver_open_file_failure_case("file_end", 1))
    {
        ++failures;
    }
    if(!sender_header_retry_case())
    {
        ++failures;
    }
    if(!sender_block0_abort_case())
    {
        ++failures;
    }
    if(!sender_data_send_failure_case())
    {
        ++failures;
    }
    if(!sender_final_header_send_failure_case())
    {
        ++failures;
    }
    if(!sender_final_header_c_case())
    {
        ++failures;
    }
    if(!sender_eot_response_retry_case())
    {
        ++failures;
    }
    if(!sender_retry_limit_case(0, 0))
    {
        ++failures;
    }
    if(!sender_retry_limit_case(1, 0))
    {
        ++failures;
    }
    if(!sender_retry_limit_case(0, 1))
    {
        ++failures;
    }
    for(i = 0u; i < 12u; ++i)
    {
        if(!sender_coverage_case(i))
        {
            ++failures;
        }
    }
    if(!ymodem_argument_case())
    {
        puts("FAIL ymodem argument validation");
        ++failures;
    }
    if(failures != 0)
    {
        return 1;
    }

    printf("PASS mos_ymodem_selftest\n");
    return 0;
}
