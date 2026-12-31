/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#ifndef MOS_REF_HEAP_H
#define MOS_REF_HEAP_H

/*
 * MOS 引用计数对象（变长堆后端）
 *
 * 用途：
 * - 给 mos_heap 分配出来的变长块附加引用计数头
 * - 适合尺寸连续变化的 event payload、零拷贝缓冲，以及跨 AO 共享
 * - 按 payload 实际大小分配，不会像固定块池那样为最大尺寸预留内存
 * - finalizer 只在最后一次 release 时调用一次
 *
 * 内存布局：
 * - [ref 头部][payload 数据]
 * - 返回给调用者的是 payload 起始地址，不暴露头部
 * - 只有通过本模块 API 释放，才能保证 finalizer 和堆回收顺序正确
 *
 * 与 mos_ref 的关系（重要）：
 * - mos_ref 以 mos_pool 固定块池为后端，本模块以 mos_heap 变长堆为后端
 * - 两个模块使用不同的头部魔数（本模块 'RH'，mos_ref 为 'RF'），底层
 *   回收路径也不同；一种后端分配出来的 payload 绝不可传给另一套 API，
 *   每个 payload 必须明确只选择一种后端
 * - 尺寸种类少且固定、或位于 ISR/高频路径时用 mos_ref；尺寸连续变化、
 *   池块浪费明显时用本模块（堆分配/回收会线性扫描，不建议在 ISR 调用）
 *
 * 用法举例：
 *
 *   // 1. 先建一个变长堆
 *   MOS_HEAP_DEF(g_rx_heap, 1024u);
 *   (void)MOS_HEAP_INIT(g_rx_heap);
 *
 *   // 2. 析构函数：最后一次 release 时由本模块调用
 *   static void rx_frame_done(void *owner, void *payload)
 *   {
 *       app_rx_ao_t *ao = (app_rx_ao_t *)owner;
 *       uint8_t *frame = (uint8_t *)payload;
 *       (void)ao;
 *       (void)frame;
 *       // 通知 AO 数据已回收，或清理关联资源
 *   }
 *
 *   // 3. 从堆中分配带引用计数的 payload（初始引用计数为 1）
 *   void *frame = mos_ref_heap_alloc(&g_rx_heap, 64u, &my_ao, rx_frame_done);
 *   if(frame == NULL) { return; }
 *   memcpy(frame, raw_data, 64u);
 *
 *   // 4. 按 topic 发布：每个订阅者获得一份引用，失败会自动回滚
 *   (void)mos_ref_heap_publish(TOPIC_RX, SIG_RX_FRAME, 0u, frame);
 *
 *   // 5. 各持有方用完后 release；最后一个 release 自动调 rx_frame_done 并还堆
 *   (void)mos_ref_heap_release(frame);
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mos_ref.h"   /* 复用 mos_ref_finalizer_t，保持两种后端回调签名一致 */
#include "mos_heap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 堆引用对象 API：
 * - 调用者：投递端与接收 AO；上下文：任务上下文（堆分配/回收需线性扫描
 *   块链，不建议在 ISR 中调用；计数更新在 MOS 临界区内完成）
 * - alloc 返回初始引用计数为 1 的 payload；payload_size 不含内部头
 * - owner 和 finalizer 由该对象保存至最后一次 release；回调收到的
 *   payload 不含头
 * - 每次成功发布由接收方持有一份引用，处理完必须 release；最后一次
 *   release 先调 finalizer 再把整块归还底层堆
 * - 仅可传入本模块分配且尚存有效引用的 payload（或 NULL）；任意野指针、
 *   低地址/未对齐指针或 mos_ref（池后端）payload 不可传入（对已释放或
 *   魔数/对齐不符的合法可读对象，count/release 返回 0，retain 返回 NULL）
 */
void *mos_ref_heap_alloc(mos_heap_t *heap, uint16_t payload_size,
                         void *owner, mos_ref_finalizer_t finalizer);
/* 引用计数加 1，返回原 payload；非法对象或计数饱和返回 NULL。 */
void *mos_ref_heap_retain(void *payload);
/* 引用计数减 1；减到 0 时自动执行 finalizer 并归还底层堆，返回剩余计数。 */
uint16_t mos_ref_heap_release(void *payload);
/* 查询当前引用计数；无效 payload 返回 0。 */
uint16_t mos_ref_heap_count(const void *payload);
#if MOS_ENABLE_PUBSUB
/* 按 topic 全有或全无发布引用对象（语义同 mos_ref_publish）：
 * - 每个订阅者获得一份引用，调用方原引用保持不变
 * - 任一队列满或 retain 失败时不会入队，并自动回滚临时引用
 * - 每个成功接收者处理完 evt.ptr 后必须 release 一次
 */
bool mos_ref_heap_publish(uint8_t topic, mos_sig_t sig,
                          uint32_t arg, void *payload);
#endif

#ifdef __cplusplus
}
#endif

#endif /* MOS_REF_HEAP_H */
