/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* 覆盖 A/B 配置页提交、回滚、校验和读写故障注入。
 * 构建：gcc -std=c99 -Wall -Wextra -Werror -I . -I ../mos_common mos_cfg_ab.c ../mos_common/mos_crc.c mos_cfg_ab_selftest.c -o mos_cfg_ab_selftest
 */
#include "mos_cfg_ab.h"

#include <stdio.h>
#include <string.h>

#define TEST_PAGE_SIZE 128u
#define TEST_PAGE_A    0x1000u
#define TEST_PAGE_B    0x2000u

typedef struct
{
    uint32_t baud;
    uint16_t addr;
    uint16_t flags;
} test_cfg_t;

MOS_CFG_AB_RECORD(test_rec_t, test_cfg_t);

static uint8_t s_page_a[TEST_PAGE_SIZE];
static uint8_t s_page_b[TEST_PAGE_SIZE];
static test_rec_t s_rec;
static uint8_t s_check_fail;
static uint8_t s_fail_erase_a;
static uint8_t s_fail_erase_b;
static uint8_t s_fail_write_a;
static uint8_t s_fail_write_b;
static uint8_t s_fail_read_a;
static uint8_t s_fail_read_b;
static uint8_t s_fail_read_tail_a;
static uint8_t s_corrupt_full_read_b;
static uint8_t s_fail_lock;

/* 把模拟 Flash 地址映射到对应的内存页缓冲，越界返回 NULL。 */
static uint8_t *page_ptr(uint32_t addr)
{
    if((addr >= TEST_PAGE_A) && (addr < (TEST_PAGE_A + TEST_PAGE_SIZE)))
    {
        return &s_page_a[addr - TEST_PAGE_A];
    }
    if((addr >= TEST_PAGE_B) && (addr < (TEST_PAGE_B + TEST_PAGE_SIZE)))
    {
        return &s_page_b[addr - TEST_PAGE_B];
    }
    return 0;
}

/* 模拟页擦除，并按测试注入地址/页号故障。 */
static int fake_erase(uint32_t addr, uint16_t page_index)
{
    uint8_t *p = page_ptr(addr);
    (void)page_index;
    if((addr == TEST_PAGE_A) && (s_fail_erase_a != 0u))
    {
        --s_fail_erase_a;
        return -1;
    }
    if((addr == TEST_PAGE_B) && (s_fail_erase_b != 0u))
    {
        --s_fail_erase_b;
        return -1;
    }
    if(p == 0)
    {
        return -1;
    }
    memset(p, 0xFF, TEST_PAGE_SIZE);
    return 0;
}

/* 模拟 Flash 只能把位从 1 写为 0；支持按测试配置失败。 */
static int fake_write(uint32_t addr, const void *data, uint16_t len)
{
    uint8_t *p = page_ptr(addr);
    const uint8_t *src = (const uint8_t *)data;
    uint16_t i;

    if((addr >= TEST_PAGE_A) && (addr < TEST_PAGE_A + TEST_PAGE_SIZE) &&
       (s_fail_write_a != 0u))
    {
        --s_fail_write_a;
        return -1;
    }
    if((addr >= TEST_PAGE_B) && (addr < TEST_PAGE_B + TEST_PAGE_SIZE) &&
       (s_fail_write_b != 0u))
    {
        --s_fail_write_b;
        return -1;
    }
    if((p == 0) || (data == 0) || (len == 0u))
    {
        return -1;
    }
    for(i = 0u; i < len; ++i)
    {
        if((uint8_t)(p[i] | src[i]) != p[i])
        {
            return -1; /* NOR Flash 不允许未擦除时从 0 编程回 1。 */
        }
        p[i] &= src[i];
    }
    return 0;
}

