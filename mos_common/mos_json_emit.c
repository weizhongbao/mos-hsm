/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * 有界 JSON 生成：容器栈用 bitmask 记 object/first；溢出 sticky。
 * 对外 API 见 mos_json_emit.h。
 */
#include "mos_json_emit.h"

#if MOS_COMMON_ENABLE_JSON_EMIT

#include <string.h>

#if (MOS_JSON_EMIT_MAX_DEPTH == 0u) || (MOS_JSON_EMIT_MAX_DEPTH > 16u)
#error "MOS_JSON_EMIT_MAX_DEPTH must be in range 1..16"
#endif

/* 追加字节；放不下则置 overflowed 并返回 false。预留 1 字节给 '\0'。 */
static bool emit_append(mos_json_emit_t *emit, const char *data, size_t length)
{
    if (emit == NULL || emit->buffer == NULL || emit->capacity == 0u) {
        if (emit != NULL) {
            emit->overflowed = true;
        }
        return false;
    }
    if (emit->overflowed) {
        return false;
    }
    if ((emit->length >= emit->capacity) ||
        (length > (emit->capacity - 1u - emit->length))) {
        emit->overflowed = true;
        return false;
    }
    if (length != 0u) {
        memcpy(&emit->buffer[emit->length], data, length);
        emit->length += length;
    }
    emit->buffer[emit->length] = '\0';
    return true;
}

static bool emit_append_char(mos_json_emit_t *emit, char c)
{
    return emit_append(emit, &c, 1u);
}

static bool emit_append_cstr(mos_json_emit_t *emit, const char *str)
{
    return emit_append(emit, str, strlen(str));
}

/*
 * 值前分隔：expect_value 时直接写；数组按 first_mask 补逗号；
 * 对象内无 key 的值视为状态错误。
 */
static bool emit_value_prefix(mos_json_emit_t *emit)
{
    uint16_t bit;

    if (emit == NULL || emit->buffer == NULL) {
        return false;
    }
    if (emit->expect_value) {
        emit->expect_value = false;
        return true;
    }
    if (emit->depth == 0u) {
        return true;
    }
    bit = (uint16_t)(1u << (emit->depth - 1u));
    if ((emit->object_mask & bit) != 0u) {
        return false;
    }
    if ((emit->first_mask & bit) != 0u) {
        emit->first_mask &= (uint16_t)~bit;
    } else {
        if (!emit_append_char(emit, ',')) {
            return false;
        }
    }
    return true;
}

static bool emit_key_prefix(mos_json_emit_t *emit)
{
    uint16_t bit;

    if (emit == NULL || emit->buffer == NULL || emit->depth == 0u) {
        return false;
    }
    bit = (uint16_t)(1u << (emit->depth - 1u));
    if ((emit->object_mask & bit) == 0u) {
        return false;
    }
    if (emit->expect_value) {
        return false;
    }
    if ((emit->first_mask & bit) != 0u) {
        emit->first_mask &= (uint16_t)~bit;
    } else if (!emit_append_char(emit, ',')) {
        return false;
    }
    return true;
}

static void emit_string_body(mos_json_emit_t *emit, const char *str)
{
    static const char hex[] = "0123456789abcdef";
    const uint8_t *p = (const uint8_t *)str;
    char escape[6];

    while (*p != 0u) {
        uint8_t c = *p++;
        const char *out = NULL;
        char buf[2];

        buf[1] = '\0';
        switch (c) {
        case '"':  out = "\\\""; break;
        case '\\': out = "\\\\"; break;
        case '\b': out = "\\b"; break;
        case '\f': out = "\\f"; break;
        case '\n': out = "\\n"; break;
        case '\r': out = "\\r"; break;
        case '\t': out = "\\t"; break;
        default:
            if (c < 0x20u) {
                escape[0] = '\\';
                escape[1] = 'u';
                escape[2] = '0';
                escape[3] = '0';
                escape[4] = hex[(c >> 4u) & 0x0Fu];
                escape[5] = hex[c & 0x0Fu];
                (void)emit_append(emit, escape, sizeof(escape));
            } else {
                buf[0] = (char)c;
                (void)emit_append(emit, buf, 1u);
            }
            break;
        }
        if (out != NULL) {
            (void)emit_append(emit, out, 2u);
        }
    }
}

static int emit_container_begin(mos_json_emit_t *emit, bool object)
{
    uint16_t bit;

    if (emit == NULL || emit->buffer == NULL) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    if (emit->depth >= MOS_JSON_EMIT_MAX_DEPTH) {
        return MOS_JSON_EMIT_ERR_FULL;
    }
    if (!emit_value_prefix(emit)) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    if (!emit_append_char(emit, object ? '{' : '[')) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    bit = (uint16_t)(1u << emit->depth);
    if (object) {
        emit->object_mask |= bit;
    } else {
        emit->object_mask &= (uint16_t)~bit;
    }
    emit->first_mask |= bit;
    ++emit->depth;
    return MOS_JSON_EMIT_OK;
}

