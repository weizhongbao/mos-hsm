/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_json_emit.h"

#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do                                                                         \
    {                                                                          \
        if(!(cond))                                                            \
        {                                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            return 1;                                                          \
        }                                                                      \
    } while(0)

int main(void)
{
    char buf[128];
    mos_json_emit_t e;
    int rc;

    /* {"a":1,"b":true,"c":"hi","d":null,"e":[2,3]} */
    mos_json_emit_init(&e, buf, sizeof(buf));
    CHECK(mos_json_emit_object_begin(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_key(&e, "a") == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_int(&e, 1) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_key(&e, "b") == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_bool(&e, true) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_key(&e, "c") == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_string(&e, "hi") == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_key(&e, "d") == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_null(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_key(&e, "e") == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_array_begin(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_int(&e, 2) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_int(&e, 3) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_array_end(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_object_end(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_finish(&e) == MOS_JSON_EMIT_OK);
    CHECK(strcmp(buf, "{\"a\":1,\"b\":true,\"c\":\"hi\",\"d\":null,\"e\":[2,3]}") == 0);

    /* nested object + escape quote */
    mos_json_emit_init(&e, buf, sizeof(buf));
    CHECK(mos_json_emit_object_begin(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_key(&e, "n") == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_object_begin(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_key(&e, "q") == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_string(&e, "say \"hi\"") == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_object_end(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_object_end(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_finish(&e) == MOS_JSON_EMIT_OK);
    CHECK(strcmp(buf, "{\"n\":{\"q\":\"say \\\"hi\\\"\"}}") == 0);

    /* overflow short buffer → finish fails */
    {
        char tiny[8];
        mos_json_emit_init(&e, tiny, sizeof(tiny));
        CHECK(mos_json_emit_object_begin(&e) == MOS_JSON_EMIT_OK);
        CHECK(mos_json_emit_key(&e, "longkey") != MOS_JSON_EMIT_OK ||
              mos_json_emit_string(&e, "xxxxxxxx") != MOS_JSON_EMIT_OK ||
              e.overflowed);
        CHECK(e.overflowed);
        rc = mos_json_emit_finish(&e);
        CHECK(rc == MOS_JSON_EMIT_ERR_OVERFLOW);
    }

    /* unclosed finish fails */
    mos_json_emit_init(&e, buf, sizeof(buf));
    CHECK(mos_json_emit_object_begin(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_key(&e, "x") == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_int(&e, 1) == MOS_JSON_EMIT_OK);
    rc = mos_json_emit_finish(&e);
    CHECK(rc == MOS_JSON_EMIT_ERR_ARG);

    /* uint / int negatives */
    mos_json_emit_init(&e, buf, sizeof(buf));
    CHECK(mos_json_emit_array_begin(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_uint(&e, 4294967295u) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_int(&e, -42) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_int(&e, (int32_t)0x80000000) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_array_end(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_finish(&e) == MOS_JSON_EMIT_OK);
    CHECK(strcmp(buf, "[4294967295,-42,-2147483648]") == 0);

    /* raw inject */
    mos_json_emit_init(&e, buf, sizeof(buf));
    CHECK(mos_json_emit_object_begin(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_key(&e, "v") == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_raw(&e, "[1,2]", 5u) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_object_end(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_finish(&e) == MOS_JSON_EMIT_OK);
    CHECK(strcmp(buf, "{\"v\":[1,2]}") == 0);

    /* empty finish → ERR_STATE */
    mos_json_emit_init(&e, buf, sizeof(buf));
    CHECK(mos_json_emit_finish(&e) == MOS_JSON_EMIT_ERR_STATE);

    /* fixed：2550/100 → 25.50；负值 */
    mos_json_emit_init(&e, buf, sizeof(buf));
    CHECK(mos_json_emit_array_begin(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_fixed(&e, 2550, 2u) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_fixed(&e, -5, 1u) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_fixed(&e, 42, 0u) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_array_end(&e) == MOS_JSON_EMIT_OK);
    CHECK(mos_json_emit_finish(&e) == MOS_JSON_EMIT_OK);
    CHECK(strcmp(buf, "[25.50,-0.5,42]") == 0);

    printf("PASS mos_json_emit_selftest\n");
    return 0;
}
