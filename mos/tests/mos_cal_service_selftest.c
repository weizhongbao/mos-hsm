/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 日历服务：漏触发策略、next_wake、软 kick 半环上限；COOP。
 *   gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests -I mos_common \
 *       -DMOS_ENABLE_CAL_SERVICE=1 -DMOS_KERNEL=MOS_KERNEL_COOP \
 *       mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c \
 *       mos/mos_cal_service.c mos_common/mos_calendar.c \
 *       mos/tests/mos_cal_service_selftest.c -o mos_cal_service_selftest
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mos.h"
#include "mos_cal_service.h"
#include "mos_test_util.h"

#define CHECK(c_) do { if(!(c_)) { \
    fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c_); \
    exit(1); \
} } while(0)

#if !MOS_ENABLE_CAL_SERVICE
int main(void)
{
    puts("mos_cal_service_selftest PASS (disabled)");
    return 0;
}
#else

enum { SIG_CAL = 1u, SIG_KICK = 2u };

typedef struct
{
    mos_ao_t ao;
    uint32_t cal_hits;
} cal_ao_t;

static cal_ao_t s_ao;
static mos_evt_t s_q[8];
static uint64_t s_now_utc;
static int32_t s_offset;
static uint64_t s_alarm_utc;
static uint8_t s_alarm_armed;

static mos_evt_rc_t root_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    cal_ao_t *ctx = (cal_ao_t *)ao;
    if(evt->sig == MOS_SIG_INIT)
    {
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_CAL)
    {
        ctx->cal_hits++;
        return MOS_EVT_OK;
    }
    if(evt->sig == SIG_KICK)
    {
        return MOS_EVT_OK;
    }
    return MOS_EVT_IGNORED;
}

static const mos_state_t s_states[1] =
{
    MOS_STATE(MOS_HSM_ROOT_PARENT, root_handler)
};

static uint64_t port_now(void)
{
    return s_now_utc;
}

static int32_t port_off(void)
{
    return s_offset;
}

static bool port_arm(uint64_t wake)
{
    s_alarm_utc = wake;
    s_alarm_armed = 1u;
    return true;
}

static void port_disarm(void)
{
    s_alarm_armed = 0u;
}

static const mos_cal_port_t s_port =
{
    port_now, port_off, port_arm, port_disarm
};