/* 从内存页读取并应用指定的短读/损坏故障注入。 */
static int fake_read(uint32_t addr, void *buf, uint16_t len)
{
    uint8_t *p = page_ptr(addr);
    if((addr > TEST_PAGE_A) && (addr < TEST_PAGE_A + TEST_PAGE_SIZE) &&
       (s_fail_read_tail_a != 0u))
    {
        --s_fail_read_tail_a;
        return -1;
    }
    if((addr >= TEST_PAGE_A) && (addr < TEST_PAGE_A + TEST_PAGE_SIZE) &&
       (s_fail_read_a != 0u))
    {
        --s_fail_read_a;
        return -1;
    }
    if((addr >= TEST_PAGE_B) && (addr < TEST_PAGE_B + TEST_PAGE_SIZE) &&
       (s_fail_read_b != 0u))
    {
        --s_fail_read_b;
        return -1;
    }
    if((p == 0) || (buf == 0) || (len == 0u))
    {
        return -1;
    }
    memcpy(buf, p, len);
    if((addr == TEST_PAGE_B) && (len == (uint16_t)sizeof(test_rec_t)) &&
       (s_corrupt_full_read_b != 0u))
    {
        --s_corrupt_full_read_b;
        ((uint8_t *)buf)[offsetof(test_rec_t, payload)] ^= 0x01u;
    }
    return 0;
}

/* 模拟解锁指定 Flash 页，并可按页号注入失败。 */
static int fake_unlock(uint16_t page_index)
{
    (void)page_index;
    return 0;
}

/* 模拟重新锁定 Flash 页，并可按页号注入失败。 */
static int fake_lock(uint16_t page_index)
{
    (void)page_index;
    if(s_fail_lock != 0u)
    {
        --s_fail_lock;
        return -1;
    }
    return 0;
}

/* 默认配置回调：空白设备时填充一套合法的出厂参数。 */
static void cfg_default(void *p)
{
    test_cfg_t *cfg = (test_cfg_t *)p;
    cfg->baud = 9600u;
    cfg->addr = 1u;
    cfg->flags = 0u;
}

/* 业务校验回调：地址/波特率越界或 s_check_fail 置位、flags 为 0xDEAD 时判无效。 */
static int cfg_check(const void *p)
{
    const test_cfg_t *cfg = (const test_cfg_t *)p;

    if((s_check_fail != 0u) || (cfg->flags == 0xDEADu))
    {
        return -1;
    }
    if((cfg->addr == 0u) || (cfg->addr > 247u) || (cfg->baud == 0u))
    {
        return -1;
    }
    return 0;
}

/* 把两页模拟 Flash 全部擦除并清零所有故障注入计数。 */
static void wipe_flash(void)
{
    memset(s_page_a, 0xFF, sizeof(s_page_a));
    memset(s_page_b, 0xFF, sizeof(s_page_b));
    s_fail_erase_a = 0u;
    s_fail_erase_b = 0u;
    s_fail_write_a = 0u;
    s_fail_write_b = 0u;
    s_fail_read_a = 0u;
    s_fail_read_b = 0u;
    s_fail_read_tail_a = 0u;
    s_corrupt_full_read_b = 0u;
    s_fail_lock = 0u;
}

/* 用指定页布局参数初始化 cfg_ab 模块并返回初始化结果。 */
static int setup_layout(uint16_t format_version, uint32_t page_a_addr,
                        uint32_t page_b_addr, uint16_t page_size)
{
    const mos_cfg_ab_port_t port = {
        page_a_addr, page_b_addr, page_size, 0u, 1u,
        fake_erase, fake_write, fake_read, fake_unlock, fake_lock
    };
    mos_cfg_ab_desc_t desc = MOS_CFG_AB_DESC(test_rec_t, &s_rec, format_version,
                                             cfg_default, cfg_check);

    memset(&s_rec, 0, sizeof(s_rec));
    s_check_fail = 0u;
    return mos_cfg_ab_init(&port, &desc);
}

/* 用默认测试页布局初始化 cfg_ab 模块。 */
static int setup(uint16_t format_version)
{
    return setup_layout(format_version, TEST_PAGE_A, TEST_PAGE_B, TEST_PAGE_SIZE);
}

