/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/* Build: gcc -std=c99 -Wall -Wextra -Werror -I . mos_cfg_ab_internal_cov_selftest.c -o mos_cfg_ab_internal_cov_selftest */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mos_cfg_ab.c"

#define PAGE_A 0x1000u
#define PAGE_B 0x2000u
#define PAGE_SIZE 128u

typedef struct
{
    uint8_t bytes[40];
} test_payload_t;

MOS_CFG_AB_RECORD(test_record_t, test_payload_t);

static uint8_t s_page_a[PAGE_SIZE];
static uint8_t s_page_b[PAGE_SIZE];
static test_record_t s_record;
static uint8_t s_fail_read;
static uint8_t s_fail_lock;
static uint8_t s_fail_unlock;

#define CHECK(expr_) do { if(!(expr_)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr_); \
    return 1; \
} } while(0)

/* 把模拟 Flash 地址映射到对应的内存页缓冲，越界返回 NULL。 */
static uint8_t *page_bytes(uint32_t addr)
{
    if(addr >= PAGE_A && addr < PAGE_A + PAGE_SIZE)
    {
        return &s_page_a[addr - PAGE_A];
    }
    if(addr >= PAGE_B && addr < PAGE_B + PAGE_SIZE)
    {
        return &s_page_b[addr - PAGE_B];
    }
    return NULL;
}

/* 模拟页读取；s_fail_read 置位或参数非法时注入一次读失败。 */
static int read_page(uint32_t addr, void *buf, uint16_t len)
{
    uint8_t *src = page_bytes(addr);

    if(s_fail_read || src == NULL || buf == NULL || len == 0u)
    {
        s_fail_read = 0u;
        return -1;
    }
    memcpy(buf, src, len);
    return 0;
}

/* 模拟页擦除：把整页填充为 0xFF，地址非法时返回失败。 */
static int erase_page(uint32_t addr, uint16_t index)
{
    uint8_t *page = page_bytes(addr);
    (void)index;
    if(page == NULL)
    {
        return -1;
    }
    memset(page, 0xFF, PAGE_SIZE);
    return 0;
}

/* 模拟页写入：把 buf 复制到内存页，参数非法时返回失败。 */
static int write_page(uint32_t addr, const void *buf, uint16_t len)
{
    uint8_t *dst = page_bytes(addr);
    if(dst == NULL || buf == NULL || len == 0u)
    {
        return -1;
    }
    memcpy(dst, buf, len);
    return 0;
}

/* 模拟解锁页；s_fail_unlock 置位时注入解锁失败。 */
static int unlock_page(uint16_t index)
{
    (void)index;
    return s_fail_unlock ? -1 : 0;
}

/* 模拟锁定页；s_fail_lock 置位时注入锁定失败。 */
static int lock_page(uint16_t index)
{
    (void)index;
    return s_fail_lock ? -1 : 0;
}

/* 默认数据填充回调：把 payload 填为 0x5A 作为出厂默认值。 */
static void set_default(void *payload)
{
    memset(payload, 0x5A, sizeof(test_payload_t));
}

/* 业务校验回调：payload 首字节为 0xFF（未擦除态）时判定数据无效。 */
static int check_payload(const void *payload)
{
    return ((const test_payload_t *)payload)->bytes[0] == 0xFFu ? -1 : 0;
}

/* 内部覆盖测试：直接调用 mos_cfg_ab.c 的静态函数，覆盖参数校验、
 * Flash 端口适配、记录头校验、CRC 校验和槽加载等内部分支。 */
