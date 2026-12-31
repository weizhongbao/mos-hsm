/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * 故障快照：写入 .noinit（或普通 BSS）记录区，CRC 校验后跨复位可读。
 * ARM 路径可读 CFSR 等；host 用 capture() 注入 8 字帧即可自测。
 */
#include "mos_fault_record.h"

#if MOS_COMMON_ENABLE_FAULT_RECORD

#include "mos_crc.h"

#include <string.h>

#ifndef MOS_FAULT_RECORD_ATTR
#if defined(__ARMCC_VERSION) && (__ARMCC_VERSION >= 6010050)
/* AC6 (armlink)：需配合 scatter 文件中的 UNINIT 执行域使用 .bss.noinit，避免被启动代码清零。 */
#define MOS_FAULT_RECORD_ATTR __attribute__((section(".bss.noinit")))
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__arm__) || defined(__thumb__))
#define MOS_FAULT_RECORD_ATTR __attribute__((section(".noinit")))
#elif defined(__CC_ARM)
#define MOS_FAULT_RECORD_ATTR __attribute__((section(".noinit"), zero_init))
#else
#define MOS_FAULT_RECORD_ATTR
#endif
#endif

/* 全局唯一记录槽；链接脚本需提供 .noinit 才真正跨复位。 */
static mos_fault_record_t g_mos_fault_record MOS_FAULT_RECORD_ATTR;
static uint32_t g_mos_fault_record_valid;
static const uint32_t *g_mos_stack_low;
static const uint32_t *g_mos_stack_high;
static mos_fault_record_thread_name_t g_mos_name_provider;
static mos_fault_record_post_capture_t g_mos_post_capture;

static uint32_t mos_fault_record_crc(const mos_fault_record_t *record)
{
    return mos_crc32_ieee((const uint8_t *)record,
                          offsetof(mos_fault_record_t, crc32));
}

static void mos_fault_record_copy_string(char *destination, size_t capacity,
                                         const char *source)
{
    size_t length = 0u;
    if(source != NULL)
    {
        while((length + 1u) < capacity && (source[length] != '\0'))
        {
            destination[length] = source[length];
            ++length;
        }
    }
    destination[length] = '\0';
}

static void mos_fault_record_begin(mos_fault_reason_t reason)
{
    uint32_t sequence = 1u;
    if((g_mos_fault_record_valid != 0u) &&
       (g_mos_fault_record.magic == MOS_FAULT_RECORD_MAGIC) &&
       (g_mos_fault_record.crc32 == mos_fault_record_crc(&g_mos_fault_record)))
    {
        sequence = g_mos_fault_record.sequence + 1u;
        if(sequence == 0u)
        {
            sequence = 1u;
        }
    }
    memset(&g_mos_fault_record, 0, sizeof(g_mos_fault_record));
    g_mos_fault_record.magic = MOS_FAULT_RECORD_MAGIC;
    g_mos_fault_record.version = MOS_FAULT_RECORD_VERSION;
    g_mos_fault_record.sequence = sequence;
    g_mos_fault_record.reason = reason;
    if(g_mos_name_provider != NULL)
    {
        mos_fault_record_copy_string(g_mos_fault_record.thread_name,
                                     sizeof(g_mos_fault_record.thread_name),
                                     g_mos_name_provider());
    }
}

static void mos_fault_record_snapshot(uint32_t *frame, uint32_t exc_return)
{
    uintptr_t low = (uintptr_t)g_mos_stack_low;
    uintptr_t high = (uintptr_t)g_mos_stack_high;
    uintptr_t frame_address = (uintptr_t)frame;
    size_t offset_words = ((exc_return & (1u << 4)) == 0u) ? 26u : 8u;
    uintptr_t snapshot_address;
    size_t available;
    size_t count;

    if((frame == NULL) || (g_mos_stack_low == NULL) ||
       (g_mos_stack_high == NULL) || (high < low) || (frame_address < low) ||
       (frame_address > high))
    {
        return;
    }
    snapshot_address = frame_address + offset_words * sizeof(uint32_t);
    if((snapshot_address < frame_address) || (snapshot_address > high))
    {
        return;
    }
    available = (size_t)((high - snapshot_address) / sizeof(uint32_t));
    count = (available < MOS_FAULT_STACK_WORDS) ? available
                                                : MOS_FAULT_STACK_WORDS;
    if(count != 0u)
    {
        memcpy(g_mos_fault_record.stack, (const void *)snapshot_address,
               count * sizeof(uint32_t));
        g_mos_fault_record.stack_count = (uint32_t)count;
    }
}

