/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* Modbus 主站模板 + mos_modbus 联调（COOP/PREEMPT 共用）。
 *   gcc -std=c99 -Wall -Wextra -Werror -I . -I tests -I ../mos_common \
 *       -DMOS_KERNEL=MOS_KERNEL_COOP -DMOS_ENABLE_TRACE=0 \
 *       mos_core.c mos_hsm.c mos_coop.c mos_preempt.c \
 *       ../mos_common/mos_modbus.c ../mos_common/mos_crc.c \
 *       tests/mos_modbus_master_selftest.c -o mos_modbus_master_selftest.exe
 */
#include "mos.h"
#include "mos_test_util.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum
{
    SIG_FILL = 0x40u
};

static bool s_fill_next_post;
static mos_ao_t *s_fill_ao;
static uint32_t s_hw_stop_tx_count;
#include "../templates/mos_modbus_master_template.h"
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
    s_hw_stop_tx_count++;
}
static uint8_t (*s_real_ao_state)(const mos_ao_t *ao) = mos_ao_state;
static uint8_t s_test_critical_depth;
static bool s_claim_injection_armed;
static bool s_claim_injection_pending;
static void (*s_claim_injection)(void);
static bool test_mos_post(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr);
static uint8_t test_mos_ao_state(const mos_ao_t *ao);
static mos_crit_token_t test_critical_enter_save(void);
static void test_critical_exit_restore(mos_crit_token_t key);
#define mos_post test_mos_post
#define mos_ao_state test_mos_ao_state
#define mos_critical_enter_save test_critical_enter_save
#define mos_critical_exit_restore test_critical_exit_restore
#include "../templates/mos_modbus_master_template.c"
#undef mos_post
#undef mos_ao_state
#undef mos_critical_enter_save
#undef mos_critical_exit_restore

static uint8_t test_mos_ao_state(const mos_ao_t *ao)
{
    uint8_t state = s_real_ao_state(ao);

    if(s_claim_injection_armed)
    {
        s_claim_injection_armed = false;
        if(s_test_critical_depth != 0u)
        {
            s_claim_injection_pending = true;
        }
        else if(s_claim_injection != NULL)
        {
            s_claim_injection();
        }
    }
    return state;
}

static mos_crit_token_t test_critical_enter_save(void)
{
    mos_crit_token_t key = (mos_crit_token_t)s_test_critical_depth;
    s_test_critical_depth++;
    return key;
}

static void test_critical_exit_restore(mos_crit_token_t key)
{
    s_test_critical_depth = (uint8_t)key;
    if((s_test_critical_depth == 0u) && s_claim_injection_pending)
    {
        s_claim_injection_pending = false;
        if(s_claim_injection != NULL)
        {
            s_claim_injection();
        }
    }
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

static uint32_t s_assert_count;

void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    s_assert_count++;
}

void mos_idle_hook(void)
{
}

void mos_progress_hook(const mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
}

static bool test_mos_post(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr)
{
    if(s_fill_next_post && ao == s_fill_ao)
    {
        s_fill_next_post = false;
        if(!mos_post(ao, SIG_FILL, 0u, NULL))
        {
            return false;
        }
    }
    return mos_post(ao, sig, arg, ptr);
}

static bool test_init_master(mos_modbus_master_template_t *ctx,
                            mos_evt_t *queue, uint8_t qsize, uint8_t prio,
                            uint8_t addr, uint8_t retries, uint32_t rsp_ms,
                            uint32_t tx_ms)
{
#ifdef MOS_TIER2_BASELINE
    (void)tx_ms;
    return mos_modbus_master_template_init(ctx, queue, qsize, prio, addr,
                                           retries, rsp_ms);
#else
    assert(!mos_modbus_master_template_init(ctx, queue, qsize, prio, addr,
                                            retries, rsp_ms, 0u));
    return mos_modbus_master_template_init(ctx, queue, qsize, prio, addr,
                                           retries, rsp_ms, tx_ms);
#endif
}

static void isr_feed_adu(mos_modbus_master_template_t *ctx,
                         const uint8_t *adu, uint16_t len);