static int emit_container_end(mos_json_emit_t *emit, bool object)
{
    uint16_t bit;
    bool was_object;

    if (emit == NULL || emit->buffer == NULL ||
        emit->depth == 0u || emit->expect_value) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    bit = (uint16_t)(1u << (emit->depth - 1u));
    was_object = (emit->object_mask & bit) != 0u;
    if (was_object != object) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    --emit->depth;
    if (!emit_append_char(emit, object ? '}' : ']')) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    return MOS_JSON_EMIT_OK;
}

void mos_json_emit_init(mos_json_emit_t *emit, char *buffer, size_t capacity)
{
    if (emit == NULL) {
        return;
    }
    emit->buffer = buffer;
    emit->capacity = (buffer != NULL) ? capacity : 0u;
    emit->length = 0u;
    emit->depth = 0u;
    emit->object_mask = 0u;
    emit->first_mask = 0u;
    emit->overflowed = (buffer == NULL);
    emit->expect_value = false;
    if (emit->capacity != 0u) {
        buffer[0] = '\0';
    }
}

int mos_json_emit_object_begin(mos_json_emit_t *emit)
{
    return emit_container_begin(emit, true);
}

int mos_json_emit_array_begin(mos_json_emit_t *emit)
{
    return emit_container_begin(emit, false);
}

int mos_json_emit_object_end(mos_json_emit_t *emit)
{
    return emit_container_end(emit, true);
}

int mos_json_emit_array_end(mos_json_emit_t *emit)
{
    return emit_container_end(emit, false);
}

int mos_json_emit_key(mos_json_emit_t *emit, const char *key)
{
    if (key == NULL || !emit_key_prefix(emit)) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    if (!emit_append_char(emit, '"')) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    emit_string_body(emit, key);
    if (!emit_append_cstr(emit, "\":")) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    emit->expect_value = true;
    return emit->overflowed ? MOS_JSON_EMIT_ERR_OVERFLOW : MOS_JSON_EMIT_OK;
}

int mos_json_emit_string(mos_json_emit_t *emit, const char *value)
{
    if (value == NULL || !emit_value_prefix(emit)) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    if (!emit_append_char(emit, '"')) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    emit_string_body(emit, value);
    if (!emit_append_char(emit, '"')) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    return emit->overflowed ? MOS_JSON_EMIT_ERR_OVERFLOW : MOS_JSON_EMIT_OK;
}

int mos_json_emit_int(mos_json_emit_t *emit, int32_t value)
{
    char buf[12];
    uint32_t magnitude;
    size_t pos = sizeof(buf);

    if (!emit_value_prefix(emit)) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    magnitude = (value < 0) ? (uint32_t)(-(value + 1)) + 1u
                            : (uint32_t)value;
    do {
        buf[--pos] = (char)('0' + (magnitude % 10u));
        magnitude /= 10u;
    } while (magnitude != 0u);
    if (value < 0) {
        buf[--pos] = '-';
    }
    if (!emit_append(emit, &buf[pos], sizeof(buf) - pos)) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    return MOS_JSON_EMIT_OK;
}

