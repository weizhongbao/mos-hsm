/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#define _GNU_SOURCE

#include "mos_ymodem.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TEST_FILE_SIZE 3000u
#define TEST_QUEUE_SIZE 8192u

typedef struct
{
    uint8_t data[TEST_QUEUE_SIZE];
    size_t head;
    size_t tail;
    pthread_mutex_t mutex;
    pthread_cond_t ready;
} byte_queue_t;

typedef struct
{
    byte_queue_t sender_to_receiver;
    byte_queue_t receiver_to_sender;
    pthread_mutex_t state_mutex;
    uint8_t source[TEST_FILE_SIZE];
    uint8_t destination[TEST_FILE_SIZE];
    size_t corrupt_at;
    size_t sender_wire_count;
    uint32_t written;
    uint32_t file_end_size;
    unsigned file_begin_calls;
    unsigned file_end_calls;
    unsigned file_abort_calls;
    unsigned receiver_can_count;
    unsigned sender_data_packets;
    unsigned receiver_data_acks;
    int corrupt_enabled;
    int corrupted;
    int delay_handshake_c;
    int inject_data_c;
    int header_ack_seen;
    int post_header_c_seen;
    int extra_data_c_sent;
    int data_ack_written;
    int data_before_c;
    int packet_before_ack;
    int sender_result;
    int receiver_result;
    int sender_active;
    int receiver_active;
} loop_context_t;

typedef struct
{
    byte_queue_t echo;
    unsigned recv_calls;
    unsigned can_count;
    int result;
    int active;
} echo_context_t;

static void add_milliseconds(struct timespec *deadline, uint32_t milliseconds)
{
    deadline->tv_sec += (time_t)(milliseconds / 1000u);
    deadline->tv_nsec += (long)(milliseconds % 1000u) * 1000000L;
    if(deadline->tv_nsec >= 1000000000L)
    {
        ++deadline->tv_sec;
        deadline->tv_nsec -= 1000000000L;
    }
}

static int queue_init(byte_queue_t *queue)
{
    memset(queue, 0, sizeof(*queue));
    if(pthread_mutex_init(&queue->mutex, NULL) != 0)
    {
        return 0;
    }
    if(pthread_cond_init(&queue->ready, NULL) != 0)
    {
        pthread_mutex_destroy(&queue->mutex);
        return 0;
    }
    return 1;
}

static void queue_destroy(byte_queue_t *queue)
{
    pthread_cond_destroy(&queue->ready);
    pthread_mutex_destroy(&queue->mutex);
}

static int queue_put(byte_queue_t *queue, uint8_t byte)
{
    int result = 0;

    pthread_mutex_lock(&queue->mutex);
    if((queue->tail - queue->head) >= TEST_QUEUE_SIZE)
    {
        result = -1;
    }
    else
    {
        queue->data[queue->tail % TEST_QUEUE_SIZE] = byte;
        ++queue->tail;
        pthread_cond_signal(&queue->ready);
    }
    pthread_mutex_unlock(&queue->mutex);
    return result;
}

static int queue_get(byte_queue_t *queue, uint8_t *byte, uint32_t timeout_ms)
{
    struct timespec deadline;
    uint32_t scaled_ms = timeout_ms / 1000u;
    int result = 0;

    if(scaled_ms == 0u)
    {
        scaled_ms = 1u;
    }
    clock_gettime(CLOCK_REALTIME, &deadline);
    add_milliseconds(&deadline, scaled_ms);
    pthread_mutex_lock(&queue->mutex);
    while((queue->head == queue->tail) && (result == 0))
    {
        result = pthread_cond_timedwait(&queue->ready, &queue->mutex,
                                        &deadline);
    }
    if(queue->head != queue->tail)
    {
        *byte = queue->data[queue->head % TEST_QUEUE_SIZE];
        ++queue->head;
        result = 0;
    }
    pthread_mutex_unlock(&queue->mutex);
    return (result == 0) ? MOS_YMODEM_OK : MOS_YMODEM_ERR_TIMEOUT;
}

static int timed_join(pthread_t thread, uint32_t timeout_ms)
{
    struct timespec deadline;

    clock_gettime(CLOCK_REALTIME, &deadline);
    add_milliseconds(&deadline, timeout_ms);
    return pthread_timedjoin_np(thread, NULL, &deadline) == 0;
}

static int sender_recv(void *user, uint8_t *byte, uint32_t timeout_ms)
{
    loop_context_t *context = (loop_context_t *)user;

    return queue_get(&context->receiver_to_sender, byte, timeout_ms);
}