static mos_modbus_master_template_t *s_claim_ctx;
static bool s_competing_result;

static void test_competing_request(void)
{
    s_competing_result =
        mos_modbus_master_template_write_reg(s_claim_ctx, 0x55u, 0xCAFEu);
}

static bool test_request_claim_is_atomic(void)
{
    mos_modbus_master_template_t ctx;
    mos_evt_t queue[8];
    const uint16_t values[3] = { 0x1234u, 0x5678u, 0x9ABCu };
    bool first;

    if(!mos_init() ||
       !test_init_master(&ctx, queue, 8u, 5u, 1u, 0u, 100u, 200u) ||
       !mos_start())
    {
        return false;
    }
    s_claim_ctx = &ctx;
    s_competing_result = false;
    s_claim_injection = test_competing_request;
    s_claim_injection_armed = true;
    s_claim_injection_pending = false;
    first = mos_modbus_master_template_write_regs(&ctx, 0x10u, values, 3u);
    s_claim_injection = NULL;
    if(!first || s_competing_result || ctx.op != MBM_OP_WRITE_REGS ||
       ctx.req_addr != 0x10u || ctx.req_qty != 3u || !ctx.req_busy ||
       memcmp(ctx.values, values, sizeof(values)) != 0)
    {
        fprintf(stderr,
                "MM4 first=%u competing=%u op=%u addr=%u qty=%u busy=%u values=%u\n",
                (unsigned)first, (unsigned)s_competing_result,
                (unsigned)ctx.op, (unsigned)ctx.req_addr,
                (unsigned)ctx.req_qty, (unsigned)ctx.req_busy,
                (unsigned)ctx.values[0]);
        return false;
    }
    return true;
}

static bool test_rx_echo_is_dropped_while_tx(void)
{
    mos_modbus_master_template_t ctx;
    mos_evt_t queue[8];
    uint8_t response[16] = { 1u, 3u, 2u, 0x12u, 0x34u };
    uint16_t request_len;
    uint16_t response_len;
    uint16_t i;

    if(!mos_init() ||
       !test_init_master(&ctx, queue, 8u, 5u, 1u, 0u, 100u, 200u) ||
       !mos_start() ||
       !mos_modbus_master_template_read_holding(&ctx, 0u, 1u))
    {
        return false;
    }
    test_drain();
    request_len = ctx.tx_len;
    mos_isr_enter();
    for(i = 0u; i < request_len; i++)
    {
        if(mos_modbus_master_template_rx_byte_isr(&ctx, ctx.tx_buf[i]))
        {
            mos_isr_exit();
            return false;
        }
    }
    mos_isr_exit();
    if(ctx.rx_len != 0u)
    {
        return false;
    }
    mos_isr_enter();
    if(!mos_modbus_master_template_tx_done_isr(&ctx))
    {
        mos_isr_exit();
        return false;
    }
    mos_isr_exit();
    test_drain();
    response_len = mos_modbus_adu_append_crc(response, 5u, sizeof(response));
    isr_feed_adu(&ctx, response, response_len);
    test_drain();
    if(!ctx.response_ready || ctx.last_error != MBM_ERR_NONE)
    {
        fprintf(stderr, "MM3 error=%u ready=%u rx_len=%u\n",
                (unsigned)ctx.last_error, (unsigned)ctx.response_ready,
                (unsigned)ctx.rx_len);
        return false;
    }
    return true;
}

