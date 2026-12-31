/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖 mos_prof：dispatch RTC 聚合、超阈值环形缓冲与 on_overrun 钩子。
 * 构建需 -DMOS_ENABLE_PROF=1，并由本文件提供 mos_port_prof_* 桩。
 */
#include "mos.h"
#include "mos_shell.h"
#include "mos_test_util.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !MOS_ENABLE_PROF
#error "mos_prof_selftest requires -DMOS_ENABLE_PROF=1"
#endif

enum {
    SIG_FAST = 1u,
    SIG_SLOW = 2u
};

enum {
    S_TOP = 0u,
    S_ACTIVE,
    S_COUNT
};

typedef struct {
    mos_ao_t ao;
    uint32_t burn_cycles; /* handler 内推进假时钟的 cycle 数 */
} prof_demo_t;

static uint32_t s_cycles;
static uint32_t s_cycles_per_us = 10u;
static uint32_t s_overrun_hook_count;
static mos_prof_sample_t s_last_overrun;

uint32_t mos_port_prof_now(void)
{
    return s_cycles;
}

uint32_t mos_port_prof_cycles_per_us(void)
{
    return s_cycles_per_us;
}

void mos_prof_on_overrun(const mos_prof_sample_t *sample)
{
    assert(sample != NULL);
    s_last_overrun = *sample;
    s_overrun_hook_count++;
}

#if !MOS_PORT_HAS_INLINE_CRIT
mos_crit_token_t mos_critical_enter_save(void)
{
    return (mos_crit_token_t)0u;
}

void mos_critical_exit_restore(mos_crit_token_t key)
{
    (void)key;
}
#endif

void mos_idle_hook(void)
{
}

void mos_progress_hook(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
}

void mos_on_assert(const char *expr, const char *file, int line)
{
    fprintf(stderr, "ASSERT %s %s:%d\n", expr, file, line);
    abort();
}

void mos_trace_post(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
}

void mos_trace_dispatch(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
}

void mos_trace_entry(const mos_ao_t *ao, uint8_t state)
{
    (void)ao;
    (void)state;
}

void mos_trace_exit(const mos_ao_t *ao, uint8_t state)
{
    (void)ao;
    (void)state;
}

void mos_trace_transition(const mos_ao_t *ao, uint8_t from, uint8_t to)
{
    (void)ao;
    (void)from;
    (void)to;
}

static mos_evt_rc_t active_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    prof_demo_t *ctx = (prof_demo_t *)ao->user;

    (void)evt;
    if(ctx->burn_cycles != 0u)
    {
        s_cycles += ctx->burn_cycles;
    }
    return MOS_EVT_OK;
}

static mos_evt_rc_t top_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

static const mos_state_t s_states[S_COUNT] = {
    [S_TOP] = MOS_STATE(MOS_STATE_NONE, top_handler),
    [S_ACTIVE] = MOS_STATE(S_TOP, active_handler)
};

static void setup(prof_demo_t *ctx, mos_evt_t *queue, uint8_t qsize)
{
    memset(ctx, 0, sizeof(*ctx));
    s_cycles = 0u;
    s_overrun_hook_count = 0u;
    memset(&s_last_overrun, 0, sizeof(s_last_overrun));
    assert(mos_init());
    assert(mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "prof",
        .user = ctx,
        .queue_buf = queue,
        .queue_size = qsize,
        .states = s_states,
        .state_count = S_COUNT,
        .initial = S_ACTIVE,
        .prio = 3u
    }));
    assert(mos_start());
    test_drain();
    /* 丢掉启动期 ENTRY/INIT 的计量，只断言后续业务事件。 */
    mos_prof_reset();
    s_overrun_hook_count = 0u;
    memset(&s_last_overrun, 0, sizeof(s_last_overrun));
}

static void test_aggregate_fast(void)
{
    prof_demo_t ctx;
    mos_evt_t queue[4];
    mos_prof_ao_stats_t stats[MOS_MAX_AO + 1u];
    mos_sched_status_t hold;

    setup(&ctx, queue, 4u);
    mos_prof_set_threshold_us(0u); /* 只聚合 */
    ctx.burn_cycles = 50u;         /* 50/10 = 5 us */

    hold = test_hold();
    assert(mos_post(&ctx.ao, SIG_FAST, 0u, NULL));
    test_flush(hold);

    mos_prof_ao_snapshot(stats);
    assert(stats[3].count == 1u);
    assert(stats[3].sum_us == 5u);
    assert(stats[3].max_us == 5u);
    assert(stats[3].max_sig == SIG_FAST);
    assert(s_overrun_hook_count == 0u);
    assert(mos_prof_overrun_copy(NULL, 1u) == 0u);
}

