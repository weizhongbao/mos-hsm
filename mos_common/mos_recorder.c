/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_recorder.h"

#include <stddef.h>
#include <limits.h>

#if MOS_COMMON_ENABLE_RECORDER

/* 绑定外部记录数组并复位全部状态；capacity 为 0 或指针为空则拒绝。 */
bool mos_recorder_init(mos_recorder_t *r, mos_record_t *storage, uint16_t capacity)
{
    if(r == NULL || storage == NULL || capacity == 0u)
    {
        return false;
    }
    r->records = storage;
    r->capacity = capacity;
    mos_recorder_clear(r);
    return true;
}

/* 写入一条记录；写满后循环覆盖最旧槽并饱和累计 overwritten；冻结时拒写。 */
bool mos_recorder_put(mos_recorder_t *r, const mos_record_t *record)
{
    if(r == NULL || record == NULL || r->records == NULL ||
       r->capacity == 0u || r->frozen)
    {
        return false;
    }

    r->records[r->next] = *record;
    /* 显式回绕，避免 next+1 在 capacity==65535 时 uint16 溢出。 */
    r->next = (r->next == r->capacity - 1u) ? 0u : (uint16_t)(r->next + 1u);
    if(r->count < r->capacity)
    {
        r->count++;
    }
    else if(r->overwritten != UINT32_MAX)
    {
        r->overwritten++;
    }
    return true;
}

/* 按时间序读取：index 0 为最旧记录，index>=count 返回 false。 */
bool mos_recorder_read(const mos_recorder_t *r, uint16_t index, mos_record_t *out)
{
    uint32_t slot;

    if(r == NULL || out == NULL || r->records == NULL || index >= r->count)
    {
        return false;
    }

    /*
     * 未写满时记录从下标 0 起连续存放；写满后 next 指向最旧槽。
     * 用 32 位做 next+index，避免两个 uint16 相加溢出后再取模。
     */
    slot = (r->count == r->capacity) ? r->next : 0u;
    slot = (slot + index) % r->capacity;
    *out = r->records[slot];
    return true;
}

/* 设置/解除冻结标志；冻结期间 put 一律失败，用于现场保护。 */
void mos_recorder_freeze(mos_recorder_t *r, bool frozen)
{
    if(r != NULL)
    {
        r->frozen = frozen;
    }
}

/* 复位写指针、计数与覆盖统计，并解除冻结；不清 storage 内容。 */
void mos_recorder_clear(mos_recorder_t *r)
{
    if(r != NULL)
    {
        r->next = 0u;
        r->count = 0u;
        r->overwritten = 0u;
        r->frozen = false;
    }
}

#endif /* MOS_COMMON_ENABLE_RECORDER */