static bool test_stale_tx_done_is_ignored_after_timeout(void)
{
    mos_modbus_master_template_t ctx;
    mos_evt_t queue[8];
    mos_sched_status_t hold;

    if(!mos_init() ||
       !test_init_master(&ctx, queue, 8u, 5u, 1u, 1u, 100u, 10u) ||
       !mos_start() ||
       !mos_modbus_master_template_read_holding(&ctx, 0u, 1u))
    {
        return false;
    }
    test_drain();
    hold = test_hold();
    mos_tick_advance(10u);
    mos_isr_enter();
    if(!mos_modbus_master_template_tx_done_isr(&ctx))
    {
        mos_isr_exit();
        return false;
    }
    mos_isr_exit();
    test_flush(hold);
    if(mos_ao_state(&ctx.ao) != MBM_S_TX_BUSY || ctx.timeout_count != 1u)
    {
        fprintf(stderr, "MM4_SEQ state=%u timeout=%lu\n",
                (unsigned)mos_ao_state(&ctx.ao),
                (unsigned long)ctx.timeout_count);
        return false;
    }
    mos_isr_enter();
    if(!mos_modbus_master_template_tx_done_isr(&ctx))
    {
        mos_isr_exit();
        return false;
    }
    mos_isr_exit();
    test_drain();
    return mos_ao_state(&ctx.ao) == MBM_S_WAIT_RSP;
}

static void isr_feed_adu(mos_modbus_master_template_t *ctx, const uint8_t *adu,
                         uint16_t len)
{
    uint16_t i;
    mos_isr_enter();
    for(i = 0u; i < len; i++)
    {
        if(!mos_modbus_master_template_rx_byte_isr(ctx, adu[i]))
        {
            mos_isr_exit();
            return;
        }
    }
    (void)mos_modbus_master_template_gap_timeout_isr(ctx);
    mos_isr_exit();
}

static int fail(const char *msg)
{
    fputs(msg, stderr);
    fputc('\n', stderr);
    return 1;
}

static bool setup_timer_test(mos_modbus_master_template_t *ctx, mos_evt_t *queue,
                             uint8_t qsize, uint8_t max_retry)
{
    s_assert_count = 0u;
    s_fill_next_post = false;
    s_fill_ao = NULL;
    s_hw_stop_tx_count = 0u;
    return mos_init() &&
           test_init_master(ctx, queue, qsize, 5u, 1u, max_retry, 5u, 5u) &&
           mos_start();
}

static bool fill_timers(mos_modbus_master_template_t *ctx, uint16_t count)
{
    mos_timer_id_t timer;
    uint16_t i;

    for(i = 0u; i < count; i++)
    {
        timer = mos_post_later(&ctx->ao, MOS_MAX_DELAY_MS, SIG_FILL, i, NULL);
        if(timer == 0u)
        {
            return false;
        }
    }
    return true;
}

static bool test_exhausted_initial_timer(void)
{
    mos_modbus_master_template_t ctx;
    mos_evt_t queue[1];
    mos_sched_status_t hold;

    if(!setup_timer_test(&ctx, queue, 1u, 1u) ||
       !fill_timers(&ctx, MOS_MAX_TIMERS))
    {
        return false;
    }
    hold = test_hold();
    if(!mos_modbus_master_template_read_holding(&ctx, 0u, 1u))
    {
        return false;
    }
    s_fill_ao = &ctx.ao;
    s_fill_next_post = true;
    test_flush(hold);
    if(s_assert_count == 0u && mos_ao_state(&ctx.ao) == MBM_S_IDLE &&
       ctx.last_error == MBM_ERR_TIMEOUT && ctx.timeout_count == 1u &&
       ctx.timer_fail_count == 1u && !ctx.dir_tx)
    {
        return true;
    }
    fprintf(stderr, "MS3_REQ assert=%lu state=%u error=%u timeout=%lu timer_fail=%lu dir_tx=%u\n",
            (unsigned long)s_assert_count, (unsigned)mos_ao_state(&ctx.ao),
            (unsigned)ctx.last_error, (unsigned long)ctx.timeout_count,
            (unsigned long)ctx.timer_fail_count, (unsigned)ctx.dir_tx);
    return false;
}

