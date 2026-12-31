/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_stream_service_template.h"

#include <string.h>

#if !MOS_COMMON_ENABLE_RING || !MOS_COMMON_ENABLE_FRAMER
#error "mos_stream_service_template requires mos_ring and mos_framer"
#endif

/* UART ISR -> SPSC ring -> AO -> delimiter framer 的可复用骨架。 */
enum { STREAM_TPL_EVT_RX_READY = 1u };
enum { STREAM_TPL_S_TOP = 0u, STREAM_TPL_S_RUN, STREAM_TPL_S_COUNT };

/* 顶层状态：公共父状态兜底，返回 mos_evt_rc_t，默认忽略未处理事件。 */
static mos_evt_rc_t stream_tpl_top(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 从环形队列取字节并驱动组帧；每次处理受单次预算限制。 */
static mos_evt_rc_t stream_tpl_run(mos_ao_t *ao, const mos_evt_t *evt)
{
    mos_stream_service_template_t *ctx = (mos_stream_service_template_t *)ao->user;
    mos_crit_token_t key;
    uint8_t byte;

    switch(evt->sig)
    {
        case MOS_SIG_ENTRY:
            key = mos_critical_enter_save();
            mos_ring_reset(&ctx->rx_ring);
            ctx->rx_overflow = false;
            ctx->started = true;
            mos_critical_exit_restore(key);
            mos_framer_reset(&ctx->framer);
            ctx->discard_line = false;
            return MOS_EVT_OK;

        case MOS_SIG_EXIT:
            key = mos_critical_enter_save();
            ctx->started = false;
            mos_critical_exit_restore(key);
            return MOS_EVT_OK;

        case STREAM_TPL_EVT_RX_READY:
            for(;;)
            {
                if(ctx->rx_overflow)
                {
                    key = mos_critical_enter_save();
                    mos_ring_reset(&ctx->rx_ring);
                    ctx->rx_overflow = false;
                    mos_critical_exit_restore(key);
                    mos_framer_reset(&ctx->framer);
                    ctx->discard_line = true;
                }
                if(!mos_ring_pop(&ctx->rx_ring, &byte))
                {
                    return MOS_EVT_OK;
                }
                if(ctx->discard_line)
                {
                    if(byte == '\n')
                    {
                        ctx->discard_line = false;
                    }
                    else
                    {
                        key = mos_critical_enter_save();
                        if(ctx->rx_drop_count != UINT32_MAX)
                        {
                            ctx->rx_drop_count++;
                        }
                        mos_critical_exit_restore(key);
                    }
                    continue;
                }
                if(mos_framer_put(&ctx->framer, byte) == MOS_FRAMER_FRAME_READY)
                {
                    const uint8_t *frame;
                    uint16_t len;

                    if(mos_framer_frame(&ctx->framer, &frame, &len))
                    {
                        ctx->on_frame(ctx->user, frame, len);
                        if(ctx->handled_frame_count != UINT32_MAX)
                        {
                            ctx->handled_frame_count++;
                        }
                    }
                    mos_framer_release(&ctx->framer);
                }
            }

        default:
            return MOS_EVT_SUPER;
    }
}

static const mos_state_t g_stream_tpl_states[STREAM_TPL_S_COUNT] = {
    [STREAM_TPL_S_TOP] = MOS_STATE(MOS_STATE_NONE, stream_tpl_top),
    [STREAM_TPL_S_RUN] = MOS_STATE(STREAM_TPL_S_TOP, stream_tpl_run)
};

/* 初始化字节环与组帧器并注册 AO；AO 由 mos_start() 统一启动。 */
bool mos_stream_service_template_init(mos_stream_service_template_t *ctx,
                                      mos_evt_t *queue_storage, uint8_t qsize,
                                      uint8_t prio,
                                      mos_stream_tpl_frame_fn on_frame,
                                      void *user)
{
    if(ctx == NULL || queue_storage == NULL || qsize == 0u || on_frame == NULL)
    {
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->on_frame = on_frame;
    ctx->user = user;
    if(!mos_ring_init(&ctx->rx_ring, ctx->rx_storage,
                      STREAM_TPL_RX_CAPACITY, sizeof(ctx->rx_storage[0])) ||
       !mos_framer_init_delimiter(&ctx->framer, ctx->frame_storage,
                                  STREAM_TPL_FRAME_MAX, '\n'))
    {
        return false;
    }
    return mos_ao_init(&ctx->ao, &(const mos_ao_cfg_t){
        .name = "stream_tpl",
        .user = ctx,
        .queue_buf = queue_storage,
        .queue_size = qsize,
        .states = g_stream_tpl_states,
        .state_count = STREAM_TPL_S_COUNT,
        .initial = STREAM_TPL_S_RUN,
        .prio = prio
    });
}

/* 只允许一个 RX ISR 作为 producer。 */
/* ISR 上下文调用：外层中断处理须先 mos_isr_enter()、最后 mos_isr_exit()（COOP 下为空操作）。 */
bool mos_stream_service_template_rx_isr(mos_stream_service_template_t *ctx,
                                        uint8_t byte)
{
    if(ctx == NULL || !ctx->started)
    {
        return false;
    }
    if(!mos_ring_push(&ctx->rx_ring, &byte))
    {
        mos_crit_token_t key = mos_critical_enter_save();
        ctx->rx_overflow = true;
        if(ctx->rx_drop_count != UINT32_MAX)
        {
            ctx->rx_drop_count++;
        }
        mos_critical_exit_restore(key);
        (void)mos_notify_isr_once(&ctx->ao, STREAM_TPL_EVT_RX_READY, 0u, NULL);
        return false;
    }
    return mos_notify_isr_once(&ctx->ao, STREAM_TPL_EVT_RX_READY, 0u, NULL);
}