static void test_overrun_ring_and_hook(void)
{
    prof_demo_t ctx;
    mos_evt_t queue[4];
    mos_prof_sample_t samples[4];
    mos_prof_ao_stats_t stats[MOS_MAX_AO + 1u];
    mos_sched_status_t hold;
    uint8_t n;

    setup(&ctx, queue, 4u);
    mos_prof_set_threshold_us(10u);
    assert(mos_prof_get_threshold_us() == 10u);

    ctx.burn_cycles = 200u; /* 20 us */
    hold = test_hold();
    assert(mos_post(&ctx.ao, SIG_SLOW, 0u, NULL));
    test_flush(hold);

    assert(s_overrun_hook_count == 1u);
    assert(s_last_overrun.ao == 3u);
    assert(s_last_overrun.sig == SIG_SLOW);
    assert(s_last_overrun.us == 20u);

    n = mos_prof_overrun_copy(samples, 4u);
    assert(n == 1u);
    assert(samples[0].ao == 3u);
    assert(samples[0].sig == SIG_SLOW);
    assert(samples[0].us == 20u);

    mos_prof_ao_snapshot(stats);
    assert(stats[3].count == 1u);
    assert(stats[3].max_us == 20u);
    assert(stats[3].max_sig == SIG_SLOW);
}

static void test_threshold_zero_skips_ring(void)
{
    prof_demo_t ctx;
    mos_evt_t queue[4];
    mos_prof_sample_t samples[2];
    mos_sched_status_t hold;

    setup(&ctx, queue, 4u);
    mos_prof_set_threshold_us(0u);
    ctx.burn_cycles = 5000u;

    hold = test_hold();
    assert(mos_post(&ctx.ao, SIG_SLOW, 0u, NULL));
    test_flush(hold);

    assert(s_overrun_hook_count == 0u);
    assert(mos_prof_overrun_copy(samples, 2u) == 0u);
}

#if MOS_SHELL_ENABLE_PROF
static char s_shell_out[2048];
static uint16_t s_shell_out_len;

static void shell_capture(const uint8_t *data, uint16_t len)
{
    uint16_t i;

    for(i = 0u; (i < len) && (s_shell_out_len + 1u < sizeof(s_shell_out)); i++)
    {
        s_shell_out[s_shell_out_len++] = (char)data[i];
    }
    s_shell_out[s_shell_out_len] = '\0';
}

static void test_shell_prof_cmds(void)
{
    prof_demo_t ctx;
    mos_evt_t queue[4];
    mos_shell_t shell;
    mos_sched_status_t hold;

    setup(&ctx, queue, 4u);
    mos_prof_set_threshold_us(10u);
    ctx.burn_cycles = 200u;
    hold = test_hold();
    assert(mos_post(&ctx.ao, SIG_SLOW, 0u, NULL));
    test_flush(hold);

    s_shell_out_len = 0u;
    s_shell_out[0] = '\0';
    assert(mos_shell_init(&shell, shell_capture));
    assert(mos_shell_exec_line(&shell, "prof"));
    assert(strstr(s_shell_out, "threshold_us=10") != NULL);
    assert(strstr(s_shell_out, "name=prof") != NULL);
    assert(strstr(s_shell_out, "max_us=20") != NULL);

    s_shell_out_len = 0u;
    s_shell_out[0] = '\0';
    assert(mos_shell_exec_line(&shell, "prof overrun"));
    assert(strstr(s_shell_out, "overrun_count=1") != NULL);
    assert(strstr(s_shell_out, "us=20") != NULL);

    s_shell_out_len = 0u;
    s_shell_out[0] = '\0';
    assert(mos_shell_exec_line(&shell, "prof threshold 50"));
    assert(strstr(s_shell_out, "threshold_us=50") != NULL);
    assert(mos_prof_get_threshold_us() == 50u);

    s_shell_out_len = 0u;
    s_shell_out[0] = '\0';
    assert(mos_shell_exec_line(&shell, "prof reset"));
    assert(strstr(s_shell_out, "prof reset") != NULL);
}
#endif

int main(void)
{
    test_aggregate_fast();
    test_overrun_ring_and_hook();
    test_threshold_zero_skips_ring();
#if MOS_SHELL_ENABLE_PROF
    test_shell_prof_cmds();
#endif
    puts("PASS mos_prof_selftest");
    return 0;
}
