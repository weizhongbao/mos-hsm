/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_button.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(c_) do { if(!(c_)) { \
    fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c_); exit(1); \
} } while(0)

#if !MOS_COMMON_ENABLE_BUTTON
int main(void) { puts("mos_button_selftest PASS (disabled)"); return 0; }
#else

static int expect_event(mos_button_t *btn, uint32_t now_ms, bool raw_down,
                        mos_btn_evt_t expected, const char *name)
{
    mos_btn_evt_t event = mos_button_feed(btn, now_ms, raw_down);

    if(event != expected)
    {
        fprintf(stderr, "FAIL BT1 %s t=%u expected=%d got=%d\n",
                name, (unsigned)now_ms, (int)expected, (int)event);
        return 0;
    }
    return 1;
}

int main(void)
{
    mos_button_t b;
    mos_btn_cfg_t cfg = {20u, 100u, 0u, 0u};
    uint32_t t = 0u;
    unsigned failures = 0u;

    CHECK(mos_button_init(&b, &cfg));
    CHECK(mos_button_feed(&b, t, false) == MOS_BTN_NONE);

    /* 短按 */
    CHECK(mos_button_feed(&b, t, true) == MOS_BTN_NONE);
    t = 25u;
    CHECK(mos_button_feed(&b, t, true) == MOS_BTN_PRESS);
    t = 50u;
    CHECK(mos_button_feed(&b, t, false) == MOS_BTN_NONE);
    t = 75u;
    CHECK(mos_button_feed(&b, t, false) == MOS_BTN_SHORT);

    /* 长按 */
    CHECK(mos_button_init(&b, &cfg));
    t = 0u;
    (void)mos_button_feed(&b, t, true);
    t = 25u;
    CHECK(mos_button_feed(&b, t, true) == MOS_BTN_PRESS);
    t = 130u;
    CHECK(mos_button_feed(&b, t, true) == MOS_BTN_LONG);
    t = 150u;
    (void)mos_button_feed(&b, t, false);
    t = 175u;
    CHECK(mos_button_feed(&b, t, false) == MOS_BTN_RELEASE);

    /* 双击 */
    cfg.double_ms = 80u;
    CHECK(mos_button_init(&b, &cfg));
    CHECK(mos_button_feed(&b, 0u, true) == MOS_BTN_NONE);
    CHECK(mos_button_feed(&b, 5u, false) == MOS_BTN_NONE);
    CHECK(mos_button_feed(&b, 25u, false) == MOS_BTN_NONE);

    cfg.long_ms = 0u;
    CHECK(mos_button_init(&b, &cfg));
    t = 0u;
    (void)mos_button_feed(&b, t, true);
    t = 25u;
    CHECK(mos_button_feed(&b, t, true) == MOS_BTN_PRESS);
    t = 40u;
    (void)mos_button_feed(&b, t, false);
    t = 65u;
    CHECK(mos_button_feed(&b, t, false) == MOS_BTN_RELEASE);
    t = 80u;
    (void)mos_button_feed(&b, t, true);
    t = 105u;
    CHECK(mos_button_feed(&b, t, true) == MOS_BTN_DOUBLE);

    cfg.long_ms = 0u;
    cfg.double_ms = 300u;
    CHECK(mos_button_init(&b, &cfg));
    CHECK(mos_button_feed(&b, 0u, true) == MOS_BTN_NONE);
    CHECK(mos_button_feed(&b, 20u, true) == MOS_BTN_PRESS);
    CHECK(mos_button_feed(&b, 35u, false) == MOS_BTN_NONE);
    CHECK(mos_button_feed(&b, 55u, false) == MOS_BTN_RELEASE);
    CHECK(mos_button_feed(&b, 100u, true) == MOS_BTN_NONE);
    CHECK(mos_button_feed(&b, 105u, false) == MOS_BTN_NONE);
    for(t = 110u; t < 355u; t += 5u)
    {
        CHECK(mos_button_feed(&b, t, false) == MOS_BTN_NONE);
    }
    if(!expect_event(&b, 355u, false, MOS_BTN_SHORT, "bounce short"))
    {
        ++failures;
    }
    if(!expect_event(&b, 3600000u, true, MOS_BTN_NONE, "late press edge"))
    {
        ++failures;
    }
    if(!expect_event(&b, 3600020u, true, MOS_BTN_PRESS, "late press"))
    {
        ++failures;
    }

    CHECK(mos_button_init(&b, &cfg));
    CHECK(mos_button_feed(&b, 0u, true) == MOS_BTN_NONE);
    CHECK(mos_button_feed(&b, 20u, true) == MOS_BTN_PRESS);
    CHECK(mos_button_feed(&b, 35u, false) == MOS_BTN_NONE);
    CHECK(mos_button_feed(&b, 55u, false) == MOS_BTN_RELEASE);
    CHECK(mos_button_feed(&b, 100u, true) == MOS_BTN_NONE);
    CHECK(mos_button_feed(&b, 105u, false) == MOS_BTN_NONE);
    CHECK(mos_button_feed(&b, 130u, true) == MOS_BTN_NONE);
    CHECK(mos_button_feed(&b, 150u, true) == MOS_BTN_DOUBLE);

    if(failures != 0u)
    {
        return 1;
    }
    puts("mos_button_selftest PASS");
    return 0;
}
#endif