static int receiver_recv(void *user, uint8_t *byte, uint32_t timeout_ms)
{
    loop_context_t *context = (loop_context_t *)user;

    return queue_get(&context->sender_to_receiver, byte, timeout_ms);
}

static int sender_send(void *user, const uint8_t *data, size_t length)
{
    loop_context_t *context = (loop_context_t *)user;
    size_t i;
    int data_packet = (length >= 5u) &&
                      ((data[0] == 0x01u) || (data[0] == 0x02u)) &&
                      (data[1] != 0u);

    if(data_packet)
    {
        pthread_mutex_lock(&context->state_mutex);
        if(context->delay_handshake_c && !context->post_header_c_seen)
        {
            context->data_before_c = 1;
        }
        if(context->inject_data_c && (context->sender_data_packets > 0u) &&
           !context->data_ack_written)
        {
            context->packet_before_ack = 1;
        }
        ++context->sender_data_packets;
        pthread_mutex_unlock(&context->state_mutex);
    }

    for(i = 0u; i < length; ++i)
    {
        uint8_t byte = data[i];

        if(context->corrupt_enabled && !context->corrupted &&
           (context->sender_wire_count == context->corrupt_at))
        {
            byte ^= 0x55u;
            context->corrupted = 1;
        }
        ++context->sender_wire_count;
        if(queue_put(&context->sender_to_receiver, byte) != 0)
        {
            return MOS_YMODEM_ERR_IO;
        }
    }
    return MOS_YMODEM_OK;
}

static void short_delay(void)
{
    const struct timespec delay = {0, 2000000L};

    nanosleep(&delay, NULL);
}

static int receiver_send(void *user, const uint8_t *data, size_t length)
{
    loop_context_t *context = (loop_context_t *)user;
    size_t i;

    for(i = 0u; i < length; ++i)
    {
        uint8_t byte = data[i];
        int delay_c = 0;
        int inject_c = 0;

        pthread_mutex_lock(&context->state_mutex);
        if(byte == 0x18u)
        {
            ++context->receiver_can_count;
        }
        if((byte == 0x06u) && (context->file_begin_calls == 0u))
        {
            context->header_ack_seen = 1;
        }
        if((byte == 0x43u) && context->delay_handshake_c &&
           context->header_ack_seen && (context->file_begin_calls > 0u) &&
           !context->post_header_c_seen)
        {
            delay_c = 1;
        }
        if((byte == 0x06u) && (context->file_begin_calls > 0u))
        {
            if(context->inject_data_c && !context->extra_data_c_sent)
            {
                context->extra_data_c_sent = 1;
                inject_c = 1;
            }
            else
            {
                ++context->receiver_data_acks;
                context->data_ack_written = 1;
            }
        }
        pthread_mutex_unlock(&context->state_mutex);

        if(delay_c)
        {
            short_delay();
            pthread_mutex_lock(&context->state_mutex);
            context->post_header_c_seen = 1;
            pthread_mutex_unlock(&context->state_mutex);
        }
        if(inject_c)
        {
            if(queue_put(&context->receiver_to_sender, 0x43u) != 0)
            {
                return MOS_YMODEM_ERR_IO;
            }
            short_delay();
            pthread_mutex_lock(&context->state_mutex);
            ++context->receiver_data_acks;
            context->data_ack_written = 1;
            pthread_mutex_unlock(&context->state_mutex);
        }
        if(queue_put(&context->receiver_to_sender, byte) != 0)
        {
            return MOS_YMODEM_ERR_IO;
        }
    }
    return MOS_YMODEM_OK;
}

static int file_begin(void *user, const char *name, uint32_t size)
{
    loop_context_t *context = (loop_context_t *)user;

    (void)name;
    (void)size;
    pthread_mutex_lock(&context->state_mutex);
    ++context->file_begin_calls;
    pthread_mutex_unlock(&context->state_mutex);
    return MOS_YMODEM_OK;
}

static int file_write(void *user, uint32_t offset, const uint8_t *data,
                      size_t length)
{
    loop_context_t *context = (loop_context_t *)user;

    if((offset > TEST_FILE_SIZE) ||
       (length > (TEST_FILE_SIZE - offset)))
    {
        return MOS_YMODEM_ERR_IO;
    }
    memcpy(&context->destination[offset], data, length);
    context->written += (uint32_t)length;
    return MOS_YMODEM_OK;
}

static int file_end(void *user, uint32_t total_size)
{
    loop_context_t *context = (loop_context_t *)user;

    ++context->file_end_calls;
    context->file_end_size = total_size;
    return MOS_YMODEM_OK;
}