#if defined(__CC_ARM)
/* ARMCC 内嵌汇编助手：GNU __asm__ volatile 语法 Keil AC5 不认。 */
__asm static uint32_t mos_fault_record_read_msp(void)
{
    mrs r0, msp
    bx lr
}
__asm static uint32_t mos_fault_record_read_psp(void)
{
    mrs r0, psp
    bx lr
}
__asm static void mos_fault_record_dsb(void)
{
    dsb
    bx lr
}
#endif

static void mos_fault_record_fill_mcu_regs(void)
{
#if defined(__CC_ARM)
    g_mos_fault_record.msp = mos_fault_record_read_msp();
    g_mos_fault_record.psp = mos_fault_record_read_psp();
#if !defined(__TARGET_ARCH_6S_M) && !defined(__ARM_ARCH_6M__) && !defined(__ARM_ARCH_8M_BASE__)
    g_mos_fault_record.cfsr = *(volatile uint32_t *)0xE000ED28u;
    g_mos_fault_record.hfsr = *(volatile uint32_t *)0xE000ED2Cu;
    g_mos_fault_record.mmfar = *(volatile uint32_t *)0xE000ED34u;
    g_mos_fault_record.bfar = *(volatile uint32_t *)0xE000ED38u;
#else
    g_mos_fault_record.cfsr = 0u;
    g_mos_fault_record.hfsr = 0u;
#endif
#elif defined(__ARM_ARCH) || defined(__arm__) || defined(__thumb__)
    __asm__ volatile("mrs %0, msp" : "=r"(g_mos_fault_record.msp));
    __asm__ volatile("mrs %0, psp" : "=r"(g_mos_fault_record.psp));
#if !defined(__TARGET_ARCH_6S_M) && !defined(__ARM_ARCH_6M__) && !defined(__ARM_ARCH_8M_BASE__)
    g_mos_fault_record.cfsr = *(volatile uint32_t *)0xE000ED28u;
    g_mos_fault_record.hfsr = *(volatile uint32_t *)0xE000ED2Cu;
    g_mos_fault_record.mmfar = *(volatile uint32_t *)0xE000ED34u;
    g_mos_fault_record.bfar = *(volatile uint32_t *)0xE000ED38u;
#else
    g_mos_fault_record.cfsr = 0u;
    g_mos_fault_record.hfsr = 0u;
#endif
#endif
}

static void mos_fault_record_finish(void)
{
    g_mos_fault_record.crc32 = mos_fault_record_crc(&g_mos_fault_record);
    g_mos_fault_record_valid = 1u;
    if(g_mos_post_capture != NULL)
    {
        g_mos_post_capture();
    }
#if defined(MOS_FAULT_RECORD_HALT_INSTEAD_OF_RESET)
#if defined(__CC_ARM)
    __breakpoint(0);
#elif defined(__arm__) || defined(__thumb__)
    __asm__ volatile("bkpt #0");
#endif
    for(;;)
    {
        MOS_COMMON_MEMORY_BARRIER();
    }
#elif defined(__CC_ARM)
    mos_fault_record_dsb();
    *(volatile uint32_t *)0xE000ED0Cu = 0x05FA0004u;
    mos_fault_record_dsb();
    for(;;)
    {
        MOS_COMMON_MEMORY_BARRIER();
    }
#elif defined(__arm__) || defined(__thumb__)
    __asm__ volatile("dsb 0xF" : : : "memory");
    *(volatile uint32_t *)0xE000ED0Cu = 0x05FA0004u;
    __asm__ volatile("dsb 0xF" : : : "memory");
    for(;;)
    {
        MOS_COMMON_MEMORY_BARRIER();
    }
#endif
}

