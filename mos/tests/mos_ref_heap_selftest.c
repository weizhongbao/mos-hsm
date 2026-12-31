/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖堆后端引用计数：分配参数校验、retain/release 生命周期、finalizer 单次回调、
 * 非法指针与异构魔数拒绝、publish 多订阅者分发与失败回滚、堆耗尽。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I mos -I mos/tests \
 *       mos/mos_core.c mos/mos_hsm.c mos/mos_coop.c mos/mos_preempt.c \
 *       mos/mos_heap.c mos/mos_ref_heap.c mos/tests/mos_ref_heap_selftest.c
 */
#include "mos_ref_heap.h"
#include "mos_internal.h" /* mos_priv_get：测试侧直接弹出 AO 队列中的事件 */
#include "mos_port.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t finalizer_count; /* finalizer 累计调用次数 */
    void    *last_owner;      /* 最近一次 finalizer 收到的 owner */
    void    *last_payload;    /* 最近一次 finalizer 收到的 payload */
    uint32_t last_value;      /* 最近一次 finalizer 读到的 payload 内容 */
} test_ctx_t;

/* 最后释放回调：记录调用次数、owner/payload 指针与释放前 payload 的终值，
 * 用于验证 finalizer 只在最后一次 release 时以正确参数调用一次。 */
static void finalizer(void *owner, void *payload)
{
    test_ctx_t *ctx = (test_ctx_t *)owner;
    const uint32_t *value = (const uint32_t *)payload;

    if(ctx != NULL)
    {
        ctx->finalizer_count++;
        ctx->last_owner = owner;
        ctx->last_payload = payload;
        ctx->last_value = (value != NULL) ? *value : 0u;
    }
}

/* 伪造的“池后端”引用对象头部：字段布局与本模块内部头部一致，仅魔数换成
 * mos_ref 的 'RF'，用于验证两种后端的 payload 绝不可混用。 */
typedef struct {
    mos_heap_t           *heap;         /* 对应内部头部的回收堆指针 */
    mos_ref_finalizer_t   finalizer;    /* 对应内部头部的终结器 */
    void                 *owner;        /* 对应内部头部的 owner */
    uint16_t              refs;         /* 对应内部头部的引用计数 */
    uint16_t              payload_size; /* 对应内部头部的业务区大小 */
    uint16_t              magic;        /* 对应内部头部的魔数字段 */
} fake_rf_hdr_t;

#if MOS_ENABLE_PUBSUB
/* 订阅者 AO 的最小状态机：根状态吞掉所有事件，测试只关心队列内容。 */
static mos_evt_rc_t sink_handler(mos_ao_t *ao, const mos_evt_t *evt)
{
    (void)ao;
    (void)evt;
    return MOS_EVT_IGNORED;
}

/* 单根状态表：满足 mos_ao_init 的状态表校验即可。 */
static const mos_state_t s_sink_states[] = {
    MOS_STATE(MOS_HSM_ROOT_PARENT, sink_handler)
};
#endif

/* 主测试：覆盖分配参数校验、生命周期与 finalizer 时机、引用计数饱和、
 * 非法 payload 拒绝、堆耗尽、publish 分发/满队回滚/retain 失败回滚。 */