static bool test_exhausted_retry_timer(void)
{
    mos_modbus_master_template_t ctx;
    mos_evt_t queue[1];
    mos_sched_status_t hold;

    if(!setup_timer_test(&ctx, queue, 1u, 1u) ||
       !mos_modbus_master_template_read_holding(&ctx, 0u, 1u))
    {
        return false;
    }
    test_drain();
    if(mos_timer_active_count() != 1u ||
       !fill_timers(&ctx, (uint16_t)(MOS_MAX_TIMERS - 1u)))
    {
        return false;
    }
    hold = test_hold();
    mos_tick_advance(5u);
    if(mos_timer_active_count() != MOS_MAX_TIMERS - 1u ||
       mos_post_later(&ctx.ao, MOS_MAX_DELAY_MS, SIG_FILL, 0u, NULL) == 0u)
    {
        return false;
    }
    s_fill_ao = &ctx.ao;
    s_fill_next_post = true;
    test_flush(hold);
    if(s_assert_count == 0u && mos_ao_state(&ctx.ao) == MBM_S_IDLE &&
       ctx.last_error == MBM_ERR_TIMEOUT && ctx.timeout_count >= 1u &&
       ctx.retry_left == 0u && !ctx.dir_tx &&
       mos_timer_active_count() == MOS_MAX_TIMERS)
    {
        return true;
    }
    fprintf(stderr, "MS3_RETRY assert=%lu state=%u error=%u timeout=%lu retry=%u timer_fail=%lu dir_tx=%u timers=%u\n",
            (unsigned long)s_assert_count, (unsigned)mos_ao_state(&ctx.ao),
            (unsigned)ctx.last_error, (unsigned long)ctx.timeout_count,
            (unsigned)ctx.retry_left, (unsigned long)ctx.timer_fail_count,
            (unsigned)ctx.dir_tx, (unsigned)mos_timer_active_count());
    return false;
}

static bool test_exhausted_response_timer(void)
{
    mos_modbus_master_template_t ctx;
    mos_evt_t queue[1];
    mos_timer_id_t timer;
    mos_sched_status_t hold;

    if(!setup_timer_test(&ctx, queue, 1u, 0u) ||
       !mos_modbus_master_template_read_holding(&ctx, 0u, 1u))
    {
        return false;
    }
    test_drain();
    timer = ctx.rsp_timer;
    if(timer == 0u || !mos_time_cancel(timer))
    {
        return false;
    }
    ctx.rsp_timer = 0u;
    if(!fill_timers(&ctx, MOS_MAX_TIMERS))
    {
        return false;
    }
    hold = test_hold();
    s_fill_ao = &ctx.ao;
    s_fill_next_post = true;
    mos_isr_enter();
    if(!mos_modbus_master_template_tx_done_isr(&ctx))
    {
        mos_isr_exit();
        return false;
    }
    mos_isr_exit();
    test_flush(hold);
    if(s_assert_count == 0u && mos_ao_state(&ctx.ao) == MBM_S_IDLE &&
       ctx.last_error == MBM_ERR_TIMEOUT && ctx.timeout_count == 1u &&
       ctx.timer_fail_count == 1u && !ctx.dir_tx &&
       s_hw_stop_tx_count == 1u)
    {
        return true;
    }
    fprintf(stderr, "MS3_RSP assert=%lu state=%u error=%u timeout=%lu timer_fail=%lu stop_tx=%lu dir_tx=%u\n",
            (unsigned long)s_assert_count, (unsigned)mos_ao_state(&ctx.ao),
            (unsigned)ctx.last_error, (unsigned long)ctx.timeout_count,
            (unsigned long)ctx.timer_fail_count,
            (unsigned long)s_hw_stop_tx_count, (unsigned)ctx.dir_tx);
    return false;
}

static bool test_tx_timeout_stops_hardware(void)
{
    mos_modbus_master_template_t ctx;
    mos_evt_t queue[8];

    if(!setup_timer_test(&ctx, queue, 8u, 0u) ||
       !mos_modbus_master_template_read_holding(&ctx, 0u, 1u))
    {
        return false;
    }
    test_drain();
    mos_tick_advance(5u);
    test_drain();
    if(mos_ao_state(&ctx.ao) != MBM_S_IDLE ||
       s_hw_stop_tx_count != 1u || ctx.dir_tx || ctx.timeout_count != 1u)
    {
        fprintf(stderr, "MS1 state=%u stop_tx=%lu dir_tx=%u timeout=%lu\n",
                (unsigned)mos_ao_state(&ctx.ao),
                (unsigned long)s_hw_stop_tx_count, (unsigned)ctx.dir_tx,
                (unsigned long)ctx.timeout_count);
        return false;
    }
    return true;
}