static void mos_fault_record_apply_frame(uint32_t *stack_frame,
                                         uint32_t exc_return)
{
    uintptr_t frame_address = (uintptr_t)stack_frame;
    uintptr_t low = (uintptr_t)g_mos_stack_low;
    uintptr_t high = (uintptr_t)g_mos_stack_high;
    int bounds_ok;

    g_mos_fault_record.exc_return = exc_return;
    bounds_ok = (g_mos_stack_low != NULL) && (g_mos_stack_high != NULL) &&
                (high >= low) && ((high - low) >= (8u * sizeof(uint32_t))) &&
                (frame_address >= low) &&
                (frame_address <= (high - (8u * sizeof(uint32_t))));
#if !defined(__ARM_ARCH) && !defined(__arm__) && !defined(__thumb__)
    /* Host 单元测试未设置栈界时允许直接注入栈帧；MCU 侧必须先注册栈界防二次 Fault。 */
    if((g_mos_stack_low == NULL) && (g_mos_stack_high == NULL))
    {
        bounds_ok = 1;
    }
#endif
    if((stack_frame != NULL) &&
       ((frame_address & (sizeof(uint32_t) - 1u)) == 0u) && (bounds_ok != 0))
    {
        g_mos_fault_record.r0 = stack_frame[0];
        g_mos_fault_record.r1 = stack_frame[1];
        g_mos_fault_record.r2 = stack_frame[2];
        g_mos_fault_record.r3 = stack_frame[3];
        g_mos_fault_record.r12 = stack_frame[4];
        g_mos_fault_record.lr = stack_frame[5];
        g_mos_fault_record.pc = stack_frame[6];
        g_mos_fault_record.xpsr = stack_frame[7];
        mos_fault_record_snapshot(stack_frame, exc_return);
    }
    mos_fault_record_fill_mcu_regs();
    if(((exc_return & 4u) == 0u) && (stack_frame != NULL))
    {
        /* 裸汇编入口切至应急栈后当前 MSP 已非故障现场，用原始帧指针还原。 */
        g_mos_fault_record.msp = (uint32_t)frame_address;
    }
}

void mos_fault_record_init(void)
{
    g_mos_fault_record_valid =
        ((g_mos_fault_record.magic == MOS_FAULT_RECORD_MAGIC) &&
         (g_mos_fault_record.version == MOS_FAULT_RECORD_VERSION) &&
         (g_mos_fault_record.crc32 ==
          mos_fault_record_crc(&g_mos_fault_record)))
            ? 1u
            : 0u;
}

int mos_fault_record_valid(void)
{
    return g_mos_fault_record_valid != 0u;
}

const mos_fault_record_t *mos_fault_record_get(void)
{
    return mos_fault_record_valid() ? &g_mos_fault_record : NULL;
}

void mos_fault_record_clear(void)
{
    memset(&g_mos_fault_record, 0, sizeof(g_mos_fault_record));
    g_mos_fault_record_valid = 0u;
}

void mos_fault_record_set_hooks(mos_fault_record_thread_name_t name_provider,
                                mos_fault_record_post_capture_t post_capture)
{
    g_mos_name_provider = name_provider;
    g_mos_post_capture = post_capture;
}

void mos_fault_record_set_stack_bounds(const uint32_t *low,
                                       const uint32_t *high)
{
    if((low != NULL) && (high != NULL) &&
       ((uintptr_t)high >= (uintptr_t)low))
    {
        g_mos_stack_low = low;
        g_mos_stack_high = high;
    }
    else
    {
        g_mos_stack_low = NULL;
        g_mos_stack_high = NULL;
    }
}