int main(void)
{
    mos_cfg_ab_port_t port = {
        PAGE_A, PAGE_B, PAGE_SIZE, 0u, 1u,
        erase_page, write_page, read_page, unlock_page, lock_page
    };
    mos_cfg_ab_desc_t desc = MOS_CFG_AB_DESC(test_record_t, &s_record, 1u,
                                             set_default, check_payload);
    mos_cfg_ab_port_t bad_port;
    mos_cfg_ab_desc_t bad_desc;
    mos_cfg_ab_hdr_t *hdr;
    mos_cfg_ab_slot_t slot;
    uint8_t sample[MOS_CFG_AB_CRC_OFF + 2u] = { 1u, 2u, 3u };
    uint8_t valid_record[sizeof(test_record_t)];
    uint16_t crc;

    CHECK(mos_cfg_ab_read() == NULL);
    CHECK(mos_cfg_ab_begin_edit() == NULL);
    CHECK(mos_cfg_ab_commit() == MOS_CFG_AB_ERR_ARG);
    CHECK(mos_cfg_ab_save(sample) == MOS_CFG_AB_ERR_ARG);
    CHECK(mos_cfg_ab_active_slot() == 0xFFu);
    CHECK(crc16_ibm(NULL, sizeof(sample), 0x1234u) == 0x1234u);
    CHECK(calc_crc(sample, sizeof(sample)) != 0u);

    bad_port = port;
    bad_desc = desc;
    CHECK(port_desc_ok(NULL, &desc) == MOS_CFG_AB_ERR_ARG);
    CHECK(port_desc_ok(&port, NULL) == MOS_CFG_AB_ERR_ARG);
    bad_desc.record = NULL;
    CHECK(port_desc_ok(&port, &bad_desc) == MOS_CFG_AB_ERR_ARG);
    bad_desc = desc;
    bad_desc.set_default = NULL;
    CHECK(port_desc_ok(&port, &bad_desc) == MOS_CFG_AB_ERR_ARG);
    bad_port.erase = NULL;
    CHECK(port_desc_ok(&bad_port, &desc) == MOS_CFG_AB_ERR_ARG);
    bad_port = port;
    bad_port.write = NULL;
    CHECK(port_desc_ok(&bad_port, &desc) == MOS_CFG_AB_ERR_ARG);
    bad_port = port;
    bad_port.page_size = 0u;
    CHECK(port_desc_ok(&bad_port, &desc) == MOS_CFG_AB_ERR_ARG);
    bad_port = port;
    bad_port.page_a_addr = UINT32_MAX;
    CHECK(port_desc_ok(&bad_port, &desc) == MOS_CFG_AB_ERR_ARG);
    bad_port = port;
    bad_port.page_b_addr = UINT32_MAX;
    CHECK(port_desc_ok(&bad_port, &desc) == MOS_CFG_AB_ERR_ARG);
    bad_port = port;
    bad_port.page_a_addr = PAGE_B;
    CHECK(port_desc_ok(&bad_port, &desc) == MOS_CFG_AB_ERR_ARG);
    bad_port = port;
    bad_port.page_a_addr = PAGE_B + PAGE_SIZE - 2u;
    bad_port.page_b_addr = PAGE_B;
    CHECK(port_desc_ok(&bad_port, &desc) == MOS_CFG_AB_ERR_ARG);
    bad_port = port;
    bad_port.page_size |= 1u;
    CHECK(port_desc_ok(&bad_port, &desc) == MOS_CFG_AB_ERR_ARG);
    bad_port = port;
    bad_port.page_a_addr |= 1u;
    CHECK(port_desc_ok(&bad_port, &desc) == MOS_CFG_AB_ERR_ARG);
    bad_port = port;
    bad_port.page_b_addr |= 1u;
    CHECK(port_desc_ok(&bad_port, &desc) == MOS_CFG_AB_ERR_ARG);
    bad_desc = desc;
    bad_desc.record_size = (uint16_t)(sizeof(mos_cfg_ab_hdr_t) + 1u);
    CHECK(port_desc_ok(&port, &bad_desc) == MOS_CFG_AB_ERR_SIZE);
    bad_desc = desc;
    bad_desc.record_size |= 1u;
    CHECK(port_desc_ok(&port, &bad_desc) == MOS_CFG_AB_ERR_SIZE);
    bad_desc = desc;
    bad_desc.header_size |= 1u;
    CHECK(port_desc_ok(&port, &bad_desc) == MOS_CFG_AB_ERR_SIZE);
    bad_desc = desc;
    bad_desc.header_size = 0u;
    CHECK(port_desc_ok(&port, &bad_desc) == MOS_CFG_AB_ERR_SIZE);
    bad_desc = desc;
    bad_desc.header_size = bad_desc.record_size;
    CHECK(port_desc_ok(&port, &bad_desc) == MOS_CFG_AB_ERR_SIZE);
    bad_desc = desc;
    bad_desc.payload_size = 0u;
    CHECK(port_desc_ok(&port, &bad_desc) == MOS_CFG_AB_ERR_SIZE);
    bad_desc = desc;
    bad_desc.payload_size = bad_desc.record_size;
    CHECK(port_desc_ok(&port, &bad_desc) == MOS_CFG_AB_ERR_SIZE);
    bad_desc = desc;
    bad_port = port;
    bad_port.page_size = (uint16_t)(desc.record_size - 2u);
    CHECK(port_desc_ok(&bad_port, &bad_desc) == MOS_CFG_AB_ERR_SIZE);

    s_port = &port;
    CHECK(flash_read(PAGE_A, NULL, 1u) == MOS_CFG_AB_ERR_ARG);
    CHECK(flash_read(PAGE_A, sample, 0u) == MOS_CFG_AB_ERR_ARG);
    CHECK(flash_unlock(0u) == MOS_CFG_AB_OK);
    CHECK(flash_lock(0u) == MOS_CFG_AB_OK);
    CHECK(flash_read(PAGE_A, sample, 1u) == MOS_CFG_AB_OK);
    s_fail_read = 1u;
    CHECK(flash_read(PAGE_A, sample, 1u) == MOS_CFG_AB_ERR_STORE);
    s_port_store = port;
    s_port_store.unlock = NULL;
    s_port_store.lock = NULL;
    s_port = &s_port_store;
    CHECK(flash_unlock(0u) == MOS_CFG_AB_OK);
    CHECK(flash_lock(0u) == MOS_CFG_AB_OK);
    s_port_store.unlock = unlock_page;
    s_port_store.lock = lock_page;
    s_fail_unlock = 1u;
    s_fail_lock = 1u;
    CHECK(flash_unlock(0u) == MOS_CFG_AB_ERR_STORE);
    CHECK(flash_lock(0u) == MOS_CFG_AB_ERR_STORE);
    s_fail_unlock = 0u;
    s_fail_lock = 0u;
    s_port = &s_port_store;

    memset(s_page_a, 0xFF, sizeof(s_page_a));
    memset(s_page_b, 0xFF, sizeof(s_page_b));
    CHECK(mos_cfg_ab_init(&port, &desc) == MOS_CFG_AB_DEFAULTED);
    hdr = hdr_ptr();
    CHECK(record_header_ok(hdr) == 0u);
    build_record(7u);
    hdr = hdr_ptr();
    CHECK(record_header_ok(hdr) != 0u);
    hdr->format_version++;
    CHECK(record_header_ok(hdr) == 0u);
    hdr->format_version = s_desc->format_version;
    hdr->header_size++;
    CHECK(record_header_ok(hdr) == 0u);
    hdr->header_size = s_desc->header_size;
    hdr->record_size++;
    CHECK(record_header_ok(hdr) == 0u);
    hdr->record_size = s_desc->record_size;
    hdr->payload_size++;
    CHECK(record_header_ok(hdr) == 0u);
    hdr->payload_size = s_desc->payload_size;
    s_desc_store.record_size = (uint16_t)(s_port->page_size + 2u);
    hdr->record_size = s_desc->record_size;
    CHECK(record_header_ok(hdr) == 0u);
    s_desc_store.record_size = (uint16_t)sizeof(test_record_t);
    hdr->record_size = s_desc->record_size;
    hdr->commit = 0u;
    CHECK(record_header_ok(hdr) == 0u);
    hdr->commit = MOS_CFG_AB_COMMIT_MARK;
    memcpy(valid_record, s_desc->record, s_desc->record_size);
    memcpy(s_page_a, s_desc->record, s_desc->record_size);
    CHECK(mos_cfg_ab_save(NULL) == MOS_CFG_AB_ERR_ARG);
    CHECK(flash_crc_check(PAGE_A, hdr) == MOS_CFG_AB_OK);
    crc = hdr->crc;
    hdr->record_size = (uint16_t)(MOS_CFG_AB_COMMIT_OFF + 2u);
    CHECK(flash_crc_check(PAGE_A, hdr) == MOS_CFG_AB_ERR_CHECK);
    hdr->record_size = s_desc->record_size;
    hdr->crc = (uint16_t)(crc ^ 1u);
    CHECK(flash_crc_check(PAGE_A, hdr) == MOS_CFG_AB_ERR_CHECK);
    hdr->crc = crc;
    s_fail_read = 1u;
    CHECK(flash_crc_check(PAGE_A, hdr) == MOS_CFG_AB_ERR_STORE);
    CHECK(load_slot(NULL) == MOS_CFG_AB_ERR_STORE);
    slot.page_addr = PAGE_A;
    slot.sequence = 7u;
    slot.valid = 0u;
    slot.issue = SLOT_ISSUE_CORRUPT;
    CHECK(load_slot(&slot) == MOS_CFG_AB_ERR_STORE);
    slot.valid = 1u;
    s_fail_read = 1u;
    CHECK(load_slot(&slot) == MOS_CFG_AB_ERR_STORE);
    s_page_a[0] ^= 1u;
    CHECK(load_slot(&slot) == MOS_CFG_AB_ERR_CHECK);
    memcpy(s_page_a, valid_record, s_desc->record_size);
    CHECK(load_slot(&slot) == MOS_CFG_AB_OK);
    slot.sequence++;
    CHECK(load_slot(&slot) == MOS_CFG_AB_ERR_CHECK);
    slot.sequence = 7u;
    ((test_payload_t *)payload_ptr())->bytes[0] = 0xFFu;
    hdr->crc = calc_crc(rec_bytes(), s_desc->record_size);
    memcpy(s_page_a, s_desc->record, s_desc->record_size);
    CHECK(load_slot(&slot) == MOS_CFG_AB_ERR_CHECK);
    hdr->crc = crc;
    ((test_payload_t *)payload_ptr())->bytes[0] = 0x5Au;
    memcpy(s_page_a, s_desc->record, s_desc->record_size);
    slot.valid = 1u;
    CHECK(mos_cfg_ab_begin_edit() != NULL);
    s_desc_store.check = NULL;
    CHECK(load_slot(&slot) == MOS_CFG_AB_OK);
    s_desc_store.check = check_payload;
    s_desc = NULL;
    CHECK(mos_cfg_ab_commit() == MOS_CFG_AB_ERR_ARG);
    s_desc = &s_desc_store;
    CHECK(mos_cfg_ab_save(mos_cfg_ab_begin_edit()) == MOS_CFG_AB_OK);

    puts("mos cfg_ab internal coverage selftest ok");
    return 0;
}
