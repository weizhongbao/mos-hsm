/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_REF_H
#define MOS_REF_H

/*
 * MOS 引用计数对象
 *
 * 用途：
 * - 给 mos_pool 分配出来的固定块附加引用计数头
 * - 适合 event payload、零拷贝缓冲，以及通过 ref_post/ref_publish 跨 AO 共享
 * - finalizer 只在最后一次 release 时调用一次
 *
 * 内存布局：
 * - [ref 头部][payload 数据]
 * - 返回给调用者的是 payload 起始地址，不暴露头部
 * - 只有通过本模块 API 释放，才能保证 finalizer 和池回收顺序正确
 *
 * 用法举例：
 *
 *   // 1. 先有一个固定块池
 *   MOS_POOL_DEF(g_rx_pool, 128, 4);
 *
 *   // 2. 析构函数：最后一次 release 时由 ref 模块调用
 *   static void rx_frame_done(void *owner, void *payload)
 *   {
 *       app_rx_ao_t *ao = (app_rx_ao_t *)owner;
 *       uint8_t *frame = (uint8_t *)payload;
 *       (void)ao;
 *       // 通知 AO 数据已回收，或清理关联资源
 *   }
 *
 *   // 3. 从池中分配带引用计数的 payload
 *   void *frame = mos_ref_alloc(&g_rx_pool, 64, &my_ao, rx_frame_done);
 *   if (frame == NULL) { return; }
 *   memcpy(frame, raw_data, 64);
 *
 *   // 4. 每次成功投递都为接收者增加一份引用；失败会自动回滚
 *   (void)mos_ref_post(&ao_logger, SIG_RX_FRAME, 0u, frame);
 *   (void)mos_ref_post(&ao_parser, SIG_RX_FRAME, 0u, frame);
 *
 *   // 5. 本 AO 用完后 release，最后一个 release 会自动调 rx_frame_done
 *   mos_ref_release(frame);
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mos.h"
#include "mos_pool.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*mos_ref_finalizer_t)(void *owner, void *payload);

/* 以下布局须与 mos_ref_hdr_t 同步。 */
#define MOS_REF_BLOCK_HEADER_SIZE \
    (sizeof(struct { mos_pool_t *pool; mos_ref_finalizer_t finalizer; void *owner; \
                    uint16_t refs; uint16_t payload_size; uint16_t magic; }))
#define MOS_REF_BLOCK_ALIGNMENT \
    (offsetof(struct { char byte; struct { mos_pool_t *pool; mos_ref_finalizer_t finalizer; \
                        void *owner; uint16_t refs; uint16_t payload_size; uint16_t magic; } header; }, header))
#define MOS_REF_BLOCK_SIZE(payload_) \
    (((MOS_REF_BLOCK_HEADER_SIZE + (size_t)(payload_) + MOS_REF_BLOCK_ALIGNMENT - 1u) / \
      MOS_REF_BLOCK_ALIGNMENT) * MOS_REF_BLOCK_ALIGNMENT)

/* 引用对象 API：
 * - 调用者：投递端与接收 AO；上下文：任务或可调用 MOS 临界区的 ISR
 * - alloc 返回初始引用计数为 1 的 payload；payload_size 不含内部头
 * - owner 和 finalizer 由该对象保存至最后一次 release；回调收到的 payload 不含头
 * - 每次成功投递/发布由接收方持有一份引用，处理完必须 release；最后一次 release 归还池
 * - 普通事件指针不可传给这些接口；非法 payload 的查询返回 0、NULL 或 false
 */
void *mos_ref_alloc(mos_pool_t *pool, uint16_t payload_size,
                    void *owner, mos_ref_finalizer_t finalizer);
/* 引用计数加 1，返回原 payload；非法对象返回 NULL。 */
void *mos_ref_retain(void *payload);
/* 引用计数减 1；减到 0 时自动执行 finalizer 并归还底层池。 */
uint16_t mos_ref_release(void *payload);
/* 为一次成功的 AO 投递增加一份接收者引用；入队失败会自动回滚。
 * 调用方仍持有原引用，接收者处理完 evt.ptr 后必须 release 一次。
 */
static inline bool mos_ref_post(mos_ao_t *ao, mos_sig_t sig,
                                uint32_t arg, void *payload)
{
    void *queued;

    if(sig >= MOS_SIG_CANCELLED)
    {
        return false;
    }
    queued = mos_ref_retain(payload);
    if(queued == NULL)
    {
        return false;
    }
    if(!mos_post(ao, sig, arg, queued))
    {
        (void)mos_ref_release(queued);
        return false;
    }
    return true;
}
#if MOS_ENABLE_PUBSUB
/* 按 topic 全有或全无发布引用对象：
 * - 每个订阅者获得一份引用，调用方原引用保持不变
 * - 任一队列满或 retain 失败时不会入队，并自动回滚临时引用
 * - 每个成功接收者处理完 evt.ptr 后必须 release 一次
 */
bool mos_ref_publish(uint8_t topic, mos_sig_t sig,
                     uint32_t arg, void *payload);
#endif
/* 查询当前引用计数；无效 payload 返回 0。 */
uint16_t mos_ref_count(const void *payload);
/* 查询业务数据区大小（字节）；无效 payload 返回 0。 */
uint16_t mos_ref_size(const void *payload);
/* 查询创建时保存的 owner 指针；无效 payload 返回 NULL。 */
void *mos_ref_owner(const void *payload);
/* 判断 payload 是否仍然有效。 */
bool mos_ref_valid(const void *payload);

#ifdef __cplusplus
}
#endif

#endif /* MOS_REF_H */