static void file_abort(void *user)
{
    loop_context_t *context = (loop_context_t *)user;

    ++context->file_abort_calls;
}

static int sender_read(void *user, uint32_t offset, uint8_t *data,
                       size_t length)
{
    loop_context_t *context = (loop_context_t *)user;

    if((offset > TEST_FILE_SIZE) || (length > (TEST_FILE_SIZE - offset)))
    {
        return MOS_YMODEM_ERR_IO;
    }
    memcpy(data, &context->source[offset], length);
    return MOS_YMODEM_OK;
}

static void *receiver_thread(void *argument)
{
    loop_context_t *context = (loop_context_t *)argument;
    mos_ymodem_t ym;
    mos_ymodem_io_t io = {
        context, receiver_recv, receiver_send, file_begin, file_write,
        file_end, file_abort
    };

    memset(&ym, 0, sizeof(ym));
    context->receiver_result = mos_ymodem_receive(&ym, &io);
    context->receiver_active = ym.in_progress ? 1 : 0;
    return NULL;
}

static void *sender_thread(void *argument)
{
    loop_context_t *context = (loop_context_t *)argument;
    mos_ymodem_t ym;
    mos_ymodem_io_t io = {
        context, sender_recv, sender_send, NULL, NULL, NULL, NULL
    };

    memset(&ym, 0, sizeof(ym));
    context->sender_result = mos_ymodem_send(&ym, &io, "loop.bin",
                                              TEST_FILE_SIZE, sender_read);
    context->sender_active = ym.in_progress ? 1 : 0;
    return NULL;
}

static void loop_context_init(loop_context_t *context, size_t corrupt_at,
                              int timing_checks)
{
    unsigned i;

    memset(context, 0, sizeof(*context));
    context->corrupt_at = corrupt_at;
    context->corrupt_enabled = (corrupt_at != (size_t)-1);
    context->delay_handshake_c = timing_checks;
    context->inject_data_c = timing_checks;
    context->file_end_size = UINT32_MAX;
    queue_init(&context->sender_to_receiver);
    queue_init(&context->receiver_to_sender);
    pthread_mutex_init(&context->state_mutex, NULL);
    for(i = 0u; i < TEST_FILE_SIZE; ++i)
    {
        context->source[i] = (uint8_t)(i * 31u + 7u);
    }
    memset(context->destination, 0xEE, sizeof(context->destination));
}

static void loop_context_destroy(loop_context_t *context)
{
    queue_destroy(&context->sender_to_receiver);
    queue_destroy(&context->receiver_to_sender);
    pthread_mutex_destroy(&context->state_mutex);
}

static int run_transfer_case(const char *name, size_t corrupt_at,
                             int timing_checks)
{
    loop_context_t context;
    pthread_t receiver;
    pthread_t sender;
    int transfer_ok;
    int content_ok = 0;

    loop_context_init(&context, corrupt_at, timing_checks);
    if((pthread_create(&receiver, NULL, receiver_thread, &context) != 0) ||
       (pthread_create(&sender, NULL, sender_thread, &context) != 0))
    {
        printf("FAIL ymodem loop %s thread creation\n", name);
        exit(1);
    }
    if(!timed_join(sender, 1500u))
    {
        printf("FAIL ymodem loop %s sender timeout\n", name);
        exit(1);
    }
    if(!timed_join(receiver, 1500u))
    {
        printf("FAIL ymodem loop %s receiver timeout tx=%d\n",
               name, context.sender_result);
        exit(1);
    }

    if((context.sender_result == MOS_YMODEM_OK) &&
       (context.receiver_result == MOS_YMODEM_OK))
    {
        content_ok = (context.file_end_calls == 1u) &&
                     (context.file_end_size == TEST_FILE_SIZE) &&
                     (context.written == TEST_FILE_SIZE) &&
                     (memcmp(context.source, context.destination,
                             TEST_FILE_SIZE) == 0);
        transfer_ok = content_ok;
    }
    else
    {
        transfer_ok = (context.sender_result < 0) &&
                      (context.receiver_result < 0) &&
                      (context.file_abort_calls == 1u);
    }
    if(context.corrupt_enabled && !context.corrupted)
    {
        transfer_ok = 0;
    }
    if(timing_checks)
    {
        pthread_mutex_lock(&context.state_mutex);
        if(context.data_before_c || context.packet_before_ack ||
           !context.post_header_c_seen || !context.extra_data_c_sent)
        {
            transfer_ok = 0;
        }
        pthread_mutex_unlock(&context.state_mutex);
    }
    if(!transfer_ok)
    {
        printf("FAIL ymodem loop %s tx=%d rx=%d end=%u written=%u abort=%u corrupt=%u early_c=%d early_ack=%d\n",
               name, context.sender_result, context.receiver_result,
               context.file_end_size, context.written,
               context.file_abort_calls, context.corrupted,
               context.data_before_c, context.packet_before_ack);
    }
    loop_context_destroy(&context);
    return transfer_ok;
}

