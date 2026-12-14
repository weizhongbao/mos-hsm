/* SPDX-License-Identifier: MIT */
/* Modbus 从站模板联调。
 *   gcc -std=c99 -Wall -Wextra -Werror -I . -I tests -I ../mos_common \
 *       -DMOS_KERNEL=MOS_KERNEL_COOP -DMOS_ENABLE_TRACE=0 \
 *       mos_core.c mos_hsm.c mos_coop.c mos_preempt.c \
 *       ../mos_common/mos_modbus.c ../mos_common/mos_crc.c \
 *       tests/mos_modbus_slave_selftest.c -o mos_modbus_slave_selftest.exe
 */
#include "mos.h"
#include "mos_test_util.h"

#include <stdio.h>
#include <string.h>

enum
{
    SIG_FILL = 0x40u
};

static bool s_fill_next_post;
static mos_ao_t *s_fill_ao;
static uint32_t s_hw_stop_tx_count;
static bool test_mos_post(mos_ao_t *ao, mos_sig_t sig, uint32_t arg, void *ptr);
#include "../templates/mos_modbus_slave_template.h"
void mos_modbus_slave_template_port_dir_tx(mos_modbus_slave_template_t *ctx)
{
    (void)ctx;
}
void mos_modbus_slave_template_port_dir_rx(mos_modbus_slave_template_t *ctx)
{
    (void)ctx;
}
void mos_modbus_slave_template_port_send(mos_modbus_slave_template_t *ctx,
                                         const uint8_t *data, uint16_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
}
void mos_modbus_slave_template_port_stop_tx(mos_modbus_slave_template_t *ctx)
{
    (void)ctx;
    s_hw_stop_tx_count++;
}
#define mos_post test_mos_post
#include "../templates/mos_modbus_slave_template.c"
#undef mos_post

static mos_modbus_slave_template_t *s_replay_ctx;
static uint8_t s_replay_adu[MOS_MODBUS_ADU_MAX];
static uint16_t s_replay_len;
static bool s_replay_after_timeout;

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
    if(s_replay_after_timeout && (s_replay_ctx != NULL) &&
       (ao == &s_replay_ctx->ao) && (evt->sig == MBS_EVT_TX_TIMEOUT))
    {
        memcpy(s_replay_ctx->rx_buf, s_replay_adu, s_replay_len);
        s_replay_ctx->rx_len = s_replay_len;
        s_replay_ctx->rx_frame_pending = true;
        s_replay_after_timeout = false;
    }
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

typedef struct
{
    uint16_t holding[8];
} map_t;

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

static void isr_feed_adu(mos_modbus_slave_template_t *ctx, const uint8_t *adu,
                         uint16_t len)
{
    uint16_t i;

    mos_isr_enter();
    for(i = 0u; i < len; i++)
    {
        (void)mos_modbus_slave_template_rx_byte_isr(ctx, adu[i]);
    }
    (void)mos_modbus_slave_template_gap_timeout_isr(ctx);
    mos_isr_exit();
}

static int fail(const char *msg)
{
    fputs(msg, stderr);
    fputc('\n', stderr);
    return 1;
}

