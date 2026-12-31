/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_ref_heap.h"
#include "mos_internal.h"
#include "mos_port.h"

#include <stddef.h>
#include <string.h>

/* 引用对象头部：紧贴在 payload 前面存放。
 * 布局与 mos_ref 的头部保持一致，仅把固定块池指针换成变长堆指针；
 * 这样 payload 指针可以直接交给业务代码，而回收逻辑仍能找回堆和计数。
 */
typedef struct mos_ref_heap_hdr_s {
    mos_heap_t           *heap;         /* 回收 payload 时归还的变长堆 */
    mos_ref_finalizer_t   finalizer;    /* refs 到零后调用；可为 NULL */
    void                 *owner;        /* 交给 finalizer 的应用上下文 */
    uint16_t              refs;         /* 当前持有者数量；在 MOS 临界区内更新 */
    uint16_t              payload_size; /* 业务区大小，单位字节；保留供诊断 */
    uint16_t              magic;        /* 对象有效性标记 */
} mos_ref_heap_hdr_t;

typedef struct mos_ref_heap_hdr_align_probe_s {
    char byte;
    mos_ref_heap_hdr_t header;
} mos_ref_heap_hdr_align_probe_t;

/* mos_heap_alloc 返回按 MOS_HEAP_ALIGN 对齐的地址，必须满足头部对齐要求；
 * 满足后 payload 起始地址（紧贴头部之后）同样按头部类型对齐，与 mos_ref 一致。 */
#define MOS_REF_HEAP_HDR_STRIDE \
    ((sizeof(mos_ref_heap_hdr_t) + ((size_t)MOS_HEAP_ALIGN - 1u)) & \
     ~((size_t)MOS_HEAP_ALIGN - 1u))

typedef char mos_ref_heap_hdr_align_check[
    (MOS_HEAP_ALIGN % offsetof(mos_ref_heap_hdr_align_probe_t, header) == 0u)
        ? 1 : -1];
typedef char mos_ref_heap_hdr_stride_check[
    (MOS_REF_HEAP_HDR_STRIDE % (size_t)MOS_HEAP_ALIGN == 0u) ? 1 : -1];

/* 头部魔数，用于识别 payload 是否来自本模块。
 * 与 mos_ref 的 MOS_REF_MAGIC('RF' 0x5246) 不同：
 * 两种后端的对象绝不可混用，靠魔数在接口入口处拒绝。 */
#define MOS_REF_HEAP_MAGIC  0x5248u  /* 'RH' */

#if MOS_ENABLE_PUBSUB
/* publish 托管的引用获取：为每个订阅者 retain 一次。 */
static bool ref_heap_publish_acquire(void *payload)
{
    return mos_ref_heap_retain(payload) != NULL;
}

/* publish 失败回滚或消费方路径的引用释放。 */
static void ref_heap_publish_release(void *payload)
{
    (void)mos_ref_heap_release(payload);
}

/* 引用计数安全版 publish：每个订阅者一份引用，任一失败全部回滚、不投递。 */
bool mos_ref_heap_publish(uint8_t topic, mos_sig_t sig,
                          uint32_t arg, void *payload)
{
    if(mos_ref_heap_count(payload) == 0u)
    {
        return false;
    }
    return mos_priv_publish_managed(topic, sig, arg, payload,
                                    ref_heap_publish_acquire,
                                    ref_heap_publish_release);
}
#endif

/* 由 payload 指针回推到头部。payload 必须来自本模块分配。 */
static mos_ref_heap_hdr_t *mos_ref_heap_hdr_from_payload(const void *payload)
{
    uintptr_t addr = (uintptr_t)payload;

    if((payload == NULL) ||
       (addr < (uintptr_t)MOS_REF_HEAP_HDR_STRIDE) ||
       ((addr & ((uintptr_t)MOS_HEAP_ALIGN - 1u)) != 0u))
    {
        return NULL;
    }

    return (mos_ref_heap_hdr_t *)(void *)((uint8_t *)(uintptr_t)payload -
                                          MOS_REF_HEAP_HDR_STRIDE);
}

