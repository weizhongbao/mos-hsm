/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_supervisor.h"

#if MOS_COMMON_ENABLE_SUPERVISOR

#include <limits.h>
#include <string.h>

/* 槽位有效条件：对象已初始化、id 在容量内且该槽已注册。 */
static bool valid_slot(const mos_supervisor_t *supervisor, uint8_t id)
{
    return supervisor != NULL && supervisor->slots != NULL &&
           id < supervisor->capacity && supervisor->slots[id].registered;
}

/* 清零外部槽数组并绑定；capacity 不得超过 MOS_SUPERVISOR_MAX_SLOTS。 */
bool mos_supervisor_init(mos_supervisor_t *supervisor,
                         mos_supervisor_slot_t *slots, uint8_t capacity)
{
    if(supervisor == NULL || slots == NULL || capacity == 0u ||
       capacity > MOS_SUPERVISOR_MAX_SLOTS)
    {
        return false;
    }
    memset(slots, 0, (size_t)capacity * sizeof(slots[0]));
    supervisor->slots = slots;
    supervisor->capacity = capacity;
    supervisor->sticky_missing_mask = 0u;
    return true;
}

/* 注册监控槽并以 now_ms 作为首次报活时刻；重复注册即整体重置该槽。 */
bool mos_supervisor_register(mos_supervisor_t *supervisor, uint8_t id,
                             uint32_t timeout_ms, bool required,
                             uint32_t now_ms)
{
    mos_supervisor_slot_t *slot;

    /* timeout 上限 INT32_MAX，与无符号回绕比较配套，见 check()。 */
    if(supervisor == NULL || supervisor->slots == NULL ||
       id >= supervisor->capacity || timeout_ms == 0u ||
       timeout_ms > INT32_MAX)
    {
        return false;
    }
    slot = &supervisor->slots[id];
    memset(slot, 0, sizeof(*slot));
    slot->timeout_ms = timeout_ms;
    slot->last_alive_ms = now_ms;
    slot->registered = true;
    slot->required = required;
    return true;
}

/* 报活：刷新 last_alive_ms 并清 missing 标志；未注册槽返回 false。 */
bool mos_supervisor_alive(mos_supervisor_t *supervisor,
                          uint8_t id, uint32_t now_ms)
{
    mos_supervisor_slot_t *slot;

    if(!valid_slot(supervisor, id)) { return false; }
    slot = &supervisor->slots[id];
    slot->last_alive_ms = now_ms;
    slot->missing = false;
    return true;
}

/* 暂停监控该槽：check 时跳过超时判定，同时清 missing。 */
bool mos_supervisor_suspend(mos_supervisor_t *supervisor, uint8_t id)
{
    if(!valid_slot(supervisor, id)) { return false; }
    supervisor->slots[id].suspended = true;
    supervisor->slots[id].missing = false;
    return true;
}

/* 恢复监控，以 now_ms 重新起算超时窗口并清 missing。 */
bool mos_supervisor_resume(mos_supervisor_t *supervisor,
                           uint8_t id, uint32_t now_ms)
{
    if(!valid_slot(supervisor, id)) { return false; }
    supervisor->slots[id].last_alive_ms = now_ms;
    supervisor->slots[id].suspended = false;
    supervisor->slots[id].missing = false;
    return true;
}

/*
 * 周期巡检所有已注册且未暂停的槽：*required_missing_mask 输出必需槽的
 * 失联位图；失联仅在边沿计 miss_count 并置粘滞位。返回值 true 表示
 * 没有必需槽失联；对象未初始化时掩码给 UINT32_MAX 并返回 false。
 */
bool mos_supervisor_check(mos_supervisor_t *supervisor, uint32_t now_ms,
                          uint32_t *required_missing_mask)
{
    uint32_t missing = 0u;
    uint8_t id;

    if(supervisor == NULL || supervisor->slots == NULL)
    {
        if(required_missing_mask != NULL) { *required_missing_mask = UINT32_MAX; }
        return false;
    }

    for(id = 0u; id < supervisor->capacity; id++)
    {
        mos_supervisor_slot_t *slot = &supervisor->slots[id];
        bool timed_out;

        if(!slot->registered || slot->suspended) { continue; }
        /*
         * 无符号减法：now 回绕后差值仍是经过的毫秒数。
         * timeout <= INT32_MAX，刚报活时差值不会大到被判超时。
         */
        timed_out = (uint32_t)(now_ms - slot->last_alive_ms) > slot->timeout_ms;
        if(timed_out && !slot->missing)
        {
            /* 只在进入失联的边沿计数，持续失联不会每个 check 都 +1。 */
            slot->missing = true;
            if(slot->miss_count != UINT32_MAX) { slot->miss_count++; }
            supervisor->sticky_missing_mask |= (UINT32_C(1) << id);
        }
        /* missing 置位后持续计入禁喂：last_alive 固定后，时间差越过 2^32 回绕
         * 会短暂回到 <=timeout 区间，只看 timed_out 会让长期失联的必需槽
         * 在每个回绕周期误放行一次喂狗。报活/暂停/恢复时 missing 被清。 */
        if((timed_out || slot->missing) && slot->required)
        {
            missing |= (UINT32_C(1) << id);
        }
    }

    if(required_missing_mask != NULL) { *required_missing_mask = missing; }
    return missing == 0u;
}

/* 读取曾失联槽的粘滞位图；粘滞位只能由 clear_sticky 清除。 */
uint32_t mos_supervisor_sticky_missing(const mos_supervisor_t *supervisor)
{
    return (supervisor == NULL) ? 0u : supervisor->sticky_missing_mask;
}

/* 按位掩码清除粘滞失联位：mask 置 1 的位被清掉。 */
void mos_supervisor_clear_sticky(mos_supervisor_t *supervisor, uint32_t mask)
{
    if(supervisor != NULL) { supervisor->sticky_missing_mask &= ~mask; }
}

#endif /* MOS_COMMON_ENABLE_SUPERVISOR */
