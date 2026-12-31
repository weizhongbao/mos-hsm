/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_framer.h"

#if MOS_COMMON_ENABLE_FRAMER

#include <limits.h>
#include <string.h>

/* 诊断计数饱和递增：到 UINT32_MAX 后不再加，避免回绕成 0。 */
static void sat_inc(uint32_t *value)
{
    if(*value != UINT32_MAX) { (*value)++; }
}

/* 三种 init 共用的初始化：校验非空与容量，清零结构体并绑定缓冲与模式。 */
static bool framer_init(mos_framer_t *framer, void *buffer, uint16_t capacity,
                        mos_framer_mode_t mode)
{
    if(framer == NULL || buffer == NULL || capacity == 0u)
    {
        return false;
    }

    memset(framer, 0, sizeof(*framer));
    framer->buffer = (uint8_t *)buffer;
    framer->capacity = capacity;
    framer->mode = mode;
    return true;
}

/* 定长模式：收满 frame_length 字节即成帧；frame_length 须在 (0, capacity] 内。 */
bool mos_framer_init_fixed(mos_framer_t *framer, void *buffer,
                           uint16_t capacity, uint16_t frame_length)
{
    if(frame_length == 0u || frame_length > capacity ||
       !framer_init(framer, buffer, capacity, MOS_FRAMER_MODE_FIXED))
    {
        return false;
    }
    framer->fixed_length = frame_length;
    return true;
}

/* 分隔符模式：delimiter 字节为帧边界，不计入载荷。 */
bool mos_framer_init_delimiter(mos_framer_t *framer, void *buffer,
                               uint16_t capacity, uint8_t delimiter)
{
    if(!framer_init(framer, buffer, capacity, MOS_FRAMER_MODE_DELIMITER))
    {
        return false;
    }
    framer->delimiter = delimiter;
    return true;
}

/* 空闲定界模式：由调用方在线路空闲时调 mos_framer_idle() 结束一帧。 */
bool mos_framer_init_idle(mos_framer_t *framer, void *buffer, uint16_t capacity)
{
    return framer_init(framer, buffer, capacity, MOS_FRAMER_MODE_IDLE);
}

/* 丢弃已累积数据并解除 ready/dropping，回到等帧状态；可安全传 NULL。 */
void mos_framer_reset(mos_framer_t *framer)
{
    if(framer != NULL)
    {
        framer->length = 0u;
        framer->ready = false;
        framer->dropping = false;
    }
}

/* length==0 不成帧：连续分隔符或空闲线上的 idle 都不产生空报文。 */
static mos_framer_result_t framer_complete(mos_framer_t *framer)
{
    if(framer->length == 0u)
    {
        return MOS_FRAMER_MORE;
    }
    framer->ready = true;
    sat_inc(&framer->frame_count);
    return MOS_FRAMER_FRAME_READY;
}

/*
 * 逐字节喂入接收流。ready 期间一律返回 BUSY 并计数；缓冲写满转
 * dropping 丢弃残帧；帧完成（定长收满或遇分隔符）返回 FRAME_READY。
 */
mos_framer_result_t mos_framer_put(mos_framer_t *framer, uint8_t byte)
{
    if(framer == NULL || framer->buffer == NULL || framer->capacity == 0u)
    {
        return MOS_FRAMER_BUSY;
    }
    if(framer->ready)
    {
        sat_inc(&framer->busy_drop_count);
        return MOS_FRAMER_BUSY;
    }

    /* 分隔符先于写入处理：它是边界，不是载荷。dropping 时用它重新同步。 */
    if(framer->mode == MOS_FRAMER_MODE_DELIMITER && byte == framer->delimiter)
    {
        if(framer->dropping)
        {
            framer->dropping = false;
            framer->length = 0u;
            return MOS_FRAMER_MORE;
        }
        return framer_complete(framer);
    }

    if(framer->dropping)
    {
        return MOS_FRAMER_MORE;
    }
    if(framer->length >= framer->capacity)
    {
        framer->dropping = true;
        framer->length = 0u;
        sat_inc(&framer->overflow_count);
        return MOS_FRAMER_OVERFLOW;
    }

    framer->buffer[framer->length++] = byte;
    if(framer->mode == MOS_FRAMER_MODE_FIXED &&
       framer->length == framer->fixed_length)
    {
        return framer_complete(framer);
    }
    return MOS_FRAMER_MORE;
}

/* 上报线路空闲；仅 IDLE 模式有效，用于结束当前帧或丢弃溢出残帧。 */
mos_framer_result_t mos_framer_idle(mos_framer_t *framer)
{
    if(framer == NULL || framer->mode != MOS_FRAMER_MODE_IDLE)
    {
        return MOS_FRAMER_BUSY;
    }
    if(framer->ready)
    {
        return MOS_FRAMER_BUSY;
    }
    /* 溢出后的半帧在空闲边界丢弃，下一轮 put 从空缓冲开始。 */
    if(framer->dropping)
    {
        framer->dropping = false;
        framer->length = 0u;
        return MOS_FRAMER_MORE;
    }
    return framer_complete(framer);
}

/* 取已成形帧的指针与长度；仅在 ready 时成功，缓冲在 release 前保持有效。 */
bool mos_framer_frame(const mos_framer_t *framer,
                      const uint8_t **data, uint16_t *length)
{
    if(framer == NULL || data == NULL || length == NULL || !framer->ready)
    {
        return false;
    }
    *data = framer->buffer;
    *length = framer->length;
    return true;
}

/* 消费完帧后释放缓冲：清 ready 与长度，允许下一次 put 写入。
 * 先清 length 再清 ready：两步之间被 ISR put 插入时，put 仍看到 ready
 * 置位、走 BUSY 计数丢弃，不会按已失效的 length 写入缓冲。 */
void mos_framer_release(mos_framer_t *framer)
{
    if(framer != NULL && framer->ready)
    {
        framer->length = 0u;
        framer->ready = false;
    }
}

#endif /* MOS_COMMON_ENABLE_FRAMER */