static int test_exhausted_timer_does_not_enter_tx(void)
{
    mos_modbus_slave_template_t ctx;
    mos_evt_t queue[1];
    mos_timer_id_t timers[MOS_MAX_TIMERS];
    map_t map;
    mos_modbus_slave_handlers_t h;
    uint8_t req[32];
    uint16_t req_len;
    uint16_t i;
    mos_sched_status_t hold;

    memset(&map, 0, sizeof(map));
    memset(&h, 0, sizeof(h));
    h.read_holding = cb_read_holding;
    h.write_holding = cb_write_holding;
    s_assert_count = 0u;
    s_fill_next_post = false;
    s_fill_ao = NULL;

    if(!mos_init() ||
       !mos_modbus_slave_template_init(&ctx, queue, 1u, 5u, 1u, &h, &map, 5u) ||
       !mos_start())
    {
        return fail("timer exhaustion init");
    }
    for(i = 0u; i < MOS_MAX_TIMERS; i++)
    {
        timers[i] = mos_post_later(&ctx.ao, MOS_MAX_DELAY_MS, SIG_FILL, i, NULL);
        if(timers[i] == 0u)
        {
            return fail("timer exhaustion fill");
        }
    }
    req_len = mos_modbus_build_read_regs(req, sizeof(req), 1u,
                                         MOS_MODBUS_FC_READ_HOLDING, 0u, 1u);
    hold = test_hold();
    isr_feed_adu(&ctx, req, req_len);
    s_fill_ao = &ctx.ao;
    s_fill_next_post = true;
    test_flush(hold);
    if(s_assert_count == 0u && mos_ao_state(&ctx.ao) == MBS_S_IDLE &&
       ctx.tx_timeout_count == 1u && !ctx.dir_tx &&
       ctx.timer_fail_count == 1u &&
       mos_timer_active_count() == MOS_MAX_TIMERS)
    {
        return 0;
    }
    fprintf(stderr, "MS3_SLAVE assert=%lu state=%u timeout=%lu timer_fail=%lu dir_tx=%u timers=%u\n",
            (unsigned long)s_assert_count, (unsigned)mos_ao_state(&ctx.ao),
            (unsigned long)ctx.tx_timeout_count,
            (unsigned long)ctx.timer_fail_count, (unsigned)ctx.dir_tx,
            (unsigned)mos_timer_active_count());
    return fail("timer exhaustion handling");
}

static bool test_tx_timeout_stops_hardware(void)
{
    mos_modbus_slave_template_t ctx;
    mos_evt_t queue[8];
    map_t map;
    mos_modbus_slave_handlers_t h;
    uint8_t req[16];
    uint16_t req_len;
    uint32_t stop_before;

    memset(&map, 0, sizeof(map));
    memset(&h, 0, sizeof(h));
    h.read_holding = cb_read_holding;
    h.write_holding = cb_write_holding;
    s_hw_stop_tx_count = 0u;
    if(!mos_init() ||
       !mos_modbus_slave_template_init(&ctx, queue, 8u, 5u, 1u,
                                      &h, &map, 5u) ||
       !mos_start())
    {
        return false;
    }
    s_hw_stop_tx_count = 0u;
    req_len = mos_modbus_build_read_regs(req, sizeof(req), 1u,
                                         MOS_MODBUS_FC_READ_HOLDING, 0u, 1u);
    isr_feed_adu(&ctx, req, req_len);
    test_drain();
    if(mos_ao_state(&ctx.ao) != MBS_S_TX_BUSY || !ctx.dir_tx)
    {
        return false;
    }
    stop_before = s_hw_stop_tx_count;
    mos_tick_advance(5u);
    test_drain();
    return mos_ao_state(&ctx.ao) == MBS_S_IDLE && !ctx.dir_tx &&
           s_hw_stop_tx_count > stop_before && ctx.tx_timeout_count == 1u;
}

static bool test_stale_tx_done_does_not_complete_next_request(void)
{
    mos_modbus_slave_template_t ctx;
    mos_evt_t queue[8];
    map_t map;
    mos_modbus_slave_handlers_t h;
    uint8_t req[16];
    uint16_t req_len;
    mos_sched_status_t hold;

    memset(&map, 0, sizeof(map));
    memset(&h, 0, sizeof(h));
    h.read_holding = cb_read_holding;
    if(!mos_init() ||
       !mos_modbus_slave_template_init(&ctx, queue, 8u, 5u, 1u,
                                      &h, &map, 5u) ||
       !mos_start())
    {
        return false;
    }
    req_len = mos_modbus_build_read_regs(req, sizeof(req), 1u,
                                         MOS_MODBUS_FC_READ_HOLDING, 0u, 1u);
    isr_feed_adu(&ctx, req, req_len);
    test_drain();
    if(mos_ao_state(&ctx.ao) != MBS_S_TX_BUSY)
    {
        return false;
    }
    hold = test_hold();
    mos_tick_advance(5u);
    memcpy(s_replay_adu, req, req_len);
    s_replay_ctx = &ctx;
    s_replay_len = req_len;
    s_replay_after_timeout = true;
    ctx.rx_frame_pending = true;
    mos_isr_enter();
    if(!mos_post_isr(&ctx.ao, MBS_EVT_RX_FRAME, req_len, NULL) ||
       !mos_modbus_slave_template_tx_done_isr(&ctx))
    {
        mos_isr_exit();
        return false;
    }
    mos_isr_exit();
    test_flush(hold);
    if(mos_ao_state(&ctx.ao) != MBS_S_TX_BUSY || ctx.ok_count != 0u ||
       !ctx.dir_tx)
    {
        fprintf(stderr,
                "MS2_SEQ state=%u timeout=%lu ok=%lu dir=%u len=%u pending=%u replay=%u q=%u\n",
                (unsigned)mos_ao_state(&ctx.ao),
                (unsigned long)ctx.tx_timeout_count, (unsigned long)ctx.ok_count,
                (unsigned)ctx.dir_tx,
                (unsigned)ctx.rx_len, (unsigned)ctx.rx_frame_pending,
                (unsigned)s_replay_after_timeout, (unsigned)ctx.ao.queue.count);
        return false;
    }
    mos_isr_enter();
    if(!mos_modbus_slave_template_tx_done_isr(&ctx))
    {
        mos_isr_exit();
        return false;
    }
    mos_isr_exit();
    test_drain();
    return mos_ao_state(&ctx.ao) == MBS_S_IDLE && ctx.ok_count == 1u;
}