/* 校验头部是否仍然有效，避免把普通指针或 mos_ref 对象误当成本模块对象。 */
static bool mos_ref_heap_hdr_valid(const mos_ref_heap_hdr_t *hdr)
{
    return (hdr != NULL) && (hdr->magic == MOS_REF_HEAP_MAGIC) &&
           (hdr->heap != NULL);
}

/* 分配流程：
 * 1. 按“头部 + payload”实际字节数从堆中申请一个变长块
 * 2. 在块头部写入引用计数元数据
 * 3. 返回 payload 起始地址给业务侧
 */
void *mos_ref_heap_alloc(mos_heap_t *heap, uint16_t payload_size,
                         void *owner, mos_ref_finalizer_t finalizer)
{
    mos_ref_heap_hdr_t *hdr;
    uint32_t need;

    if(heap == NULL || payload_size == 0u)
    {
        return NULL;
    }

    need = (uint32_t)MOS_REF_HEAP_HDR_STRIDE + (uint32_t)payload_size;
    /* 堆单块容量上限为 UINT16_MAX；头 + payload 超出后直接拒绝。 */
    if(need > UINT16_MAX)
    {
        return NULL;
    }

    hdr = (mos_ref_heap_hdr_t *)mos_heap_alloc(heap, need);
    if(hdr == NULL)
    {
        return NULL;
    }

    memset(hdr, 0, need);
    hdr->heap = heap;
    hdr->finalizer = finalizer;
    hdr->owner = owner;
    hdr->refs = 1u;
    hdr->payload_size = payload_size;
    hdr->magic = MOS_REF_HEAP_MAGIC;
    return (uint8_t *)hdr + MOS_REF_HEAP_HDR_STRIDE;
}

/* 仅增加引用计数，不复制 payload。 */
void *mos_ref_heap_retain(void *payload)
{
    mos_crit_token_t key = mos_critical_enter_save();
    mos_ref_heap_hdr_t *hdr = mos_ref_heap_hdr_from_payload(payload);

    if(!mos_ref_heap_hdr_valid(hdr) || hdr->refs == 0u ||
       hdr->refs == UINT16_MAX)
    {
        mos_critical_exit_restore(key);
        return NULL;
    }

    hdr->refs++;
    mos_critical_exit_restore(key);
    return payload;
}

/* 释放一次引用：归零时先清 magic、再调终结器、最后把块还给堆；返回剩余计数。 */
uint16_t mos_ref_heap_release(void *payload)
{
    mos_crit_token_t key = mos_critical_enter_save();
    mos_ref_heap_hdr_t *hdr = mos_ref_heap_hdr_from_payload(payload);
    mos_heap_t *heap;
    mos_ref_finalizer_t finalizer;
    void *owner;
    uint16_t left;

    if(!mos_ref_heap_hdr_valid(hdr) || hdr->refs == 0u)
    {
        mos_critical_exit_restore(key);
        return 0u;
    }

    hdr->refs--;
    left = hdr->refs;
    if(left != 0u)
    {
        mos_critical_exit_restore(key);
        return left;
    }

    heap = hdr->heap;
    finalizer = hdr->finalizer;
    owner = hdr->owner;
    hdr->magic = 0u;
    mos_critical_exit_restore(key);

    if(finalizer != NULL)
    {
        finalizer(owner, payload);
    }
    (void)mos_heap_free(heap, hdr);
    return 0u;
}

/* 查询引用计数；payload 非法或非本模块对象返回 0。 */
uint16_t mos_ref_heap_count(const void *payload)
{
    mos_crit_token_t key = mos_critical_enter_save();
    const mos_ref_heap_hdr_t *hdr = mos_ref_heap_hdr_from_payload(payload);
    uint16_t refs = 0u;

    if(mos_ref_heap_hdr_valid(hdr))
    {
        refs = hdr->refs;
    }
    mos_critical_exit_restore(key);
    return refs;
}
