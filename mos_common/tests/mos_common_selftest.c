/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * 主机侧自测：覆盖 ring / crc / framer / supervisor。
 * 构建：cd mos_common && gcc -std=c99 -Wall -Wextra -Werror -I . tests/mos_common_selftest.c mos_crc.c mos_framer.c mos_ring.c mos_supervisor.c -o mos_common_selftest
 * 仅在主机运行，不要链入目标固件。
 */
#include "mos_crc.h"
#include "mos_framer.h"
#include "mos_ring.h"
#include "mos_supervisor.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#if MOS_COMMON_ENABLE_RING
/* 拒绝非 2 的幂；入队出队、peek；uint16 回绕后槽位仍按序；满队溢出计数。 */
static bool test_ring(void)
{
    mos_ring_t ring;
    mos_ring_t invalid;
    mos_ring_t malformed;
    mos_ring_t single;
    uint16_t storage[4];
    uint16_t single_storage;
    uint16_t value;
    uint16_t expected;

    memset(&invalid, 0, sizeof(invalid));
    value = 0u;
    if(mos_ring_init(NULL, storage, 4u, sizeof(storage[0])) ||
       mos_ring_init(&invalid, NULL, 4u, sizeof(storage[0])) ||
       mos_ring_init(&invalid, storage, 4u, 0u) ||
       mos_ring_init(&invalid, storage, 0u, sizeof(storage[0])) ||
       mos_ring_init(&invalid, storage, 3u, sizeof(storage[0])) ||
       mos_ring_init(&invalid, storage, 32769u, sizeof(storage[0])) ||
       mos_ring_count(NULL) != 0u || mos_ring_free(NULL) != 0u ||
       mos_ring_overflow_count(NULL) != 0u ||
       mos_ring_push(NULL, &value) || mos_ring_pop(NULL, &value) ||
       mos_ring_peek(NULL, &value) ||
       mos_ring_push(&invalid, &value) || mos_ring_pop(&invalid, &value) ||
       mos_ring_peek(&invalid, &value))
    {
        return false;
    }
    mos_ring_reset(NULL);
    malformed.storage = (uint8_t *)storage;
    malformed.capacity = 0u;
    malformed.element_size = sizeof(storage[0]);
    malformed.head = 0u;
    malformed.tail = 0u;
    malformed.overflow_count = 0u;
    if(mos_ring_count(&malformed) != 0u ||
       mos_ring_push(&malformed, &value) ||
       mos_ring_pop(&malformed, &value) ||
       mos_ring_peek(&malformed, &value))
    {
        return false;
    }
    malformed.capacity = 4u;
    malformed.element_size = 0u;
    if(mos_ring_push(&malformed, &value) ||
       mos_ring_pop(&malformed, &value) ||
       mos_ring_peek(&malformed, &value))
    {
        return false;
    }
    malformed.storage = NULL;
    malformed.element_size = sizeof(storage[0]);
    if(mos_ring_count(&malformed) != 0u ||
       mos_ring_push(&malformed, &value) ||
       mos_ring_pop(&malformed, &value) ||
       mos_ring_peek(&malformed, &value))
    {
        return false;
    }

    if(!mos_ring_init(&single, &single_storage, 1u, sizeof(single_storage)) ||
       !mos_ring_push(&single, &value) || mos_ring_free(&single) != 0u ||
       mos_ring_push(&single, &value) || !mos_ring_pop(&single, &value) ||
       mos_ring_count(&single) != 0u)
    {
        return false;
    }

    if(mos_ring_init(&ring, storage, 3u, sizeof(storage[0])) ||
       mos_ring_init(&ring, storage, 0u, sizeof(storage[0])) ||
       !mos_ring_init(&ring, storage, 4u, sizeof(storage[0])))
    {
        return false;
    }
    if(mos_ring_push(&ring, NULL) || mos_ring_pop(&ring, NULL) ||
       mos_ring_peek(&ring, NULL) || mos_ring_peek(&ring, &value))
    {
        return false;
    }

    value = 10u;
    if(!mos_ring_push(&ring, &value)) { return false; }
    value = 20u;
    if(!mos_ring_push(&ring, &value) || !mos_ring_peek(&ring, &value) || value != 10u)
    {
        return false;
    }
    if(!mos_ring_pop(&ring, &value) || value != 10u || mos_ring_count(&ring) != 1u)
    {
        return false;
    }

    /* 跨 uint16 回绕写入互不相同的值，确认掩码下标仍连续。 */
    mos_ring_reset(&ring);
    ring.head = UINT16_MAX - 1u;
    ring.tail = UINT16_MAX - 1u;
    value = 100u;
    if(!mos_ring_push(&ring, &value) || !mos_ring_pop(&ring, &value) || value != 100u)
    {
        return false;
    }

    value = 1u;
    if(!mos_ring_push(&ring, &value)) { return false; }
    value = 2u;
    if(!mos_ring_push(&ring, &value)) { return false; }
    value = 3u;
    if(!mos_ring_push(&ring, &value)) { return false; }
    value = 4u;
    if(!mos_ring_push(&ring, &value) || mos_ring_push(&ring, &value) ||
       mos_ring_overflow_count(&ring) != 1u || mos_ring_free(&ring) != 0u)
    {
        return false;
    }
    ring.overflow_count = UINT32_MAX;
    if(mos_ring_push(&ring, &value) || ring.overflow_count != UINT32_MAX)
    {
        return false;
    }
    for(expected = 1u; expected <= 4u; expected++)
    {
        if(!mos_ring_pop(&ring, &value) || value != expected)
        {
            return false;
        }
    }
    ring.head = 5u;
    ring.tail = 0u;
    if(mos_ring_free(&ring) != 0u)
    {
        return false;
    }
    mos_ring_reset(&ring);
    return mos_ring_count(&ring) == 0u;
}
#endif