int main(int argc, char **argv)
{
    mos_modbus_slave_template_t ctx;
    mos_evt_t queue[8];
    map_t map;
    mos_modbus_slave_handlers_t h;
    uint8_t req[32];
    uint16_t req_len;
    uint16_t vals[2];
    uint16_t qty = 0u;
    uint8_t exc = 0u;

    if(argc == 2 && strcmp(argv[1], "MS1") == 0)
    {
        if(!test_tx_timeout_stops_hardware())
        {
            return fail("TX timeout did not stop hardware");
        }
        puts("PASS mos_modbus_slave_selftest");
        return 0;
    }
    if(argc == 2 && strcmp(argv[1], "MS2_SEQ") == 0)
    {
        if(!test_stale_tx_done_does_not_complete_next_request())
        {
            return fail("stale TX_DONE completed next request");
        }
        puts("PASS mos_modbus_slave_selftest");
        return 0;
    }
    if(argc != 1)
    {
        return fail("invalid selector");
    }

    memset(&map, 0, sizeof(map));
    map.holding[0] = 0xBEEFu;
    memset(&h, 0, sizeof(h));
    h.read_holding = cb_read_holding;
    h.write_holding = cb_write_holding;

    if(!mos_init() ||
       !mos_modbus_slave_template_init(&ctx, queue, 8u, 5u, 1u, &h, &map, 50u) ||
       !mos_start())
    {
        return fail("init");
    }

    req_len = mos_modbus_build_read_regs(req, sizeof(req), 1u,
                                         MOS_MODBUS_FC_READ_HOLDING, 0u, 1u);
    isr_feed_adu(&ctx, req, req_len);
    test_drain();
    if(ctx.tx_len == 0u || !ctx.dir_tx)
    {
        return fail("expect tx after read");
    }
    if(mos_modbus_parse_read_regs(ctx.tx_buf, ctx.tx_len, 1u, 0x03u, vals, 2u,
                                  &qty, &exc) != MOS_MODBUS_OK ||
       qty != 1u || vals[0] != 0xBEEFu)
    {
        return fail("read rsp");
    }

    mos_isr_enter();
    if(!mos_modbus_slave_template_tx_done_isr(&ctx))
    {
        mos_isr_exit();
        return fail("tx_done");
    }
    mos_isr_exit();
    test_drain();
    if(ctx.dir_tx)
    {
        return fail("back to rx");
    }

    /* 广播写：执行但不进入 TX */
    req_len = mos_modbus_build_write_reg(req, sizeof(req), 0u, 1u, 0x55AAu);
    isr_feed_adu(&ctx, req, req_len);
    test_drain();
    if(ctx.dir_tx || map.holding[1] != 0x55AAu)
    {
        return fail("broadcast write");
    }

    if(test_exhausted_timer_does_not_enter_tx() != 0)
    {
        return 1;
    }
    if(!test_tx_timeout_stops_hardware())
    {
        return fail("TX timeout did not stop hardware");
    }
    if(!test_stale_tx_done_does_not_complete_next_request())
    {
        return fail("stale TX_DONE completed next request");
    }

    printf("PASS mos_modbus_slave_selftest\n");
    return 0;
}