int main(void)
{
    mos_ao_cfg_t cfg;
    mos_cal_service_t svc;
    mos_cal_slot_t slots[2];
    mos_cal_civil_t c;
    uint64_t wake;
    uint64_t once;

    memset(&s_ao, 0, sizeof(s_ao));
    s_now_utc = 0u;
    s_offset = 0;
    s_alarm_armed = 0u;

    CHECK(mos_init());
    memset(&cfg, 0, sizeof(cfg));
    cfg.name = "cal";
    cfg.user = &s_ao;
    cfg.queue_buf = s_q;
    cfg.queue_size = 8u;
    cfg.states = s_states;
    cfg.state_count = 1u;
    cfg.initial = 0u;
    cfg.prio = 1u;
    CHECK(mos_ao_init(&s_ao.ao, &cfg));
    CHECK(mos_start());

    memset(slots, 0, sizeof(slots));
    CHECK(mos_cal_service_init(&svc, slots, 2u, &s_port));

    /* ONCE：未来时刻，FIRE_ONCE */
    c.year = 2024u;
    c.month = 1u;
    c.day = 1u;
    c.hour = 0u;
    c.min = 0u;
    c.sec = 10u;
    CHECK(mos_cal_civil_to_utc(&c, 0, &once));
    s_now_utc = once - 5u;

    slots[0].rule.kind = MOS_CAL_ONCE;
    slots[0].rule.once_utc = once;
    slots[0].ao = &s_ao.ao;
    slots[0].sig = SIG_CAL;
    slots[0].post_mode = MOS_CAL_POST_NORMAL;
    slots[0].miss_policy = MOS_CAL_MISS_FIRE_ONCE;
    CHECK(mos_cal_service_set_enabled(&svc, 0u, true));
    CHECK(mos_cal_service_next_wake_utc(&svc, &wake) && wake == once);
    CHECK(mos_cal_service_seconds_until(&svc, s_now_utc) == 5u);

    mos_cal_service_sync(&svc);
    test_drain();
    CHECK(s_ao.cal_hits == 0u);
    CHECK(s_alarm_armed == 1u && s_alarm_utc == once);

    s_now_utc = once;
    mos_cal_service_sync(&svc);
    test_drain();
    CHECK(s_ao.cal_hits == 1u);
    /* ONCE 已无下次 */
    CHECK(!mos_cal_service_next_wake_utc(&svc, &wake));

    /* DAILY + SKIP：跳过补发 */
    slots[1].rule.kind = MOS_CAL_DAILY;
    slots[1].rule.hour = 8u;
    slots[1].rule.min = 0u;
    slots[1].rule.sec = 0u;
    slots[1].ao = &s_ao.ao;
    slots[1].sig = SIG_CAL;
    slots[1].miss_policy = MOS_CAL_MISS_SKIP;
    /* 本地 08:00 当天已过 */
    c.hour = 9u;
    c.min = 0u;
    c.sec = 0u;
    c.day = 2u;
    CHECK(mos_cal_civil_to_utc(&c, 0, &s_now_utc));
    CHECK(mos_cal_service_set_enabled(&svc, 1u, true));
    {
        uint64_t next_before = slots[1].next_utc;
        /* 人为把 next 拨到过去，模拟睡过头 */
        slots[1].next_utc = s_now_utc - 10u;
        slots[1].next_valid = 1u;
        uint32_t hits = s_ao.cal_hits;
        mos_cal_service_sync(&svc);
        test_drain();
        CHECK(s_ao.cal_hits == hits); /* SKIP 不补发 */
        CHECK(slots[1].next_utc > s_now_utc);
        CHECK(slots[1].next_utc != next_before || next_before > s_now_utc);
    }

    /* 软 kick：只在半环内装载 */
    CHECK(mos_cal_service_set_soft_kick(&svc, &s_ao.ao, SIG_KICK));
    s_now_utc = once; /* 任意 */
    slots[1].enabled = 1u;
    CHECK(mos_cal_service_set_enabled(&svc, 1u, true));
    mos_cal_service_sync(&svc);
    CHECK(svc.soft_armed == 1u ||
          (svc.earliest_next_utc > s_now_utc &&
           (svc.earliest_next_utc - s_now_utc) >
               ((uint64_t)MOS_MAX_DELAY_MS / 1000u)));

    /* 墙钟回拨：EVERY 缓存 next 必须重算，且不误触发 */
    {
        uint32_t hits;
        uint64_t stale_next;

        memset(&slots[0], 0, sizeof(slots[0]));
        slots[0].rule.kind = MOS_CAL_EVERY;
        slots[0].rule.anchor_utc = 1000u;
        slots[0].rule.interval_sec = 5u;
        slots[0].ao = &s_ao.ao;
        slots[0].sig = SIG_CAL;
        slots[0].miss_policy = MOS_CAL_MISS_FIRE_ONCE;
        s_now_utc = 2000u;
        CHECK(mos_cal_service_set_enabled(&svc, 0u, true));
        CHECK(slots[0].next_valid != 0u);
        stale_next = 5000u; /* 模拟拨表前留下的更远 next */
        slots[0].next_utc = stale_next;
        slots[0].next_valid = 1u;
        s_now_utc = 1500u; /* 回拨 */
        hits = s_ao.cal_hits;
        mos_cal_service_sync(&svc);
        test_drain();
        CHECK(s_ao.cal_hits == hits);
        CHECK(slots[0].next_valid != 0u);
        CHECK(slots[0].next_utc != stale_next);
        CHECK(slots[0].next_utc > s_now_utc);
        CHECK((slots[0].next_utc - s_now_utc) <= 5u);
    }

    puts("mos_cal_service_selftest PASS");
    return 0;
}

#endif /* MOS_ENABLE_CAL_SERVICE */
