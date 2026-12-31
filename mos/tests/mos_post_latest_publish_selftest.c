/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 最新值投递与尽力 publish 回归；COOP、PREEMPT 共用。
 *   gcc -std=c99 -Wall -Wextra -Werror -I . -DMOS_KERNEL=MOS_KERNEL_COOP \
 *       mos_core.c mos_hsm.c mos_coop.c mos_preempt.c tests/mos_post_latest_publish_selftest.c -o /tmp/mos_latest_publish_qv
 *   gcc -std=c99 -Wall -Wextra -Werror -I . -DMOS_KERNEL=MOS_KERNEL_PREEMPT \
 *       mos_core.c mos_hsm.c mos_coop.c mos_preempt.c tests/mos_post_latest_publish_selftest.c -o /tmp/mos_latest_publish_qk
 */
#include "mos.h"
#include "mos_internal.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum
{
    SIG_FILL = 1u,
    SIG_PUBLISH,
    SIG_LATEST_A,
    SIG_LATEST_B,
    SIG_LATEST_C,
    SIG_LATEST_X,
    SIG_LATEST_Y,
    SIG_LATEST_Z,
    TOPIC_BEST = 0u,
    TOPIC_EMPTY = 1u
};

typedef struct
{
    mos_ao_t aos[3];
    mos_evt_t queues[3][2];
    uint8_t order_prio[16];
    char order_kind[16];
    uint8_t order_count;
    uint8_t overflow_count;
} test_ctx_t;

static mos_evt_rc_t noop_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_OK;
}

static const mos_state_t s_states[1] =
{
    MOS_STATE(MOS_HSM_ROOT_PARENT, noop_handler)
};

void mos_trace_post(const mos_ao_t *ao, const mos_evt_t *evt)
{
    test_ctx_t *ctx = (test_ctx_t *)ao->user;

    (void)evt;
    if(ctx->order_count < (uint8_t)sizeof(ctx->order_prio))
    {
        ctx->order_kind[ctx->order_count] = 'T';
        ctx->order_prio[ctx->order_count] = ao->prio;
        ctx->order_count++;
    }
}

void mos_on_overflow(const mos_ao_t *ao, const mos_evt_t *evt)
{
    test_ctx_t *ctx = (test_ctx_t *)ao->user;

    (void)evt;
    ctx->overflow_count++;
    if(ctx->order_count < (uint8_t)sizeof(ctx->order_prio))
    {
        ctx->order_kind[ctx->order_count] = 'O';
        ctx->order_prio[ctx->order_count] = ao->prio;
        ctx->order_count++;
    }
}

void mos_on_assert(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
}

static void setup(test_ctx_t *ctx)
{
    uint8_t i;

    memset(ctx, 0, sizeof(*ctx));
    assert(mos_init());
    for(i = 0u; i < 3u; i++)
    {
        mos_ao_cfg_t cfg = { 0 };

        cfg.name = "latest-pub-test";
        cfg.user = ctx;
        cfg.queue_buf = ctx->queues[i];
        cfg.states = s_states;
        cfg.queue_size = 2u;
        cfg.state_count = 1u;
        cfg.prio = (uint8_t)(i + 1u);
        assert(mos_ao_init(&ctx->aos[i], &cfg));
        mos_priv_ao_accept(&ctx->aos[i]);
    }
}