int main(void)
{
    enum { HEAP_BYTES = 1024u, TINY_BYTES = 96u, TEST_SIG = 7u };
    MOS_HEAP_DEF(heap, HEAP_BYTES);
    MOS_HEAP_DEF(tiny_heap, TINY_BYTES);
    test_ctx_t ctx;
    uint32_t *value;
    uint16_t free_initial;
    uint32_t i;

    memset(&ctx, 0, sizeof(ctx));
    assert(MOS_HEAP_INIT(heap));
    assert(MOS_HEAP_INIT(tiny_heap));
    free_initial = mos_heap_free_size(&heap);

    /* 参数校验：空堆、零长度、头+payload 超出 16 位上限均返回 NULL。 */
    assert(mos_ref_heap_alloc(NULL, 8u, NULL, NULL) == NULL);
    assert(mos_ref_heap_alloc(&heap, 0u, NULL, NULL) == NULL);
    assert(mos_ref_heap_alloc(&heap, UINT16_MAX, NULL, NULL) == NULL);
    /* 未初始化的堆：底层 mos_heap_alloc 直接拒绝，不消耗堆空间。 */
    {
        mos_heap_t cold_heap;

        memset(&cold_heap, 0, sizeof(cold_heap));
        assert(mos_ref_heap_alloc(&cold_heap, 8u, NULL, NULL) == NULL);
    }
    assert(mos_heap_free_size(&heap) == free_initial);

    /* 非法 payload：NULL、伪造 'RF' 魔数对象、全零内存一律拒绝。 */
    assert(mos_ref_heap_count(NULL) == 0u);
    assert(mos_ref_heap_retain(NULL) == NULL);
    assert(mos_ref_heap_release(NULL) == 0u);
    {
        struct { uint8_t guard[MOS_HEAP_ALIGN]; fake_rf_hdr_t hdr; uint8_t payload[8]; } fake;

        memset(&fake, 0, sizeof(fake));
        fake.hdr.heap = &heap;
        fake.hdr.refs = 1u;
        fake.hdr.magic = 0x5246u; /* 'RF'：mos_ref 池后端魔数，不等于 'RH' */
        assert(mos_ref_heap_count(fake.payload) == 0u);
        assert(mos_ref_heap_retain(fake.payload) == NULL);
        assert(mos_ref_heap_release(fake.payload) == 0u);
    }
    {
        uint8_t zeros[128];

        memset(zeros, 0, sizeof(zeros));
        /* 头部候选区域全零：magic==0，任何偏移解读都非本模块对象。 */
        assert(mos_ref_heap_count(zeros + 96u) == 0u);
        assert(mos_ref_heap_retain(zeros + 96u) == NULL);
        assert(mos_ref_heap_release(zeros + 96u) == 0u);
    }

    /* 生命周期：alloc→retain→release 配对，归零时 finalizer 恰一次且参数正确。 */
    value = (uint32_t *)mos_ref_heap_alloc(&heap, (uint16_t)sizeof(uint32_t),
                                           &ctx, finalizer);
    assert(value != NULL);
    assert(((uintptr_t)value % sizeof(void *)) == 0u); /* payload 按指针对齐 */
    *value = 0x12345678u;
    assert(mos_ref_heap_count(value) == 1u);
    assert(mos_ref_heap_retain(value) == value);
    assert(mos_ref_heap_count(value) == 2u);
    assert(mos_ref_heap_release(value) == 1u);
    assert(ctx.finalizer_count == 0u); /* 未归零前不得调用 finalizer */
    assert(mos_ref_heap_release(value) == 0u);
    assert(ctx.finalizer_count == 1u);
    assert(ctx.last_owner == (void *)&ctx);
    assert(ctx.last_payload == (void *)value);
    assert(ctx.last_value == 0x12345678u);

    /* 已回收对象：全部接口按非法处理，且整块已归还底层堆。 */
    assert(mos_ref_heap_count(value) == 0u);
    assert(mos_ref_heap_retain(value) == NULL);
    assert(mos_ref_heap_release(value) == 0u);
    assert(mos_heap_free_size(&heap) == free_initial);

    /* retain 上限：计数达到 UINT16_MAX 后再 retain 必须失败；配对释放归零。 */
    value = (uint32_t *)mos_ref_heap_alloc(&heap, 1u, NULL, NULL);
    assert(value != NULL);
    for(i = 1u; i < UINT16_MAX; ++i)
    {
        assert(mos_ref_heap_retain(value) == value);
    }
    assert(mos_ref_heap_count(value) == UINT16_MAX);
    assert(mos_ref_heap_retain(value) == NULL);
    for(i = UINT16_MAX; i > 0u; --i)
    {
        assert(mos_ref_heap_release(value) == (uint16_t)(i - 1u));
    }
    assert(mos_heap_free_size(&heap) == free_initial);

    /* 堆耗尽：小堆中连续分配直到 NULL；全部释放后堆恢复初始空闲量。 */
    {
        void *held[8];
        uint16_t tiny_free = mos_heap_free_size(&tiny_heap);
        uint32_t n = 0u;

        while(n < (uint32_t)(sizeof(held) / sizeof(held[0])) &&
              (held[n] = mos_ref_heap_alloc(&tiny_heap, 8u, NULL, NULL)) != NULL)
        {
            n++;
        }
        assert(n > 0u);
        assert(mos_ref_heap_alloc(&tiny_heap, 8u, NULL, NULL) == NULL);
        while(n > 0u)
        {
            n--;
            assert(mos_ref_heap_release(held[n]) == 0u);
        }
        assert(mos_heap_free_size(&tiny_heap) == tiny_free);
    }

#if MOS_ENABLE_PUBSUB
    {
        mos_ao_t sub1;
        mos_ao_t sub2;
        mos_ao_t sub3;
        mos_evt_t q1[1]; /* 容量 1，便于构造满队失败场景 */
        mos_evt_t q2[2];
        mos_evt_t q3[2];
        mos_evt_t evt1;
        mos_evt_t evt2;
        mos_evt_t evt3;
        const mos_ao_cfg_t cfg1 = {
            .name = "sub1", .user = NULL, .queue_buf = q1, .queue_size = 1u,
            .states = s_sink_states, .state_count = 1u,
            .initial = 0u, .prio = 1u, .pthre = 0u
        };
        const mos_ao_cfg_t cfg2 = {
            .name = "sub2", .user = NULL, .queue_buf = q2, .queue_size = 2u,
            .states = s_sink_states, .state_count = 1u,
            .initial = 0u, .prio = 2u, .pthre = 0u
        };
        const mos_ao_cfg_t cfg3 = {
            .name = "sub3", .user = NULL, .queue_buf = q3, .queue_size = 2u,
            .states = s_sink_states, .state_count = 1u,
            .initial = 0u, .prio = 3u, .pthre = 0u
        };

        assert(mos_init());
        assert(mos_ao_init(&sub1, &cfg1));
        mos_priv_ao_accept(&sub1);
        assert(mos_ao_init(&sub2, &cfg2));
        mos_priv_ao_accept(&sub2);
        assert(mos_ao_init(&sub3, &cfg3));
        mos_priv_ao_accept(&sub3);
        assert(mos_subscribe(&sub1, 0u));
        assert(mos_subscribe(&sub2, 0u));
        assert(mos_subscribe(&sub3, 0u));

        /* 合法 publish：3 个订阅者各得一份引用，evt.ptr 指向同一 payload。 */
        value = (uint32_t *)mos_ref_heap_alloc(&heap, 8u, &ctx, finalizer);
        assert(value != NULL);
        *value = 0xABCDEF01u;
        assert(mos_ref_heap_publish(0u, TEST_SIG, 0xA5u, value));
        assert(mos_ref_heap_count(value) == 4u); /* 调用方 1 + 订阅者 3 */
        assert(mos_priv_get(&sub1, &evt1));
        assert(mos_priv_get(&sub2, &evt2));
        assert(mos_priv_get(&sub3, &evt3));
        assert(evt1.ptr == (void *)value && evt2.ptr == (void *)value &&
               evt3.ptr == (void *)value);
        assert(evt1.sig == TEST_SIG && evt1.arg == 0xA5u &&
               evt1.dst == 1u && evt3.dst == 3u);
        /* 每个接收方消费完必须 release 一次。 */
        assert(mos_ref_heap_release(evt1.ptr) == 3u);
        assert(mos_ref_heap_release(evt2.ptr) == 2u);
        assert(mos_ref_heap_release(evt3.ptr) == 1u);
        assert(mos_ref_heap_release(value) == 0u);
        assert(ctx.finalizer_count == 2u);
        assert(ctx.last_payload == (void *)value);
        assert(ctx.last_value == 0xABCDEF01u);

        /* 非法参数：保留信号、越界 topic、NULL payload 全部拒绝且不改计数。 */
        value = (uint32_t *)mos_ref_heap_alloc(&heap, 4u, NULL, NULL);
        assert(value != NULL);
        assert(!mos_ref_heap_publish(0u, MOS_SIG_ENTRY, 0u, value));
        assert(!mos_ref_heap_publish(MOS_TOPIC_MAX, TEST_SIG, 0u, value));
        assert(!mos_ref_heap_publish(0u, TEST_SIG, 0u, NULL));
        assert(mos_ref_heap_count(value) == 1u);

        /* 任一订阅者满队：publish 失败、计数不变、其余订阅者收不到副本。 */
        assert(mos_post(&sub1, TEST_SIG, 0u, NULL)); /* q1 容量 1 → 满 */
        assert(!mos_ref_heap_publish(0u, TEST_SIG, 0u, value));
        assert(mos_ref_heap_count(value) == 1u);
        assert(!mos_priv_get(&sub2, &evt2)); /* 全无：sub2/sub3 未收到 */
        assert(!mos_priv_get(&sub3, &evt3));
        assert(mos_priv_get(&sub1, &evt1)); /* 弹出占位的 post 事件 */

        /* retain 中途失败：第 2 份引用 acquire 失败时回滚第 1 份，计数复原。 */
        for(i = 1u; i < (uint32_t)UINT16_MAX - 1u; ++i)
        {
            assert(mos_ref_heap_retain(value) == value);
        }
        assert(mos_ref_heap_count(value) == (uint16_t)(UINT16_MAX - 1u));
        assert(!mos_ref_heap_publish(0u, TEST_SIG, 0u, value));
        assert(mos_ref_heap_count(value) == (uint16_t)(UINT16_MAX - 1u));
        assert(!mos_priv_get(&sub1, &evt1)); /* 回滚后任何队列均无新增事件 */
        assert(!mos_priv_get(&sub2, &evt2));
        assert(!mos_priv_get(&sub3, &evt3));
        for(i = (uint32_t)UINT16_MAX - 1u; i > 0u; --i)
        {
            assert(mos_ref_heap_release(value) == (uint16_t)(i - 1u));
        }
        assert(mos_heap_free_size(&heap) == free_initial);
    }
#endif

    puts("mos ref_heap selftest ok");
    return 0;
}