#if MOS_COMMON_ENABLE_CRC
/* 标准向量 "123456789"，以及 CRC-32 分段 update 与一次算完一致。 */
static bool test_crc(void)
{
    static const uint8_t text[] = "123456789";
    uint32_t state;

    if(mos_crc16_modbus(text, 9u) != UINT16_C(0x4B37) ||
       mos_crc16_ccitt_false(text, 9u) != UINT16_C(0x29B1) ||
       mos_crc32_ieee(text, 9u) != UINT32_C(0xCBF43926) ||
       mos_checksum_xor(NULL, 9u) != 0u ||
       mos_checksum_sum8(NULL, 9u) != 0u ||
       mos_checksum_xor(text, 0u) != 0u ||
       mos_checksum_sum8(text, 0u) != 0u ||
       mos_crc16_modbus(NULL, 9u) != MOS_CRC16_MODBUS_INIT ||
       mos_crc16_ccitt_false(NULL, 9u) != MOS_CRC16_CCITT_FALSE_INIT ||
       mos_crc32_ieee(NULL, 9u) != 0u ||
       mos_crc16_modbus_update(0x1234u, NULL, 9u) != 0x1234u ||
       mos_crc16_ccitt_false_update(0x5678u, NULL, 9u) != 0x5678u ||
       mos_crc32_ieee_update(UINT32_C(0x12345678), NULL, 9u) !=
           UINT32_C(0x12345678))
    {
        return false;
    }
    state = mos_crc32_ieee_update(MOS_CRC32_IEEE_INIT, text, 4u);
    state = mos_crc32_ieee_update(state, &text[4], 5u);
    return MOS_CRC32_IEEE_FINAL(state) == UINT32_C(0xCBF43926);
}
#endif

#if MOS_COMMON_ENABLE_FRAMER
/* 分隔符成帧、未 release 时 BUSY、溢出后同步、IDLE 空闲定界。 */
static bool test_framer(void)
{
    mos_framer_t framer;
    uint8_t buffer[4];
    const uint8_t *frame;
    uint16_t length;

    if(!mos_framer_init_delimiter(&framer, buffer, sizeof(buffer), '\n') ||
       mos_framer_put(&framer, 'o') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, 'k') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '\n') != MOS_FRAMER_FRAME_READY ||
       !mos_framer_frame(&framer, &frame, &length) ||
       length != 2u || memcmp(frame, "ok", 2u) != 0 ||
       mos_framer_put(&framer, 'x') != MOS_FRAMER_BUSY)
    {
        return false;
    }
    mos_framer_release(&framer);

    if(mos_framer_put(&framer, '1') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '2') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '3') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '4') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '5') != MOS_FRAMER_OVERFLOW ||
       mos_framer_put(&framer, '\n') != MOS_FRAMER_MORE ||
       framer.overflow_count != 1u)
    {
        return false;
    }

    if(!mos_framer_init_idle(&framer, buffer, sizeof(buffer)) ||
       mos_framer_put(&framer, 0x11u) != MOS_FRAMER_MORE ||
       mos_framer_idle(&framer) != MOS_FRAMER_FRAME_READY)
    {
        return false;
    }
    return true;
}

