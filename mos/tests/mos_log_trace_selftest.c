/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* trace→log 桥接自测；COOP、PREEMPT 共用。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -DMOS_LOG_COMPILE_LEVEL=4 -DMOS_KERNEL=MOS_KERNEL_COOP|PREEMPT  *       mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c mos/mos_fmt.c mos/mos_log.c  *       mos/mos_log_trace.c mos/tests/mos_log_trace_selftest.c
 */
#include "mos.h"
#include "mos_log.h"
#include "mos_log_trace.h"

#include <stdio.h>
#include <string.h>

static char s_output[2048];
static uint16_t s_output_len;

#define CHECK(expr_) do { if(!(expr_)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr_); \
    return 1; \
} } while(0)

/* 日志输出回调：把 trace 桥接产生的日志追加到内存缓冲供断言。 */
static void output(const uint8_t *data, uint16_t len)
{
    uint16_t available = (uint16_t)(sizeof(s_output) - 1u - s_output_len);
    if(len > available)
    {
        len = available;
    }
    memcpy(&s_output[s_output_len], data, len);
    s_output_len = (uint16_t)(s_output_len + len);
    s_output[s_output_len] = '\0';
}

/* 时间戳回调：返回固定值，保证日志输出内容可断言。 */
static uint32_t timestamp(void)
{
    return 12345u;
}

/* 主测试：验证各 trace 钩子经桥接输出对应日志标记、掩码关闭时
 * 无输出，以及 NULL AO/事件/名字等边界参数不产生崩溃输出。 */
int main(void)
{
    mos_ao_t ao;
    mos_evt_t evt;

    memset(&ao, 0, sizeof(ao));
    ao.prio = 2u;
    ao.name = "trace";
    memset(&evt, 0, sizeof(evt));
    evt.sig = 7u;
    evt.src = 1u;
    evt.dst = 2u;
    evt.arg = 9u;

    mos_log_init(output);
    mos_log_set_timestamp(timestamp);
    mos_log_set_level(MOS_LOG_LEVEL_DEBUG);
    mos_log_trace_set_mask(1u, 1u, 1u, 1u);
    mos_trace_post(&ao, &evt);
    mos_trace_dispatch(&ao, &evt);
    mos_trace_entry(&ao, 1u);
    mos_trace_exit(&ao, 1u);
    mos_trace_transition(&ao, 1u, 2u);
    mos_on_overflow(&ao, &evt);
    mos_on_assert("bad", "file.c", 4);
    CHECK(strstr(s_output, "[post]") != NULL);
    CHECK(strstr(s_output, "[dispatch]") != NULL);
    CHECK(strstr(s_output, "[entry]") != NULL);
    CHECK(strstr(s_output, "[exit]") != NULL);
    CHECK(strstr(s_output, "[tran]") != NULL);
    CHECK(strstr(s_output, "[overflow]") != NULL);
    CHECK(strstr(s_output, "[assert]") != NULL);

    s_output_len = 0u;
    s_output[0] = '\0';
    mos_log_trace_set_mask(0u, 0u, 0u, 0u);
    mos_trace_post(&ao, &evt);
    mos_trace_dispatch(&ao, &evt);
    mos_trace_entry(&ao, 1u);
    mos_trace_exit(&ao, 1u);
    mos_trace_transition(&ao, 1u, 2u);
    mos_on_overflow(&ao, &evt);
    mos_trace_post(NULL, &evt);
    mos_trace_dispatch(&ao, NULL);
    mos_trace_entry(NULL, 1u);
    mos_trace_exit(NULL, 1u);
    mos_trace_transition(NULL, 1u, 2u);
    mos_on_overflow(NULL, NULL);
    CHECK(s_output_len == 0u);

    mos_log_trace_set_mask(1u, 1u, 1u, 1u);
    ao.name = NULL;
    mos_trace_post(&ao, &evt);
    mos_trace_post(NULL, &evt);
    mos_trace_post(&ao, NULL);
    mos_trace_dispatch(&ao, &evt);
    mos_trace_dispatch(NULL, &evt);
    mos_trace_dispatch(&ao, NULL);
    mos_trace_entry(&ao, 2u);
    mos_trace_entry(NULL, 2u);
    mos_trace_exit(&ao, 2u);
    mos_trace_exit(NULL, 2u);
    mos_trace_transition(&ao, 1u, 2u);
    mos_trace_transition(NULL, 1u, 2u);
    mos_on_overflow(&ao, &evt);
    mos_on_overflow(NULL, &evt);
    mos_on_overflow(&ao, NULL);
    mos_on_overflow(NULL, NULL);
    mos_on_assert(NULL, NULL, 0);
    CHECK(strstr(s_output, "ao=-") != NULL);
    puts("mos log trace selftest ok");
    return 0;
}
