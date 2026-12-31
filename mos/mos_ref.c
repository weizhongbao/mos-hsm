/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_ref.h"
#include "mos_internal.h"
#include "mos_port.h"

#include <stddef.h>
#include <string.h>

/* mos_ref.h 的 MOS_REF_BLOCK_* 宏须与 mos_ref_hdr_t 同步。 */
/* 引用对象头部：紧贴在 payload 前面存放。
 * 这样 payload 指针可以直接交给业务代码，而回收逻辑仍能找回池和计数。
 */
typedef struct mos_ref_hdr_s {
    mos_pool_t           *pool;         /* 回收 payload 时归还的固定块池 */
    mos_ref_finalizer_t   finalizer;    /* refs 到零后调用；可为 NULL */
    void                 *owner;        /* 交给 finalizer 的应用上下文 */
    uint16_t              refs;         /* 当前持有者数量；在 MOS 临界区内更新 */
    uint16_t              payload_size; /* 业务区大小，单位字节 */
    uint16_t              magic;        /* 对象有效性标记 */
} mos_ref_hdr_t;

typedef struct mos_ref_hdr_align_probe_s {
    char byte;
    mos_ref_hdr_t header;
} mos_ref_hdr_align_probe_t;

typedef char mos_ref_hdr_size_check[
    (sizeof(mos_ref_hdr_t) == MOS_REF_BLOCK_HEADER_SIZE) ? 1 : -1];
typedef char mos_ref_hdr_alignment_check[
    (offsetof(mos_ref_hdr_align_probe_t, header) == MOS_REF_BLOCK_ALIGNMENT) ? 1 : -1];

/* 头部魔数，用于识别 payload 是否来自本模块。 */
#define MOS_REF_MAGIC  0x5246u  /* 'RF' */
/* 16 位对齐向上取整。当前用于描述 payload/头部布局时的辅助计算。 */
#define MOS_REF_ALIGN_UP(x, a)  ((((uint16_t)(x)) + ((uint16_t)(a) - 1u)) & (uint16_t)~((uint16_t)(a) - 1u))

#if MOS_ENABLE_PUBSUB
/* publish 托管的引用获取：为每个订阅者 retain 一次。 */
static bool ref_publish_acquire(void *payload)
{
    return mos_ref_retain(payload) != NULL;
}

/* publish 失败回滚或消费方路径的引用释放。 */
static void ref_publish_release(void *payload)
{
    (void)mos_ref_release(payload);
}

/* 引用计数安全版 publish：每个订阅者一份引用，任一失败全部回滚、不投递。 */
bool mos_ref_publish(uint8_t topic, mos_sig_t sig,
                     uint32_t arg, void *payload)
{
    return mos_priv_publish_managed(topic, sig, arg, payload,
                                    ref_publish_acquire,
                                    ref_publish_release);
}
#endif

/* 由 payload 指针回推到头部。payload 必须来自本模块分配。 */
static mos_ref_hdr_t *mos_ref_hdr_from_payload(const void *payload)
{
    if(payload == NULL)
    {
        return NULL;
    }

    return (mos_ref_hdr_t *)((uint8_t *)payload - sizeof(mos_ref_hdr_t));
}

/* 校验头部是否仍然有效，避免把普通指针误当成引用对象。 */
static bool mos_ref_hdr_valid(const mos_ref_hdr_t *hdr)
{
    return (hdr != NULL) && (hdr->magic == MOS_REF_MAGIC) && (hdr->pool != NULL);
}

/* 分配流程：
 * 1. 从池中申请一个固定块
 * 2. 在块头部写入引用计数元数据
 * 3. 返回 payload 起始地址给业务侧
 */