static bool test_rx_overflow_stops_tx(void)
{
    mos_modbus_master_template_t ctx;
    mos_evt_t queue[8];

    if(!setup_timer_test(&ctx, queue, 8u, 0u) ||
       !mos_modbus_master_template_read_holding(&ctx, 0u, 1u))
    {
        return false;
    }
    test_drain();
    assert(mos_ao_state(&ctx.ao) == MBM_S_TX_BUSY);
    assert(mos_post(&ctx.ao, MBM_EVT_RX_OVERFLOW, 0u, NULL));
    test_drain();
    if(mos_ao_state(&ctx.ao) != MBM_S_IDLE ||
       s_hw_stop_tx_count != 1u || ctx.dir_tx)
    {
        fprintf(stderr, "MM2 state=%u stop_tx=%lu dir_tx=%u overflow=%lu\n",
                (unsigned)mos_ao_state(&ctx.ao),
                (unsigned long)s_hw_stop_tx_count, (unsigned)ctx.dir_tx,
                (unsigned long)ctx.overflow_count);
        return false;
    }
    return true;
}

static bool test_long_tx_uses_separate_timeout(void)
{
    mos_modbus_master_template_t ctx;
    mos_evt_t queue[8];
    uint16_t values[64];
    uint8_t rsp[16] = { 1u, 0x10u, 0u, 0x20u, 0u, 0x40u };
    uint16_t rsp_len;
    uint16_t i;
    mos_sched_status_t hold;

    if(!mos_init() ||
       !test_init_master(&ctx, queue, 8u, 5u, 1u, 0u, 100u, 200u) ||
       !mos_start())
    {
        return false;
    }
    for(i = 0u; i < 64u; i++)
    {
        values[i] = i;
    }
    if(!mos_modbus_master_template_write_regs(&ctx, 0x20u, values, 64u))
    {
        return false;
    }
    test_drain();
    if(ctx.tx_len != 137u || mos_ao_state(&ctx.ao) != MBM_S_TX_BUSY)
    {
        return false;
    }
    hold = test_hold();
    mos_tick_advance(143u);
    mos_isr_enter();
    if(!mos_modbus_master_template_tx_done_isr(&ctx))
    {
        mos_isr_exit();
        return false;
    }
    mos_isr_exit();
    test_flush(hold);
    if(mos_ao_state(&ctx.ao) != MBM_S_WAIT_RSP || ctx.timeout_count != 0u)
    {
        fprintf(stderr, "MM1 tx_len=%u state=%u error=%u timeout=%lu\n",
                (unsigned)ctx.tx_len, (unsigned)mos_ao_state(&ctx.ao),
                (unsigned)ctx.last_error, (unsigned long)ctx.timeout_count);
        return false;
    }
    rsp_len = mos_modbus_adu_append_crc(rsp, 6u, sizeof(rsp));
    isr_feed_adu(&ctx, rsp, rsp_len);
    test_drain();
    if(!ctx.response_ready || ctx.last_error != MBM_ERR_NONE ||
       ctx.timeout_count != 0u)
    {
        fprintf(stderr, "MM1 response_ready=%u error=%u timeout=%lu\n",
                (unsigned)ctx.response_ready, (unsigned)ctx.last_error,
                (unsigned long)ctx.timeout_count);
        return false;
    }
    return true;
}

