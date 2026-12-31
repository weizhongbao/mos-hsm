/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_ring.h"

#if MOS_COMMON_ENABLE_RING

#include <limits.h>
#include <string.h>

/* 满队失败计数饱和递增，避免诊断计数回绕成 0 被误读成“从未溢出”。 */
static void ring_note_overflow(mos_ring_t *ring)
{
    if(ring->overflow_count != UINT32_MAX)
    {
        ring->overflow_count++;
    }
}

/* capacity 已保证为 2 的幂；uint16 序号回绕后掩码仍连续。 */
static uint16_t ring_index(const mos_ring_t *ring, uint16_t seq)
{
    return (uint16_t)(seq & (uint16_t)(ring->capacity - 1u));
}

/* 绑定外部存储区；capacity 必须为合法的 2 的幂（见 MOS_RING_CAPACITY_OK）。 */
bool mos_ring_init(mos_ring_t *ring, void *storage,
                   uint16_t capacity, uint16_t element_size)
{
    if(ring == NULL || storage == NULL || element_size == 0u ||
       !MOS_RING_CAPACITY_OK(capacity))
    {
        return false;
    }

    ring->storage = (uint8_t *)storage;
    ring->capacity = capacity;
    ring->element_size = element_size;
    ring->head = 0u;
    ring->tail = 0u;
    ring->overflow_count = 0u;
    return true;
}

/* 清空队列并复位溢出计数；head/tail 归零即视为空。 */
void mos_ring_reset(mos_ring_t *ring)
{
    if(ring != NULL)
    {
        ring->head = 0u;
        ring->tail = 0u;
        ring->overflow_count = 0u;
    }
}

/* 当前元素个数；未初始化或非法对象返回 0。 */
uint16_t mos_ring_count(const mos_ring_t *ring)
{
    if(ring == NULL || ring->storage == NULL || ring->capacity == 0u)
    {
        return 0u;
    }
    /* 无符号减法在 head 回绕越过 tail 时仍然等于已用数量。 */
    return (uint16_t)(ring->head - ring->tail);
}

/* 剩余空位数；序号损坏（used>capacity）时按无空位处理返回 0。 */
uint16_t mos_ring_free(const mos_ring_t *ring)
{
    uint16_t used = mos_ring_count(ring);

    /* used > capacity 只可能来自未 init 或并发破坏，当作没有空位。 */
    if(ring == NULL || used > ring->capacity)
    {
        return 0u;
    }
    return (uint16_t)(ring->capacity - used);
}

/* 入队一个元素（单生产者）；队满不覆盖、记 overflow 后返回 false。 */
bool mos_ring_push(mos_ring_t *ring, const void *element)
{
    uint16_t head;
    uint16_t tail;
    uint16_t index;

    if(ring == NULL || element == NULL || ring->storage == NULL ||
       ring->capacity == 0u || ring->element_size == 0u)
    {
        return false;
    }

    head = ring->head;
    tail = ring->tail;
    if((uint16_t)(head - tail) >= ring->capacity)
    {
        ring_note_overflow(ring);
        return false;
    }

    index = ring_index(ring, head);
    memcpy(&ring->storage[(uint32_t)index * ring->element_size],
           element, ring->element_size);
    /* 槽数据必须在 head 发布前对消费者可见。 */
    MOS_COMMON_MEMORY_BARRIER();
    ring->head = (uint16_t)(head + 1u);
    return true;
}

/* 出队最旧元素（单消费者）；空队返回 false，*element 不被改写。 */
bool mos_ring_pop(mos_ring_t *ring, void *element)
{
    uint16_t head;
    uint16_t tail;
    uint16_t index;

    if(ring == NULL || element == NULL || ring->storage == NULL ||
       ring->capacity == 0u || ring->element_size == 0u)
    {
        return false;
    }

    tail = ring->tail;
    head = ring->head;
    if(head == tail)
    {
        return false;
    }

    /* 先看到生产者发布的 head，再读对应槽，避免读到旧数据。 */
    MOS_COMMON_MEMORY_BARRIER();
    index = ring_index(ring, tail);
    memcpy(element, &ring->storage[(uint32_t)index * ring->element_size],
           ring->element_size);
    /* 复制完成后再释放槽，生产者才允许覆盖该位置。 */
    MOS_COMMON_MEMORY_BARRIER();
    ring->tail = (uint16_t)(tail + 1u);
    return true;
}

/* 只读复制最旧元素而不出队；空队返回 false。 */
bool mos_ring_peek(const mos_ring_t *ring, void *element)
{
    uint16_t tail;
    uint16_t index;

    if(ring == NULL || element == NULL || ring->storage == NULL ||
       ring->capacity == 0u || ring->element_size == 0u)
    {
        return false;
    }

    tail = ring->tail;
    if(ring->head == tail)
    {
        return false;
    }

    MOS_COMMON_MEMORY_BARRIER();
    index = ring_index(ring, tail);
    memcpy(element, &ring->storage[(uint32_t)index * ring->element_size],
           ring->element_size);
    return true;
}

/* 读取满队拒写的累计次数（饱和不清零）。 */
uint32_t mos_ring_overflow_count(const mos_ring_t *ring)
{
    return (ring == NULL) ? 0u : ring->overflow_count;
}

#endif /* MOS_COMMON_ENABLE_RING */