/* 边界与异常路径：非法 init、BUSY 丢帧计数、溢出重同步、饱和计数、reset/release。 */
static bool test_framer_edges(void)
{
    mos_framer_t framer;
    mos_framer_t invalid;
    uint8_t buffer[2];
    const uint8_t *frame = NULL;
    uint16_t length = 99u;

    memset(&invalid, 0, sizeof(invalid));
    if(mos_framer_init_fixed(NULL, buffer, sizeof(buffer), 1u) ||
       mos_framer_init_fixed(&framer, NULL, sizeof(buffer), 1u) ||
       mos_framer_init_fixed(&framer, buffer, 0u, 1u) ||
       mos_framer_init_fixed(&framer, buffer, sizeof(buffer), 0u) ||
       mos_framer_init_fixed(&framer, buffer, sizeof(buffer), 3u) ||
       mos_framer_init_delimiter(NULL, buffer, sizeof(buffer), '\n') ||
       mos_framer_init_delimiter(&framer, buffer, 0u, '\n') ||
       mos_framer_init_idle(NULL, buffer, sizeof(buffer)) ||
       mos_framer_init_idle(&framer, buffer, 0u) ||
       mos_framer_put(NULL, 'x') != MOS_FRAMER_BUSY ||
       mos_framer_put(&invalid, 'x') != MOS_FRAMER_BUSY ||
       mos_framer_idle(NULL) != MOS_FRAMER_BUSY ||
       mos_framer_frame(NULL, &frame, &length) ||
       mos_framer_frame(&invalid, &frame, &length) ||
       mos_framer_frame(&invalid, NULL, &length) ||
       mos_framer_frame(&invalid, &frame, NULL))
    {
        return false;
    }
    mos_framer_reset(NULL);
    mos_framer_release(NULL);

    if(!mos_framer_init_fixed(&framer, buffer, sizeof(buffer), 1u) ||
       mos_framer_frame(&framer, &frame, &length) ||
       mos_framer_put(&framer, 'a') != MOS_FRAMER_FRAME_READY ||
       mos_framer_put(&framer, 'b') != MOS_FRAMER_BUSY ||
       framer.busy_drop_count != 1u ||
       mos_framer_idle(&framer) != MOS_FRAMER_BUSY ||
       !mos_framer_frame(&framer, &frame, &length) ||
       frame != buffer || length != 1u || frame[0] != 'a')
    {
        return false;
    }
    framer.frame_count = UINT32_MAX;
    framer.busy_drop_count = UINT32_MAX;
    if(mos_framer_put(&framer, 'c') != MOS_FRAMER_BUSY ||
       framer.busy_drop_count != UINT32_MAX)
    {
        return false;
    }
    mos_framer_release(&framer);
    mos_framer_release(&framer);
    if(mos_framer_put(&framer, 'd') != MOS_FRAMER_FRAME_READY ||
       framer.frame_count != UINT32_MAX)
    {
        return false;
    }

    if(!mos_framer_init_delimiter(&framer, buffer, sizeof(buffer), '\n') ||
       mos_framer_put(&framer, '\n') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '1') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '2') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '3') != MOS_FRAMER_OVERFLOW ||
       !framer.dropping ||
       mos_framer_put(&framer, '4') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '\n') != MOS_FRAMER_MORE ||
       framer.dropping || framer.length != 0u ||
       mos_framer_put(&framer, 'x') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '\n') != MOS_FRAMER_FRAME_READY)
    {
        return false;
    }
    mos_framer_release(&framer);
    framer.overflow_count = UINT32_MAX;
    if(mos_framer_put(&framer, '1') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '2') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '3') != MOS_FRAMER_OVERFLOW ||
       framer.overflow_count != UINT32_MAX)
    {
        return false;
    }

    if(!mos_framer_init_idle(&framer, buffer, sizeof(buffer)) ||
       mos_framer_put(&framer, 'a') != MOS_FRAMER_MORE ||
       mos_framer_idle(&framer) != MOS_FRAMER_FRAME_READY ||
       mos_framer_idle(&framer) != MOS_FRAMER_BUSY ||
       !mos_framer_frame(&framer, &frame, &length) || length != 1u ||
       frame[0] != 'a')
    {
        return false;
    }
    mos_framer_release(&framer);
    if(mos_framer_idle(&framer) != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '1') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '2') != MOS_FRAMER_MORE ||
       mos_framer_put(&framer, '3') != MOS_FRAMER_OVERFLOW ||
       mos_framer_idle(&framer) != MOS_FRAMER_MORE ||
       framer.dropping || framer.length != 0u ||
       mos_framer_put(&framer, 'z') != MOS_FRAMER_MORE ||
       mos_framer_idle(&framer) != MOS_FRAMER_FRAME_READY)
    {
        return false;
    }
    mos_framer_reset(&framer);
    mos_framer_release(&framer);
    return !framer.ready && framer.length == 0u;
}
#endif

