/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_session.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(c_) do { if(!(c_)) { \
    fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c_); exit(1); \
} } while(0)

#if !MOS_COMMON_ENABLE_SESSION
int main(void) { puts("mos_session_selftest PASS (disabled)"); return 0; }
#else

int main(void)
{
    mos_session_t s;
    mos_sess_cfg_t cfg = {100u, 3u, 2u, 400u};
    mos_sess_action_t act;
    uint32_t wait;
    int failures = 0;

    CHECK(mos_session_init(&s, &cfg));
    act = MOS_SESS_ACT_FAILED;
    if(!mos_session_cancel(&s, &act) || (act != MOS_SESS_ACT_NONE) ||
       (mos_session_state(&s) != MOS_SESS_IDLE))
    {
        puts("FAIL cancel IDLE");
        ++failures;
    }
    CHECK(mos_session_start(&s, &act, &wait));
    act = MOS_SESS_ACT_NONE;
    if(!mos_session_cancel(&s, &act) || (act != MOS_SESS_ACT_FAILED) ||
       (mos_session_state(&s) != MOS_SESS_FAILED))
    {
        puts("FAIL cancel WAIT");
        ++failures;
    }
    CHECK(mos_session_start(&s, &act, &wait) && act == MOS_SESS_ACT_SEND &&
          wait == 100u);
    CHECK(mos_session_on_response(&s, 0u, &act) && act == MOS_SESS_ACT_DONE);
    CHECK(mos_session_state(&s) == MOS_SESS_DONE);
    act = MOS_SESS_ACT_FAILED;
    if(!mos_session_cancel(&s, &act) || (act != MOS_SESS_ACT_NONE) ||
       (mos_session_state(&s) != MOS_SESS_DONE))
    {
        puts("FAIL cancel DONE");
        ++failures;
    }

    CHECK(mos_session_start_corr(&s, 7u, &act, &wait));
    CHECK(mos_session_on_response(&s, 8u, &act) && act == MOS_SESS_ACT_NONE);
    CHECK(mos_session_state(&s) == MOS_SESS_WAIT);
    CHECK(mos_session_on_response(&s, 7u, &act) && act == MOS_SESS_ACT_DONE);

    CHECK(mos_session_start(&s, &act, &wait));
    CHECK(mos_session_on_timeout(&s, &act, &wait) && act == MOS_SESS_ACT_SEND &&
          wait == 200u);
    CHECK(mos_session_on_timeout(&s, &act, &wait) && act == MOS_SESS_ACT_SEND &&
          wait == 400u);
    CHECK(mos_session_on_timeout(&s, &act, &wait) &&
          act == MOS_SESS_ACT_FAILED);
    CHECK(mos_session_state(&s) == MOS_SESS_FAILED);
    act = MOS_SESS_ACT_SEND;
    if(!mos_session_cancel(&s, &act) || (act != MOS_SESS_ACT_NONE) ||
       (mos_session_state(&s) != MOS_SESS_FAILED))
    {
        puts("FAIL cancel FAILED");
        ++failures;
    }

    if(failures != 0)
    {
        return 1;
    }

    puts("mos_session_selftest PASS");
    return 0;
}
#endif