/* 测试侧独立实现的 CRC16-IBM，用于与被测模块的 CRC 交叉验证。 */
static uint16_t test_crc16(const uint8_t *data, uint16_t len, uint16_t crc)
{
    uint16_t i;
    uint8_t bit;

    for(i = 0u; i < len; ++i)
    {
        crc ^= data[i];
        for(bit = 0u; bit < 8u; ++bit)
        {
            crc = ((crc & 1u) != 0u) ?
                  (uint16_t)((crc >> 1) ^ 0xA001u) : (uint16_t)(crc >> 1);
        }
    }
    return crc;
}

/* 按记录格式计算 CRC：跳过 crc 与 commit 字段，覆盖头和尾部两段。 */
static uint16_t test_record_crc(const test_rec_t *rec)
{
    const uint8_t *bytes = (const uint8_t *)rec;
    uint16_t tail_off = (uint16_t)(MOS_CFG_AB_COMMIT_OFF + 2u);
    uint16_t crc = test_crc16(bytes, MOS_CFG_AB_CRC_OFF, 0xFFFFu);

    return test_crc16(bytes + tail_off,
                      (uint16_t)(sizeof(*rec) - tail_off), crc);
}

/* 在指定页上手工构造一条带正确 CRC 和 commit 标记的合法配置记录。 */
static int make_valid_page(uint32_t page_addr, uint32_t sequence,
                           uint16_t version, const test_cfg_t *cfg)
{
    test_rec_t rec;
    uint16_t idx = (page_addr == TEST_PAGE_A) ? 0u : 1u;
    uint16_t after_len = (uint16_t)(sizeof(rec) - MOS_CFG_AB_COMMIT_OFF - 2u);

    memset(&rec, 0, sizeof(rec));
    rec.magic = MOS_CFG_AB_MAGIC;
    rec.format_version = version;
    rec.header_size = (uint16_t)offsetof(test_rec_t, payload);
    rec.record_size = (uint16_t)sizeof(rec);
    rec.payload_size = (uint16_t)sizeof(rec.payload);
    rec.sequence = sequence;
    rec.commit = MOS_CFG_AB_COMMIT_MARK;
    rec.payload = *cfg;
    rec.crc = test_record_crc(&rec);

    if(fake_erase(page_addr, idx) != 0) return -1;
    if(fake_write(page_addr, &rec, MOS_CFG_AB_COMMIT_OFF) != 0) return -1;
    if(fake_write(page_addr + MOS_CFG_AB_COMMIT_OFF + 2u,
                  (const uint8_t *)&rec + MOS_CFG_AB_COMMIT_OFF + 2u,
                  after_len) != 0) return -1;
    return fake_write(page_addr + MOS_CFG_AB_COMMIT_OFF,
                      (const uint8_t *)&rec + MOS_CFG_AB_COMMIT_OFF, 2u);
}

/* 打印失败编号并返回该编号作为测试退出码。 */
static int fail(int code)
{
    printf("mos cfg_ab selftest fail %d\n", code);
    return code;
}

/* 主测试：覆盖页布局校验、默认加载、双页交替提交、损坏回退、
 * 读写/擦除/锁页故障注入、序号回绕、版本不兼容和 save 语义。 */