int mos_json_emit_uint(mos_json_emit_t *emit, uint32_t value)
{
    char buf[10];
    size_t pos = sizeof(buf);

    if (!emit_value_prefix(emit)) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    do {
        buf[--pos] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    if (!emit_append(emit, &buf[pos], sizeof(buf) - pos)) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    return MOS_JSON_EMIT_OK;
}

int mos_json_emit_fixed(mos_json_emit_t *emit, int32_t scaled,
                        uint8_t decimals)
{
    char int_buf[12];
    char frac[10];
    uint32_t scale = 1u;
    uint32_t mag;
    uint32_t integer_part;
    uint32_t fraction_part;
    size_t pos;
    uint8_t i;
    uint8_t frac_len;
    uint32_t divisor;

    if (!emit_value_prefix(emit)) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    if (decimals > 9u) {
        decimals = 9u;
    }
    for (i = 0u; i < decimals; ++i) {
        scale *= 10u;
    }
    if (scaled < 0) {
        if (!emit_append_char(emit, '-')) {
            return MOS_JSON_EMIT_ERR_OVERFLOW;
        }
        mag = (uint32_t)(-(scaled + 1)) + 1u;
    } else {
        mag = (uint32_t)scaled;
    }
    integer_part = (decimals == 0u) ? mag : (mag / scale);
    fraction_part = (decimals == 0u) ? 0u : (mag % scale);
    pos = sizeof(int_buf);
    do {
        int_buf[--pos] = (char)('0' + (integer_part % 10u));
        integer_part /= 10u;
    } while (integer_part != 0u);
    if (!emit_append(emit, &int_buf[pos], sizeof(int_buf) - pos)) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    if (decimals == 0u) {
        return MOS_JSON_EMIT_OK;
    }
    frac_len = decimals;
    divisor = scale / 10u;
    for (i = 0u; i < frac_len; ++i) {
        frac[i] = (char)('0' + (fraction_part / divisor) % 10u);
        divisor /= 10u;
    }
    if (!emit_append_char(emit, '.') || !emit_append(emit, frac, frac_len)) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    return MOS_JSON_EMIT_OK;
}

#if MOS_COMMON_ENABLE_JSON_EMIT_FLOAT

/* trim=false 固定小数位；trim=true 去掉尾随零（全零时连小数点一并省略）。 */
static int emit_float_impl(mos_json_emit_t *emit, float value,
                           uint8_t decimals, bool trim)
{
    uint32_t scale = 1u;
    uint32_t integer_part;
    uint32_t fraction_part;
    float remainder;
    uint8_t i;
    uint8_t frac_len;

    bool negative = false;
    float abs_val;
    float frac_f;

    /* 拒绝 NaN、Inf 以及超出 uint32_t 整数范围的浮点值（含舍入进位后）。 */
    if ((value != value) || (value >= 4294967296.0f) ||
        (value <= -4294967296.0f)) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    for (i = 0u; i < decimals && i < 9u; ++i) {
        scale *= 10u;
    }
    if (value < 0.0f) {
        negative = true;
        abs_val = -value;
    } else {
        abs_val = value;
    }
    remainder = abs_val + 0.5f / (float)scale;
    if (remainder >= 4294967296.0f) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    if (!emit_value_prefix(emit)) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    if (negative) {
        if (!emit_append_char(emit, '-')) {
            return MOS_JSON_EMIT_ERR_OVERFLOW;
        }
    }
    integer_part = (uint32_t)remainder;
    frac_f = (remainder - (float)integer_part) * (float)scale;
    if (frac_f < 0.0f) {
        fraction_part = 0u;
    } else if (frac_f >= (float)scale) {
        fraction_part = scale - 1u;
    } else {
        fraction_part = (uint32_t)frac_f;
    }
    {
        char buf[10];
        size_t pos = sizeof(buf);
        uint32_t v = integer_part;

        do {
            buf[--pos] = (char)('0' + (v % 10u));
            v /= 10u;
        } while (v != 0u);
        if (!emit_append(emit, &buf[pos], sizeof(buf) - pos)) {
            return MOS_JSON_EMIT_ERR_OVERFLOW;
        }
    }
    if (decimals == 0u) {
        return MOS_JSON_EMIT_OK;
    }
    {
        char frac[10];
        uint32_t divisor = scale / 10u;

        frac_len = (decimals < 9u) ? decimals : 9u;
        for (i = 0u; i < frac_len; ++i) {
            frac[i] = (char)('0' + (fraction_part / divisor) % 10u);
            divisor /= 10u;
        }
        if (trim) {
            while (frac_len != 0u && frac[frac_len - 1u] == '0') {
                --frac_len;
            }
        }
        if (frac_len == 0u) {
            return MOS_JSON_EMIT_OK;
        }
        if (!emit_append_char(emit, '.') ||
            !emit_append(emit, frac, frac_len)) {
            return MOS_JSON_EMIT_ERR_OVERFLOW;
        }
    }
    return MOS_JSON_EMIT_OK;
}

int mos_json_emit_float(mos_json_emit_t *emit, float value, uint8_t decimals)
{
    return emit_float_impl(emit, value, decimals, false);
}

int mos_json_emit_float_trim(mos_json_emit_t *emit, float value,
                             uint8_t max_decimals)
{
    return emit_float_impl(emit, value, max_decimals, true);
}

#endif /* MOS_COMMON_ENABLE_JSON_EMIT_FLOAT */

int mos_json_emit_bool(mos_json_emit_t *emit, bool value)
{
    if (!emit_value_prefix(emit)) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    if (!emit_append_cstr(emit, value ? "true" : "false")) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    return MOS_JSON_EMIT_OK;
}

int mos_json_emit_null(mos_json_emit_t *emit)
{
    if (!emit_value_prefix(emit)) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    if (!emit_append_cstr(emit, "null")) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    return MOS_JSON_EMIT_OK;
}

int mos_json_emit_raw(mos_json_emit_t *emit, const char *raw, size_t length)
{
    if (raw == NULL || !emit_value_prefix(emit)) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    if (!emit_append(emit, raw, length)) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    return MOS_JSON_EMIT_OK;
}

int mos_json_emit_finish(mos_json_emit_t *emit)
{
    if (emit == NULL || emit->buffer == NULL) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    if (emit->overflowed) {
        return MOS_JSON_EMIT_ERR_OVERFLOW;
    }
    if (emit->depth != 0u || emit->expect_value) {
        return MOS_JSON_EMIT_ERR_ARG;
    }
    return (emit->length != 0u) ? MOS_JSON_EMIT_OK : MOS_JSON_EMIT_ERR_STATE;
}

#endif /* MOS_COMMON_ENABLE_JSON_EMIT */