static void test_best_effort_publish(void)
{
    test_ctx_t ctx;
    mos_evt_t evt;
    uint32_t delivered;

    setup(&ctx);
    assert(mos_subscribe(&ctx.aos[0], TOPIC_BEST));
    assert(mos_subscribe(&ctx.aos[1], TOPIC_BEST));
    assert(mos_subscribe(&ctx.aos[2], TOPIC_BEST));
    assert(mos_post(&ctx.aos[1], SIG_FILL, 1u, NULL));
    assert(mos_post(&ctx.aos[1], SIG_FILL, 2u, NULL));
    ctx.order_count = 0u;
    ctx.overflow_count = 0u;

    delivered = mos_publish_best_effort(TOPIC_BEST, SIG_PUBLISH, 9u, NULL);
    assert(delivered == 0x05u);
    assert(ctx.overflow_count == 1u);
    assert(ctx.order_count == 3u);
    assert(ctx.order_kind[0] == 'T' && ctx.order_prio[0] == 1u);
    assert(ctx.order_kind[1] == 'O' && ctx.order_prio[1] == 2u);
    assert(ctx.order_kind[2] == 'T' && ctx.order_prio[2] == 3u);
    assert(mos_priv_get(&ctx.aos[0], &evt) && evt.sig == SIG_PUBLISH);
    assert(mos_priv_get(&ctx.aos[1], &evt) && evt.sig == SIG_FILL && evt.arg == 1u);
    assert(mos_priv_get(&ctx.aos[1], &evt) && evt.sig == SIG_FILL && evt.arg == 2u);
    assert(mos_priv_get(&ctx.aos[2], &evt) && evt.sig == SIG_PUBLISH);
    assert(mos_publish_best_effort(TOPIC_EMPTY, SIG_PUBLISH, 0u, NULL) == 0u);
    assert(mos_publish_best_effort(MOS_TOPIC_MAX, SIG_PUBLISH, 0u, NULL) == 0u);
    assert(mos_publish_best_effort(TOPIC_BEST, MOS_SIG_INIT, 0u, NULL) == 0u);

    ctx.order_count = 0u;
    assert(mos_publish_best_effort(TOPIC_BEST, SIG_PUBLISH, 10u, NULL) == 0x07u);
    assert(ctx.order_count == 3u);
    assert(ctx.order_kind[0] == 'T' && ctx.order_prio[0] == 1u);
    assert(ctx.order_kind[1] == 'T' && ctx.order_prio[1] == 2u);
    assert(ctx.order_kind[2] == 'T' && ctx.order_prio[2] == 3u);
}

static void test_latest_task_post(void)
{
    test_ctx_t ctx;
    mos_evt_t evt;
    uint32_t old_value = 1u;
    uint32_t new_value = 9u;
    uint8_t old_trace_count;

    setup(&ctx);
    assert(mos_post(&ctx.aos[0], SIG_LATEST_A, 1u, &old_value));
    assert(mos_post(&ctx.aos[0], SIG_LATEST_B, 2u, NULL));
    old_trace_count = ctx.order_count;
    assert(mos_post_latest(&ctx.aos[0], SIG_LATEST_A, 9u, &new_value));
    assert(ctx.aos[0].queue.count == 2u);
    assert(ctx.order_count == old_trace_count);
    assert(mos_priv_get(&ctx.aos[0], &evt));
    assert(evt.sig == SIG_LATEST_A && evt.arg == 9u && evt.ptr == &new_value);
    assert(mos_priv_get(&ctx.aos[0], &evt));
    assert(evt.sig == SIG_LATEST_B && evt.arg == 2u);

    assert(mos_post_latest(&ctx.aos[0], SIG_LATEST_C, 3u, NULL));
    assert(ctx.aos[0].queue.count == 1u);
    assert(mos_priv_get(&ctx.aos[0], &evt) && evt.sig == SIG_LATEST_C);

    assert(mos_post(&ctx.aos[0], SIG_LATEST_X, 4u, NULL));
    assert(mos_post(&ctx.aos[0], SIG_LATEST_Y, 5u, NULL));
    ctx.overflow_count = 0u;
    assert(!mos_post_latest(&ctx.aos[0], SIG_LATEST_Z, 6u, NULL));
    assert(ctx.overflow_count == 1u);
    assert(mos_post_latest(&ctx.aos[0], SIG_LATEST_X, 7u, NULL));
    assert(ctx.overflow_count == 1u);
    assert(ctx.aos[0].queue.count == 2u);
    assert(mos_priv_get(&ctx.aos[0], &evt) && evt.sig == SIG_LATEST_X && evt.arg == 7u);
    assert(mos_priv_get(&ctx.aos[0], &evt) && evt.sig == SIG_LATEST_Y);
}

static void test_latest_isr_validation(void)
{
#if MOS_KERNEL == MOS_KERNEL_PREEMPT
    test_ctx_t ctx;

    setup(&ctx);
    assert(!mos_post_latest_isr(&ctx.aos[0], SIG_LATEST_A, 1u, NULL));
#endif
}

int main(void)
{
    test_best_effort_publish();
    test_latest_task_post();
    test_latest_isr_validation();
    puts("mos latest/publish selftest ok");
    return 0;
}