int main(void)
{
    test_cfg_t *edit;
    const test_cfg_t *view;
    test_cfg_t cfg;
    uint8_t erased = 0xFFu;

    if(offsetof(test_rec_t, payload) != sizeof(mos_cfg_ab_hdr_t))
    {
        return fail(100);
    }

    /* 页面必须完整落在地址空间内且互不重叠；首尾相接是合法布局。 */
    if(setup_layout(1u, TEST_PAGE_A, TEST_PAGE_A, TEST_PAGE_SIZE) !=
       MOS_CFG_AB_ERR_ARG) return fail(58);
    if(setup_layout(1u, TEST_PAGE_A, TEST_PAGE_A + 64u, TEST_PAGE_SIZE) !=
       MOS_CFG_AB_ERR_ARG) return fail(59);
    if(setup_layout(1u, TEST_PAGE_A + 64u, TEST_PAGE_A, TEST_PAGE_SIZE) !=
       MOS_CFG_AB_ERR_ARG) return fail(60);
    if(setup_layout(1u, UINT32_MAX - 63u, TEST_PAGE_B, TEST_PAGE_SIZE) !=
       MOS_CFG_AB_ERR_ARG) return fail(61);
    if(setup_layout(1u, TEST_PAGE_A, TEST_PAGE_A + TEST_PAGE_SIZE,
                    TEST_PAGE_SIZE) == MOS_CFG_AB_ERR_ARG) return fail(62);

    /* 首次空白必须明确报告 DEFAULTED/EMPTY，而不是伪装成正常加载。 */
    wipe_flash();
    if(setup(1u) != MOS_CFG_AB_DEFAULTED)
    {
        return fail(1);
    }
    if((s_rec.payload.baud != 9600u) || (mos_cfg_ab_from_flash() != 0u) ||
       (mos_cfg_ab_active_slot() != 0xFFu) || (mos_cfg_ab_sequence() != 0u) ||
       (mos_cfg_ab_load_status() != MOS_CFG_AB_LOAD_DEFAULT_EMPTY))
    {
        return fail(2);
    }

    /* 第一次提交写 A；第二次写 B 后必须保留 A 的上一世代。 */
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    if(edit == 0) return fail(3);
    edit->baud = 115200u;
    edit->addr = 17u;
    edit->flags = 0xA5A5u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_OK) return fail(4);
    if((mos_cfg_ab_from_flash() == 0u) || (mos_cfg_ab_active_slot() != 0u) ||
       (mos_cfg_ab_sequence() != 1u))
    {
        return fail(5);
    }
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    edit->baud = 38400u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_OK) return fail(6);
    if((mos_cfg_ab_active_slot() != 1u) || (mos_cfg_ab_sequence() != 2u))
    {
        return fail(7);
    }
    if(setup(1u) != MOS_CFG_AB_OK) return fail(8);
    view = (const test_cfg_t *)mos_cfg_ab_read();
    if((view == 0) || (view->baud != 38400u) ||
       (mos_cfg_ab_active_slot() != 1u))
    {
        return fail(9);
    }

    /* 活动 B 页损坏后必须回退仍保留的 A 页，而不是恢复默认。 */
    s_page_b[MOS_CFG_AB_CRC_OFF] ^= 0x01u;
    if(setup(1u) != MOS_CFG_AB_RECOVERED) return fail(10);
    if((s_rec.payload.baud != 115200u) ||
       (mos_cfg_ab_active_slot() != 0u) ||
       (mos_cfg_ab_load_status() != MOS_CFG_AB_LOAD_RECOVERED))
    {
        return fail(11);
    }

    /* 有头和数据但没有最终 commit 的掉电半页必须被忽略。 */
    wipe_flash();
    cfg.baud = 19200u; cfg.addr = 9u; cfg.flags = 0u;
    if(make_valid_page(TEST_PAGE_A, 5u, 1u, &cfg) != 0) return fail(12);
    memcpy(s_page_b, s_page_a, MOS_CFG_AB_COMMIT_OFF);
    if(setup(1u) != MOS_CFG_AB_RECOVERED) return fail(13);
    if((s_rec.payload.addr != 9u) || (mos_cfg_ab_active_slot() != 0u))
    {
        return fail(14);
    }

    /* 空白设备的 A 页故障时必须自动改写 B。 */
    wipe_flash();
    if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(15);
    s_fail_erase_a = 1u;
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    edit->addr = 23u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_OK) return fail(16);
    if((mos_cfg_ab_active_slot() != 1u) || (mos_cfg_ab_sequence() != 1u))
    {
        return fail(17);
    }
    if(setup(1u) != MOS_CFG_AB_OK) return fail(18);
    if(s_rec.payload.addr != 23u) return fail(19);

    /* 非活动页写失败不能损伤当前唯一有效页。 */
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    edit->addr = 24u;
    s_fail_write_a = 1u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_ERR_STORE) return fail(20);
    view = (const test_cfg_t *)mos_cfg_ab_read();
    if((view == 0) || (view->addr != 23u)) return fail(52);
    if(setup(1u) != MOS_CFG_AB_OK) return fail(21);
    if((s_rec.payload.addr != 23u) || (mos_cfg_ab_active_slot() != 1u))
    {
        return fail(22);
    }

    /* commit 已有效落盘时，最终锁页失败不能把持久化成功伪报为失败。 */
    wipe_flash();
    if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(63);
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    edit->addr = 70u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_OK) return fail(64);
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    edit->addr = 71u;
    s_fail_lock = 1u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_OK) return fail(65);
    view = (const test_cfg_t *)mos_cfg_ab_read();
    if((view == 0) || (view->addr != 71u) ||
       (mos_cfg_ab_active_slot() != 1u) ||
       (mos_cfg_ab_sequence() != 2u)) return fail(66);
    if((setup(1u) != MOS_CFG_AB_OK) || (s_rec.payload.addr != 71u) ||
       (mos_cfg_ab_active_slot() != 1u) ||
       (mos_cfg_ab_sequence() != 2u)) return fail(71);

    /* inspect 后整包回读若发生变化，必须按 CRC 损坏回退旧页。 */
    wipe_flash();
    cfg.baud = 9600u; cfg.addr = 80u; cfg.flags = 0u;
    if(make_valid_page(TEST_PAGE_A, 1u, 1u, &cfg) != 0) return fail(67);
    cfg.addr = 81u;
    if(make_valid_page(TEST_PAGE_B, 2u, 1u, &cfg) != 0) return fail(68);
    s_corrupt_full_read_b = 1u;
    if(setup(1u) != MOS_CFG_AB_RECOVERED) return fail(69);
    if((s_rec.payload.addr != 80u) || (mos_cfg_ab_active_slot() != 0u) ||
       (mos_cfg_ab_load_status() != MOS_CFG_AB_LOAD_RECOVERED)) return fail(70);

    /* 最新页业务校验失败时回退旧页，后续提交仍只能覆盖坏页。 */
    wipe_flash();
    cfg.baud = 19200u; cfg.addr = 31u; cfg.flags = 0u;
    if(make_valid_page(TEST_PAGE_A, 10u, 1u, &cfg) != 0) return fail(23);
    cfg.addr = 32u; cfg.flags = 0xDEADu;
    if(make_valid_page(TEST_PAGE_B, 11u, 1u, &cfg) != 0) return fail(24);
    if(setup(1u) != MOS_CFG_AB_RECOVERED) return fail(25);
    if((s_rec.payload.addr != 31u) || (mos_cfg_ab_active_slot() != 0u))
    {
        return fail(26);
    }
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    edit->addr = 33u; edit->flags = 0u;
    s_fail_write_b = 1u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_ERR_STORE) return fail(27);
    if(setup(1u) != MOS_CFG_AB_RECOVERED) return fail(28);
    if(s_rec.payload.addr != 31u) return fail(29);
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    edit->addr = 33u; edit->flags = 0u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_OK) return fail(30);
    if((mos_cfg_ab_active_slot() != 1u) || (mos_cfg_ab_sequence() != 11u))
        return fail(31);

    /* 序号从 UINT32_MAX 回绕到 1 后，新页仍必须胜出。 */
    wipe_flash();
    cfg.baud = 9600u; cfg.addr = 40u; cfg.flags = 0u;
    if(make_valid_page(TEST_PAGE_A, 0xFFFFFFFFu, 1u, &cfg) != 0) return fail(32);
    cfg.addr = 39u;
    if(make_valid_page(TEST_PAGE_B, 0xFFFFFFFEu, 1u, &cfg) != 0) return fail(33);
    if(setup(1u) != MOS_CFG_AB_OK) return fail(34);
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    edit->addr = 41u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_OK) return fail(35);
    if((mos_cfg_ab_sequence() != 1u) || (mos_cfg_ab_active_slot() != 1u))
        return fail(36);
    if(setup(1u) != MOS_CFG_AB_OK) return fail(37);
    if((s_rec.payload.addr != 41u) || (mos_cfg_ab_sequence() != 1u))
        return fail(38);

    /* 版本不兼容、损坏和读取错误必须给出不同降级原因。 */
    wipe_flash();
    cfg.baud = 9600u; cfg.addr = 50u; cfg.flags = 0u;
    if(make_valid_page(TEST_PAGE_A, 1u, 1u, &cfg) != 0) return fail(39);
    if(setup(2u) != MOS_CFG_AB_DEFAULTED) return fail(40);
    if(mos_cfg_ab_load_status() != MOS_CFG_AB_LOAD_DEFAULT_INCOMPATIBLE)
        return fail(41);
    wipe_flash();
    s_page_a[0] = 0u;
    if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(42);
    if(mos_cfg_ab_load_status() != MOS_CFG_AB_LOAD_DEFAULT_CORRUPT)
        return fail(43);
    wipe_flash();
    s_fail_read_a = 1u;
    if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(44);
    if(mos_cfg_ab_load_status() != MOS_CFG_AB_LOAD_DEFAULT_IO_ERROR)
        return fail(45);
    wipe_flash();
    cfg.baud = 9600u; cfg.addr = 51u; cfg.flags = 0u;
    if(make_valid_page(TEST_PAGE_A, 1u, 1u, &cfg) != 0) return fail(55);
    s_fail_read_tail_a = 1u;
    if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(56);
    if(mos_cfg_ab_load_status() != MOS_CFG_AB_LOAD_DEFAULT_IO_ERROR)
        return fail(57);

    /* 未擦除位置尝试 0→1 编程必须被 fake NOR 拒绝。 */
    wipe_flash();
    cfg.baud = 57600u; cfg.addr = 60u; cfg.flags = 1u;
    if(make_valid_page(TEST_PAGE_B, 1u, 1u, &cfg) != 0) return fail(46);
    if(fake_write(TEST_PAGE_B + MOS_CFG_AB_COMMIT_OFF, &erased, 1u) == 0)
        return fail(47);

    /* save 只复制业务 payload，外部副本不需要包含记录尾填充。 */
    if(setup(1u) != MOS_CFG_AB_OK) return fail(48);
    cfg.baud = 74880u; cfg.addr = 61u; cfg.flags = 2u;
    if(mos_cfg_ab_save(&cfg) != MOS_CFG_AB_OK) return fail(49);
    if(setup(1u) != MOS_CFG_AB_OK) return fail(50);
    if((s_rec.payload.baud != 74880u) || (s_rec.payload.addr != 61u) ||
       (s_rec.payload.flags != 2u)) return fail(51);
    cfg.addr = 0u;
    if(mos_cfg_ab_save(&cfg) != MOS_CFG_AB_ERR_CHECK) return fail(53);
    view = (const test_cfg_t *)mos_cfg_ab_read();
    if((view == 0) || (view->addr != 61u)) return fail(54);

    /* 读取错误时不应覆盖仍然存在的最新页或回滚 RAM 编辑内容。 */
    {
        uint8_t before_a[TEST_PAGE_SIZE];
        uint8_t before_b[TEST_PAGE_SIZE];
        int i;

        wipe_flash();
        if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(72);
        for(i = 0; i < 5; ++i)
        {
            edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
            edit->baud = 1000u + (uint32_t)i;
            edit->addr = (uint16_t)(100u + i);
            if(mos_cfg_ab_commit() != MOS_CFG_AB_OK) return fail(73);
        }
        memcpy(before_a, s_page_a, sizeof(before_a));
        memcpy(before_b, s_page_b, sizeof(before_b));
        s_fail_read_a = 2u;
        s_fail_read_b = 2u;
        if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(74);
        edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
        edit->baud = 115200u;
        if(mos_cfg_ab_commit() != MOS_CFG_AB_ERR_STORE) return fail(75);
        if(memcmp(before_a, s_page_a, sizeof(before_a)) != 0 ||
           memcmp(before_b, s_page_b, sizeof(before_b)) != 0) return fail(76);
        view = (const test_cfg_t *)mos_cfg_ab_read();
        if(view == 0 || view->baud != 115200u) return fail(77);
        s_fail_read_a = 0u;
        s_fail_read_b = 0u;
        if(setup(1u) != MOS_CFG_AB_OK) return fail(78);
        view = (const test_cfg_t *)mos_cfg_ab_read();
        if(view == 0 || view->baud != 1004u || mos_cfg_ab_sequence() != 5u)
            return fail(79);
    }

    /* 无活动页但有结构有效的业务坏页时，新记录写到另一页并续序号。 */
    wipe_flash();
    cfg.baud = 9600u;
    cfg.addr = 9u;
    cfg.flags = 0xDEADu;
    if(make_valid_page(TEST_PAGE_B, 8u, 1u, &cfg) != 0) return fail(80);
    if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(81);
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    edit->baud = 57600u;
    edit->addr = 10u;
    edit->flags = 0u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_OK) return fail(82);
    if(mos_cfg_ab_active_slot() != 0u || mos_cfg_ab_sequence() != 9u)
        return fail(83);
    if(setup(1u) != MOS_CFG_AB_OK) return fail(84);
    view = (const test_cfg_t *)mos_cfg_ab_read();
    if(view == 0 || view->baud != 57600u || mos_cfg_ab_sequence() != 9u)
        return fail(85);

    /* 无活动页时任一页读错误都阻止提交，且不能改写任一页。 */
    {
        uint8_t before_a[TEST_PAGE_SIZE];
        uint8_t before_b[TEST_PAGE_SIZE];
        uint8_t page;
        for(page = 0u; page < 2u; ++page)
        {
            wipe_flash();
            if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(86);
            memcpy(before_a, s_page_a, sizeof(before_a));
            memcpy(before_b, s_page_b, sizeof(before_b));
            edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
            edit->addr = (uint16_t)(20u + page);
            if(page == 0u) s_fail_read_a = 1u;
            else s_fail_read_b = 1u;
            if(mos_cfg_ab_commit() != MOS_CFG_AB_ERR_STORE) return fail(87);
            if(memcmp(before_a, s_page_a, sizeof(before_a)) != 0 ||
               memcmp(before_b, s_page_b, sizeof(before_b)) != 0)
                return fail(88);
        }
    }

    /* 结构有效的最新页提交失败时不得回退写入并覆盖该页。 */
    wipe_flash();
    cfg.baud = 9600u;
    cfg.addr = 9u;
    cfg.flags = 0xDEADu;
    if(make_valid_page(TEST_PAGE_B, 8u, 1u, &cfg) != 0) return fail(89);
    if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(90);
    {
        uint8_t before_a[TEST_PAGE_SIZE];
        uint8_t before_b[TEST_PAGE_SIZE];
        memcpy(before_a, s_page_a, sizeof(before_a));
        memcpy(before_b, s_page_b, sizeof(before_b));
        edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
        edit->addr = 10u;
        edit->flags = 0u;
        s_fail_erase_a = 1u;
        if(mos_cfg_ab_commit() != MOS_CFG_AB_ERR_STORE) return fail(91);
        if(memcmp(before_a, s_page_a, sizeof(before_a)) != 0 ||
           memcmp(before_b, s_page_b, sizeof(before_b)) != 0)
            return fail(92);
    }

    /* 无结构有效页时 A 写失败仍可回退到 B。 */
    wipe_flash();
    if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(93);
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    edit->addr = 11u;
    s_fail_erase_a = 1u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_OK) return fail(94);
    if(mos_cfg_ab_active_slot() != 1u || mos_cfg_ab_sequence() != 1u)
        return fail(95);

    /* 无活动页的最新结构序号回绕时仍从 1 开始。 */
    wipe_flash();
    cfg.baud = 9600u;
    cfg.addr = 12u;
    cfg.flags = 0xDEADu;
    if(make_valid_page(TEST_PAGE_B, 0xFFFFFFFFu, 1u, &cfg) != 0)
        return fail(96);
    if(setup(1u) != MOS_CFG_AB_DEFAULTED) return fail(97);
    edit = (test_cfg_t *)mos_cfg_ab_begin_edit();
    edit->addr = 13u;
    edit->flags = 0u;
    if(mos_cfg_ab_commit() != MOS_CFG_AB_OK) return fail(98);
    if(mos_cfg_ab_active_slot() != 0u || mos_cfg_ab_sequence() != 1u)
        return fail(99);

    puts("mos cfg_ab selftest ok");
    return 0;
}