static int echo_send(void *user, const uint8_t *data, size_t length)
{
    echo_context_t *context = (echo_context_t *)user;
    size_t i;

    for(i = 0u; i < length; ++i)
    {
        if(data[i] == 0x18u)
        {
            ++context->can_count;
        }
        if(queue_put(&context->echo, data[i]) != 0)
        {
            return MOS_YMODEM_ERR_IO;
        }
    }
    return MOS_YMODEM_OK;
}

static int echo_recv(void *user, uint8_t *byte, uint32_t timeout_ms)
{
    echo_context_t *context = (echo_context_t *)user;

    ++context->recv_calls;
    return queue_get(&context->echo, byte, timeout_ms);
}

static void *echo_receiver_thread(void *argument)
{
    echo_context_t *context = (echo_context_t *)argument;
    mos_ymodem_t ym;
    mos_ymodem_io_t io = {
        context, echo_recv, echo_send, NULL, NULL, NULL, NULL
    };

    memset(&ym, 0, sizeof(ym));
    context->result = mos_ymodem_receive(&ym, &io);
    context->active = ym.in_progress ? 1 : 0;
    return NULL;
}

static int run_echo_case(void)
{
    echo_context_t context;
    pthread_t receiver;
    int result;

    memset(&context, 0, sizeof(context));
    queue_init(&context.echo);
    if(pthread_create(&receiver, NULL, echo_receiver_thread, &context) != 0)
    {
        puts("FAIL ymodem echo thread creation");
        exit(1);
    }
    if(!timed_join(receiver, 2000u))
    {
        puts("FAIL ymodem echo did not terminate");
        return 0;
    }
    result = (context.result == MOS_YMODEM_ERR_TIMEOUT) &&
             (context.recv_calls < 32u) && (context.can_count == 2u) &&
             !context.active;
    if(!result)
    {
        printf("FAIL ymodem echo rc=%d recv=%u can=%u active=%d\n",
               context.result, context.recv_calls, context.can_count,
               context.active);
    }
    queue_destroy(&context.echo);
    return result;
}

int main(int argc, char **argv)
{
    struct timespec start;
    struct timespec finish;
    size_t offset;
    unsigned failures = 0u;

    if((argc == 2) && (strcmp(argv[1], "clean") == 0))
    {
        return run_transfer_case("clean timing", (size_t)-1, 1) ? 0 : 1;
    }
    if((argc == 2) && (strcmp(argv[1], "echo") == 0))
    {
        return run_echo_case() ? 0 : 1;
    }
    if((argc == 3) && (strcmp(argv[1], "corrupt") == 0))
    {
        char name[40];
        size_t selected = (size_t)strtoul(argv[2], NULL, 10);

        (void)snprintf(name, sizeof(name), "corrupt %u",
                       (unsigned)selected);
        return run_transfer_case(name, selected, 0) ? 0 : 1;
    }

    clock_gettime(CLOCK_MONOTONIC, &start);
    if(!run_transfer_case("clean timing", (size_t)-1, 1))
    {
        ++failures;
    }
    if(!run_transfer_case("corrupt 200", 200u, 0))
    {
        ++failures;
    }
    if(!run_transfer_case("corrupt 1500", 1500u, 0))
    {
        ++failures;
    }
    if(!run_transfer_case("corrupt 2500", 2500u, 0))
    {
        ++failures;
    }
    for(offset = 133u; offset < 3220u; offset += 73u)
    {
        char name[40];

        (void)snprintf(name, sizeof(name), "corrupt sweep %u",
                       (unsigned)offset);
        if(!run_transfer_case(name, offset, 0))
        {
            ++failures;
        }
    }
    if(!run_echo_case())
    {
        ++failures;
    }
    clock_gettime(CLOCK_MONOTONIC, &finish);
    if((finish.tv_sec - start.tv_sec) > 120)
    {
        puts("FAIL ymodem loop exceeded 120 seconds");
        ++failures;
    }
    if(failures != 0u)
    {
        printf("FAIL mos_ymodem_loop_selftest cases=%u\n", failures);
        return 1;
    }
    puts("PASS mos_ymodem_loop_selftest");
    return 0;
}