int main(int argc, char **argv)
{
    mos_modbus_master_template_t ctx;
    mos_evt_t queue[8];
    uint16_t regs[4];
    uint16_t qty = 0u;
    uint16_t rsp_len;
    uint8_t adu_out[MOS_MODBUS_ADU_MAX];
    uint16_t adu_len = 0u;
    uint32_t crc_before;
    static const uint16_t wr_vals[] = { 0x1111u, 0x2222u };

    if(argc == 2)
    {
        bool passed = false;

        if(strcmp(argv[1], "MS3_REQ") == 0)
        {
            passed = test_exhausted_initial_timer();
        }
        else if(strcmp(argv[1], "MS3_RETRY") == 0)
        {
            passed = test_exhausted_retry_timer();
        }
        else if(strcmp(argv[1], "MS3_RSP") == 0)
        {
            passed = test_exhausted_response_timer();
        }
        else if(strcmp(argv[1], "MS1") == 0)
        {
            passed = test_tx_timeout_stops_hardware();
        }
        else if(strcmp(argv[1], "MM2") == 0)
        {
            passed = test_rx_overflow_stops_tx();
        }
        else if(strcmp(argv[1], "MM1") == 0)
        {
            passed = test_long_tx_uses_separate_timeout();
        }
        else if(strcmp(argv[1], "MM3") == 0)
        {
            passed = test_rx_echo_is_dropped_while_tx();
        }
        else if(strcmp(argv[1], "MM4") == 0)
        {
            passed = test_request_claim_is_atomic();
        }
        else if(strcmp(argv[1], "MM2_SEQ") == 0)
        {
            passed = test_stale_tx_done_is_ignored_after_timeout();
        }
        if(!passed)
        {
            return fail(argv[1]);
        }
        puts("PASS mos_modbus_master_selftest");
        return 0;
    }

    if(!mos_init() ||
       !test_init_master(&ctx, queue, 8u, 5u, 1u, 1u, 50u, 200u) ||
       !mos_start())
    {
        return fail("init");
    }

    /* --- 读保持寄存器；COOP 下第二次请求须被 busy 挡住 --- */
    if(!mos_modbus_master_template_read_holding(&ctx, 0x0010u, 2u))
    {
        return fail("read_holding post");
    }
    if(mos_modbus_master_template_write_reg(&ctx, 0x0001u, 1u) ||
       mos_modbus_master_template_last_error(&ctx) != MBM_ERR_BUSY ||
       ctx.op != MBM_OP_READ_HOLDING)
    {
        return fail("req slot reserved");
    }
    test_drain();
    if(ctx.tx_len != 8u || !mos_modbus_adu_check_crc(ctx.tx_buf, ctx.tx_len))
    {
        return fail("read tx adu");
    }
    mos_isr_enter();
    if(!mos_modbus_master_template_tx_done_isr(&ctx))
    {
        mos_isr_exit();
        return fail("tx_done");
    }
    mos_isr_exit();
    test_drain();

    {
        uint8_t body[16] = { 1u, 0x03u, 4u, 0x12u, 0x34u, 0x56u, 0x78u };
        rsp_len = mos_modbus_adu_append_crc(body, 7u, sizeof(body));
        isr_feed_adu(&ctx, body, rsp_len);
    }
    test_drain();
    /* 未 take 前不得开下一笔，避免冲掉未读结果 */
    if(mos_modbus_master_template_write_reg(&ctx, 0x0001u, 1u) ||
       mos_modbus_master_template_last_error(&ctx) != MBM_ERR_BUSY)
    {
        return fail("response slot reserved");
    }
    if(!mos_modbus_master_template_take_regs(&ctx, regs, 4u, &qty) ||
       qty != 2u || regs[0] != 0x1234u || regs[1] != 0x5678u)
    {
        return fail("read take_regs");
    }

    /* --- 写单寄存器 --- */
    if(!mos_modbus_master_template_write_reg(&ctx, 0x0005u, 0x00ABu))
    {
        return fail("write_reg post");
    }
    test_drain();
    mos_isr_enter();
    (void)mos_modbus_master_template_tx_done_isr(&ctx);
    mos_isr_exit();
    test_drain();
    {
        uint8_t body[16];
        uint16_t n = mos_modbus_build_write_reg(body, sizeof(body), 1u, 0x0005u,
                                                0x00ABu);
        isr_feed_adu(&ctx, body, n);
    }
    test_drain();
    if(!mos_modbus_master_template_take_regs(&ctx, regs, 4u, &qty) || qty != 0u)
    {
        return fail("write_reg take");
    }

    /* --- 写多 + take_adu --- */
    if(!mos_modbus_master_template_write_regs(&ctx, 0x0010u, wr_vals, 2u))
    {
        return fail("write_regs post");
    }
    test_drain();
    mos_isr_enter();
    (void)mos_modbus_master_template_tx_done_isr(&ctx);
    mos_isr_exit();
    test_drain();
    {
        uint8_t body[16] = { 1u, 0x10u, 0u, 0x10u, 0u, 2u };
        rsp_len = mos_modbus_adu_append_crc(body, 6u, sizeof(body));
        isr_feed_adu(&ctx, body, rsp_len);
    }
    test_drain();
    if(!mos_modbus_master_template_take_adu(&ctx, adu_out, sizeof(adu_out),
                                            &adu_len) ||
       adu_len != 8u || !mos_modbus_adu_check_crc(adu_out, adu_len))
    {
        return fail("write_regs take_adu");
    }

    /* --- CRC 错：max_retry=1 → 重试一次后仍失败回 IDLE --- */
    ctx.max_retry = 1u;
    crc_before = ctx.crc_error_count;
    if(!mos_modbus_master_template_read_holding(&ctx, 0u, 1u))
    {
        return fail("crc read post");
    }
    test_drain();
    mos_isr_enter();
    (void)mos_modbus_master_template_tx_done_isr(&ctx);
    mos_isr_exit();
    test_drain();
    {
        uint8_t body[16] = { 1u, 0x03u, 2u, 0x00u, 0x01u, 0xFFu, 0xFFu };
        isr_feed_adu(&ctx, body, 7u);
    }
    test_drain();
    mos_isr_enter();
    (void)mos_modbus_master_template_tx_done_isr(&ctx);
    mos_isr_exit();
    test_drain();
    {
        uint8_t body[16] = { 1u, 0x03u, 2u, 0x00u, 0x01u, 0xFFu, 0xFFu };
        isr_feed_adu(&ctx, body, 7u);
    }
    test_drain();
    if(ctx.crc_error_count < crc_before + 2u ||
       mos_modbus_master_template_last_error(&ctx) != MBM_ERR_CRC ||
       mos_ao_state(&ctx.ao) != MBM_S_IDLE)
    {
        return fail("crc retry/fail");
    }

    /* --- 超时：无响应，max_retry=0 --- */
    ctx.max_retry = 0u;
    ctx.rsp_timeout_ms = 5u;
    if(!mos_modbus_master_template_read_input(&ctx, 0u, 1u))
    {
        return fail("timeout read post");
    }
    test_drain();
    mos_isr_enter();
    (void)mos_modbus_master_template_tx_done_isr(&ctx);
    mos_isr_exit();
    test_drain();
    mos_tick_advance(5u);
    test_drain();
    if(mos_modbus_master_template_last_error(&ctx) != MBM_ERR_TIMEOUT ||
       ctx.timeout_count == 0u || mos_ao_state(&ctx.ao) != MBM_S_IDLE)
    {
        return fail("timeout path");
    }

    if(ctx.ok_count < 3u)
    {
        return fail("ok_count");
    }

    if(!test_exhausted_initial_timer())
    {
        return fail("initial timer exhaustion");
    }
    if(!test_exhausted_retry_timer())
    {
        return fail("retry timer exhaustion");
    }
    if(!test_exhausted_response_timer())
    {
        return fail("response timer exhaustion");
    }
    if(!test_tx_timeout_stops_hardware() || !test_rx_overflow_stops_tx() ||
       !test_long_tx_uses_separate_timeout())
    {
        return fail("tier 2 master timeouts");
    }
    if(!test_rx_echo_is_dropped_while_tx() ||
       !test_request_claim_is_atomic() ||
       !test_stale_tx_done_is_ignored_after_timeout())
    {
        return fail("tier 3 master regressions");
    }

    puts("PASS mos_modbus_master_selftest");
    return 0;
}