void mos_fault_record_capture(mos_fault_reason_t reason,
                              const uint32_t *regs_or_null)
{
    mos_fault_record_begin(reason);
    if(regs_or_null != NULL)
    {
        /* 可移植路径：无 EXC_RETURN，不读栈尾；仅填 8 个核心寄存器。 */
        g_mos_fault_record.r0 = regs_or_null[0];
        g_mos_fault_record.r1 = regs_or_null[1];
        g_mos_fault_record.r2 = regs_or_null[2];
        g_mos_fault_record.r3 = regs_or_null[3];
        g_mos_fault_record.r12 = regs_or_null[4];
        g_mos_fault_record.lr = regs_or_null[5];
        g_mos_fault_record.pc = regs_or_null[6];
        g_mos_fault_record.xpsr = regs_or_null[7];
    }
    mos_fault_record_finish();
}

void mos_fault_record_capture_from_exception(uint32_t *stack_frame,
                                             uint32_t exc_return,
                                             mos_fault_reason_t reason)
{
    mos_fault_record_begin(reason);
    mos_fault_record_apply_frame(stack_frame, exc_return);
    mos_fault_record_finish();
}

void mos_fault_record_capture_assert(const char *file, int line)
{
    const char *basename = file;
    const char *cursor;
    mos_fault_record_begin(MOS_FAULT_REASON_ASSERT);
    if(file != NULL)
    {
        for(cursor = file; *cursor != '\0'; ++cursor)
        {
            if((*cursor == '/') || (*cursor == '\\'))
            {
                basename = cursor + 1;
            }
        }
    }
    mos_fault_record_copy_string(g_mos_fault_record.assert_file,
                                 sizeof(g_mos_fault_record.assert_file),
                                 basename);
    g_mos_fault_record.assert_line = (line < 0) ? 0u : (uint32_t)line;
    mos_fault_record_finish();
}

void mos_fault_record_capture_user(uint32_t code, uint32_t argument_a,
                                   uint32_t argument_b)
{
    mos_fault_record_begin(MOS_FAULT_REASON_USER);
    g_mos_fault_record.user_code = code;
    g_mos_fault_record.user_argument_a = argument_a;
    g_mos_fault_record.user_argument_b = argument_b;
    mos_fault_record_finish();
}

void mos_fault_record_capture_watchdog(const char *channel_name)
{
    mos_fault_record_begin(MOS_FAULT_REASON_WATCHDOG_STARVATION);
    mos_fault_record_copy_string(g_mos_fault_record.watchdog_channel,
                                 sizeof(g_mos_fault_record.watchdog_channel),
                                 channel_name);
    mos_fault_record_finish();
}

/* 不依赖 snprintf/浮点库；截断时仍 NUL 结尾，返回本应写入的字符数。 */
static size_t fr_append_str(char *buf, size_t cap, size_t pos, const char *s)
{
    size_t i;
    if(s == NULL)
    {
        s = "";
    }
    for(i = 0u; s[i] != '\0'; i++)
    {
        if((pos + 1u) < cap)
        {
            buf[pos] = s[i];
        }
        pos++;
    }
    return pos;
}

static size_t fr_append_u32(char *buf, size_t cap, size_t pos, uint32_t v,
                            unsigned width, int hex)
{
    char tmp[11];
    unsigned n = 0u;

    if(hex != 0)
    {
        do
        {
            unsigned d = (unsigned)(v & 0xFu);
            tmp[n++] = (char)((d < 10u) ? ('0' + (char)d) : ('A' + (char)(d - 10u)));
            v >>= 4u;
        } while((v != 0u) || (n < width));
    }
    else
    {
        do
        {
            tmp[n++] = (char)('0' + (char)(v % 10u));
            v /= 10u;
        } while((v != 0u) || (n < width));
    }
    while(n > 0u)
    {
        n--;
        if((pos + 1u) < cap)
        {
            buf[pos] = tmp[n];
        }
        pos++;
    }
    return pos;
}