#if MOS_COMMON_ENABLE_SUPERVISOR
/* 跨 uint32 时间回绕的超时、required 失联禁喂狗、粘滞位与暂停恢复。 */
static bool test_supervisor(void)
{
    mos_supervisor_t supervisor;
    mos_supervisor_slot_t slots[3];
    uint32_t missing;

    if(!mos_supervisor_init(&supervisor, slots, 3u) ||
       !mos_supervisor_register(&supervisor, 0u, 10u, true, UINT32_MAX - 5u) ||
       !mos_supervisor_register(&supervisor, 1u, 20u, false, 0u) ||
       !mos_supervisor_check(&supervisor, 4u, &missing) || missing != 0u ||
       mos_supervisor_check(&supervisor, 6u, &missing) || missing != 1u ||
       slots[0].miss_count != 1u || mos_supervisor_sticky_missing(&supervisor) != 1u ||
       !mos_supervisor_alive(&supervisor, 0u, 6u) ||
       !mos_supervisor_check(&supervisor, 7u, &missing) ||
       !mos_supervisor_suspend(&supervisor, 0u) ||
       !mos_supervisor_resume(&supervisor, 0u, 100u))
    {
        return false;
    }
    mos_supervisor_clear_sticky(&supervisor, 1u);
    return mos_supervisor_sticky_missing(&supervisor) == 0u;
}

/* 边界与异常路径：非法参数、timeout 上界、miss_count 饱和、粘滞位累积与清除。 */
static bool test_supervisor_edges(void)
{
    mos_supervisor_t supervisor;
    mos_supervisor_t invalid = { NULL, 0u, 0u };
    mos_supervisor_slot_t slots[2];
    uint32_t missing = 0u;

    if(mos_supervisor_init(NULL, slots, 2u) ||
       mos_supervisor_init(&supervisor, NULL, 2u) ||
       mos_supervisor_init(&supervisor, slots, 0u) ||
       mos_supervisor_init(&supervisor, slots, 33u) ||
       mos_supervisor_check(&invalid, 0u, &missing) || missing != UINT32_MAX ||
       mos_supervisor_sticky_missing(NULL) != 0u)
    {
        return false;
    }
    mos_supervisor_clear_sticky(NULL, UINT32_MAX);
    if(!mos_supervisor_init(&supervisor, slots, 2u) ||
       mos_supervisor_register(NULL, 0u, 1u, true, 0u) ||
       mos_supervisor_register(&supervisor, 0u, 0u, true, 0u) ||
       mos_supervisor_register(&supervisor, 0u, UINT32_C(0x80000000), true, 0u) ||
       mos_supervisor_register(&supervisor, 2u, 1u, true, 0u) ||
       mos_supervisor_alive(NULL, 0u, 0u) ||
       mos_supervisor_alive(&supervisor, 0u, 0u) ||
       mos_supervisor_suspend(NULL, 0u) ||
       mos_supervisor_suspend(&supervisor, 0u) ||
       mos_supervisor_resume(NULL, 0u, 0u) ||
       mos_supervisor_resume(&supervisor, 0u, 0u) ||
       !mos_supervisor_register(&supervisor, 0u, 1u, true, UINT32_MAX) ||
       !mos_supervisor_register(&supervisor, 1u, 1u, false, 0u) ||
       !mos_supervisor_check(&supervisor, UINT32_MAX, NULL) ||
       !mos_supervisor_suspend(&supervisor, 0u) ||
       !mos_supervisor_check(&supervisor, 100u, &missing) || missing != 0u ||
       !mos_supervisor_resume(&supervisor, 0u, 100u) ||
       !mos_supervisor_check(&supervisor, 101u, &missing) || missing != 0u)
    {
        return false;
    }

    slots[0].miss_count = UINT32_MAX;
    if(mos_supervisor_check(&supervisor, 102u, &missing) ||
       missing != 1u || slots[0].miss_count != UINT32_MAX ||
       !mos_supervisor_alive(&supervisor, 0u, 102u) ||
       !mos_supervisor_check(&supervisor, 102u, &missing) ||
       missing != 0u ||
       !mos_supervisor_check(&supervisor, 102u, NULL) ||
       mos_supervisor_sticky_missing(&supervisor) != 3u)
    {
        return false;
    }
    mos_supervisor_clear_sticky(&supervisor, 1u);
    return mos_supervisor_sticky_missing(&supervisor) == 2u;
}
#endif

/* 依次执行各模块自测；任一失败返回 1，全过打印 ok 返回 0。 */
int main(void)
{
#if MOS_COMMON_ENABLE_RING
    if(!test_ring()) { return 1; }
#endif
#if MOS_COMMON_ENABLE_CRC
    if(!test_crc()) { return 1; }
#endif
#if MOS_COMMON_ENABLE_FRAMER
    if(!test_framer()) { return 1; }
    if(!test_framer_edges()) { return 1; }
#endif
#if MOS_COMMON_ENABLE_SUPERVISOR
    if(!test_supervisor()) { return 1; }
    if(!test_supervisor_edges()) { return 1; }
#endif
    puts("mos common selftest ok");
    return 0;
}