void *mos_ref_alloc(mos_pool_t *pool, uint16_t payload_size,
                    void *owner, mos_ref_finalizer_t finalizer)
{
    mos_ref_hdr_t *hdr;
    uint32_t need;
    uint16_t block_size;

    if(pool == NULL || payload_size == 0u)
    {
        return NULL;
    }

    block_size = mos_pool_block_size(pool);
    /* 手工字节池不保证类型对齐；在分配/写入头部之前拒绝不安全布局。 */
    {
        struct ref_align_probe { char byte; mos_ref_hdr_t header; };
        const size_t alignment = offsetof(struct ref_align_probe, header);
        if(pool->mem == NULL || (uintptr_t)pool->mem % alignment != 0u ||
           block_size % alignment != 0u)
        {
            return NULL;
        }
    }
    need = (uint32_t)sizeof(mos_ref_hdr_t) + (uint32_t)payload_size;
    if((need > UINT16_MAX) || ((uint32_t)block_size < need))
    {
        return NULL;
    }

    hdr = (mos_ref_hdr_t *)mos_pool_alloc(pool);
    if(hdr == NULL)
    {
        return NULL;
    }

    memset(hdr, 0, block_size);
    hdr->pool = pool;
    hdr->finalizer = finalizer;
    hdr->owner = owner;
    hdr->refs = 1u;
    hdr->payload_size = payload_size;
    hdr->magic = MOS_REF_MAGIC;
    return (uint8_t *)hdr + sizeof(mos_ref_hdr_t);
}

/* 仅增加引用计数，不复制 payload。 */
void *mos_ref_retain(void *payload)
{
    mos_crit_token_t key = mos_critical_enter_save();
    mos_ref_hdr_t *hdr = mos_ref_hdr_from_payload(payload);

    if(!mos_ref_hdr_valid(hdr) || hdr->refs == 0u || hdr->refs == UINT16_MAX)
    {
        mos_critical_exit_restore(key);
        return NULL;
    }

    hdr->refs++;
    mos_critical_exit_restore(key);
    return payload;
}

/* 释放一次引用：归零时先清 magic、再调终结器、最后把块还给池；返回剩余计数。 */
uint16_t mos_ref_release(void *payload)
{
    mos_crit_token_t key = mos_critical_enter_save();
    mos_ref_hdr_t *hdr = mos_ref_hdr_from_payload(payload);
    mos_pool_t *pool;
    mos_ref_finalizer_t finalizer;
    void *owner;
    uint16_t left;

    if(!mos_ref_hdr_valid(hdr) || hdr->refs == 0u)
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

    pool = hdr->pool;
    finalizer = hdr->finalizer;
    owner = hdr->owner;
    hdr->magic = 0u;
    mos_critical_exit_restore(key);

    if(finalizer != NULL)
    {
        finalizer(owner, payload);
    }
    mos_pool_free(pool, hdr);
    return 0u;
}

/* 查询引用计数；payload 非法或非本模块对象返回 0。 */
uint16_t mos_ref_count(const void *payload)
{
    mos_crit_token_t key = mos_critical_enter_save();
    const mos_ref_hdr_t *hdr = mos_ref_hdr_from_payload(payload);
    uint16_t refs = 0u;

    if(mos_ref_hdr_valid(hdr))
    {
        refs = hdr->refs;
    }
    mos_critical_exit_restore(key);
    return refs;
}

/* 查询业务 payload 大小。 */
uint16_t mos_ref_size(const void *payload)
{
    mos_crit_token_t key = mos_critical_enter_save();
    const mos_ref_hdr_t *hdr = mos_ref_hdr_from_payload(payload);
    uint16_t size = 0u;

    if(mos_ref_hdr_valid(hdr))
    {
        size = hdr->payload_size;
    }
    mos_critical_exit_restore(key);
    return size;
}

/* 查询 owner 指针。 */
void *mos_ref_owner(const void *payload)
{
    mos_crit_token_t key = mos_critical_enter_save();
    const mos_ref_hdr_t *hdr = mos_ref_hdr_from_payload(payload);
    void *owner = NULL;

    if(mos_ref_hdr_valid(hdr))
    {
        owner = hdr->owner;
    }
    mos_critical_exit_restore(key);
    return owner;
}

/* 判断 payload 是否仍然有效。 */
bool mos_ref_valid(const void *payload)
{
    mos_crit_token_t key = mos_critical_enter_save();
    const mos_ref_hdr_t *hdr = mos_ref_hdr_from_payload(payload);
    bool valid = mos_ref_hdr_valid(hdr);

    mos_critical_exit_restore(key);
    return valid;
}