size_t mos_fault_record_format(const mos_fault_record_t *record, char *buffer,
                               size_t size)
{
    size_t pos = 0u;

    if((record == NULL) || (buffer == NULL) || (size == 0u))
    {
        return 0u;
    }

    pos = fr_append_str(buffer, size, pos, "fault ");
    pos = fr_append_u32(buffer, size, pos, (uint32_t)record->reason, 1u, 0);
    pos = fr_append_str(buffer, size, pos, " sequence=");
    pos = fr_append_u32(buffer, size, pos, record->sequence, 1u, 0);
    pos = fr_append_str(buffer, size, pos, " pc=0x");
    pos = fr_append_u32(buffer, size, pos, record->pc, 8u, 1);
    pos = fr_append_str(buffer, size, pos, " lr=0x");
    pos = fr_append_u32(buffer, size, pos, record->lr, 8u, 1);
    pos = fr_append_str(buffer, size, pos, "\r\nr0=");
    pos = fr_append_u32(buffer, size, pos, record->r0, 8u, 1);
    pos = fr_append_str(buffer, size, pos, " r1=");
    pos = fr_append_u32(buffer, size, pos, record->r1, 8u, 1);
    pos = fr_append_str(buffer, size, pos, " r2=");
    pos = fr_append_u32(buffer, size, pos, record->r2, 8u, 1);
    pos = fr_append_str(buffer, size, pos, " r3=");
    pos = fr_append_u32(buffer, size, pos, record->r3, 8u, 1);
    pos = fr_append_str(buffer, size, pos, " r12=");
    pos = fr_append_u32(buffer, size, pos, record->r12, 8u, 1);
    pos = fr_append_str(buffer, size, pos, " xpsr=");
    pos = fr_append_u32(buffer, size, pos, record->xpsr, 8u, 1);
    pos = fr_append_str(buffer, size, pos, "\r\nexc_return=");
    pos = fr_append_u32(buffer, size, pos, record->exc_return, 8u, 1);
    pos = fr_append_str(buffer, size, pos, " msp=");
    pos = fr_append_u32(buffer, size, pos, record->msp, 8u, 1);
    pos = fr_append_str(buffer, size, pos, " psp=");
    pos = fr_append_u32(buffer, size, pos, record->psp, 8u, 1);
    pos = fr_append_str(buffer, size, pos, " cfsr=");
    pos = fr_append_u32(buffer, size, pos, record->cfsr, 8u, 1);
    pos = fr_append_str(buffer, size, pos, " hfsr=");
    pos = fr_append_u32(buffer, size, pos, record->hfsr, 8u, 1);
    pos = fr_append_str(buffer, size, pos, "\r\nthread=");
    pos = fr_append_str(buffer, size, pos, record->thread_name);
    pos = fr_append_str(buffer, size, pos, " watchdog=");
    pos = fr_append_str(buffer, size, pos, record->watchdog_channel);
    pos = fr_append_str(buffer, size, pos, " assert=");
    pos = fr_append_str(buffer, size, pos, record->assert_file);
    pos = fr_append_str(buffer, size, pos, ":");
    pos = fr_append_u32(buffer, size, pos, record->assert_line, 1u, 0);
    pos = fr_append_str(buffer, size, pos, " user=");
    pos = fr_append_u32(buffer, size, pos, record->user_code, 1u, 0);
    pos = fr_append_str(buffer, size, pos, ",");
    pos = fr_append_u32(buffer, size, pos, record->user_argument_a, 1u, 0);
    pos = fr_append_str(buffer, size, pos, ",");
    pos = fr_append_u32(buffer, size, pos, record->user_argument_b, 1u, 0);
    pos = fr_append_str(buffer, size, pos, " stack_words=");
    pos = fr_append_u32(buffer, size, pos, record->stack_count, 1u, 0);
    pos = fr_append_str(buffer, size, pos, "\r\ncrc32=");
    pos = fr_append_u32(buffer, size, pos, record->crc32, 8u, 1);

    if(size > 0u)
    {
        buffer[(pos < (size - 1u)) ? pos : (size - 1u)] = '\0';
    }
    return pos;
}

#endif /* MOS_COMMON_ENABLE_FAULT_RECORD */
