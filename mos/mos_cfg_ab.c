/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * mos_cfg_ab.c — A/B 双页参数存储
 *
 * 记录是一条 C 结构（头字段 + payload），和 app_config 同一套模型。
 *
 * 可靠性：
 *   - 新记录写到另一页，commit 半字最后写；半截页没有 commit，启动时作废
 *   - 新页 inspect 通过后仍保留旧页；下一次提交才覆盖更旧的一页
 *   - CRC 覆盖 [0, crc) 以及 (commit, 记录尾]，跳过 crc/commit 自身
 *
 * RAM 里的 s_desc->record 同时保存最近一次校验通过的镜像与编程缓冲。
 * read/begin_edit 不重复读取 Flash；改完必须 commit 才落盘。
 */
#include "mos_cfg_ab.h"

#include <string.h>

typedef struct
{
    uint32_t page_addr;   /* 该槽对应的页起始地址 */
    uint32_t sequence;    /* 页里头里的序号；无效页为 0 */
    uint8_t valid;        /* 1=头字段、commit、CRC 都过 */
    uint8_t issue;        /* 无效时记录空白、损坏、版本或读失败原因 */
} mos_cfg_ab_slot_t;

enum
{
    SLOT_ISSUE_NONE = 0,      /* 页面记录完整，头字段、提交标志和 CRC 均有效。 */
    SLOT_ISSUE_EMPTY,         /* 记录头保持擦除态 0xFF，页面尚未写入配置。 */
    SLOT_ISSUE_CORRUPT,       /* 魔数、长度、提交标志或 CRC 异常，记录已损坏。 */
    SLOT_ISSUE_INCOMPATIBLE,  /* 页面格式版本与当前固件要求不一致。 */
    SLOT_ISSUE_IO             /* Flash 底层读取失败，无法判断页面内容。 */
};

static mos_cfg_ab_port_t s_port_store;
static mos_cfg_ab_desc_t s_desc_store;
static const mos_cfg_ab_port_t *s_port = 0;
static const mos_cfg_ab_desc_t *s_desc = 0;
static uint32_t s_sequence = 0u;      /* 当前活动页序号；仅默认时为 0 */
static uint32_t s_active_addr = 0u;   /* 当前活动页地址 */
static uint8_t s_have_active = 0u;    /* 1=已有落盘页 */
static uint8_t s_from_flash = 0u;     /* 1=RAM 来自有效页，0=默认值 */
static mos_cfg_ab_load_status_t s_load_status = MOS_CFG_AB_LOAD_UNINITIALIZED;

/* CRC-16/IBM（多项式 0xA001），与 app_config / mos_crc16_ibm 同口径。 */
/* 按反射 CRC-16/IBM 逐字节续算；data 为 NULL 时保留调用方给定的 crc。 */
static uint16_t crc16_ibm(const uint8_t *data, uint16_t len, uint16_t crc)
{
    uint16_t i;
    uint8_t bit;

    if(data == 0)
    {
        return crc;
    }

    for(i = 0u; i < len; i++)
    {
        crc ^= (uint16_t)data[i];
        for(bit = 0u; bit < 8u; bit++)
        {
            if((crc & 0x0001u) != 0u)
            {
                crc = (uint16_t)((crc >> 1) ^ 0xA001u);
            }
            else
            {
                crc >>= 1;
            }
        }
    }
    return crc;
}

/** @brief 返回 RAM 中完整配置记录的字节视图。 */
static uint8_t *rec_bytes(void)
{
    return (uint8_t *)s_desc->record;
}

/* payload 紧跟在 header_size 之后；header_size = offsetof(record, payload)。 */
/** @brief 返回 RAM 配置记录的有效载荷起始地址。 */
static void *payload_ptr(void)
{
    return rec_bytes() + s_desc->header_size;
}

/** @brief 返回 RAM 配置记录的记录头地址。 */
static mos_cfg_ab_hdr_t *hdr_ptr(void)
{
    return (mos_cfg_ab_hdr_t *)s_desc->record;
}

/** @brief 将 Flash 页地址换算为后端页索引。 */
static uint16_t page_index_of(uint32_t addr)
{
    return (addr == s_port->page_a_addr) ? s_port->page_a_index : s_port->page_b_index;
}

/** @brief 返回指定 A/B 页对应的另一个页地址。 */
static uint32_t other_page(uint32_t addr)
{
    return (addr == s_port->page_a_addr) ? s_port->page_b_addr : s_port->page_a_addr;
}

/** @brief 按回绕安全规则判断序号 A 是否新于序号 B。 */
static uint8_t seq_newer(uint32_t seq_a, uint32_t seq_b)
{
    if(seq_a == seq_b)
    {
        return 0u;
    }
    return (((uint32_t)(seq_a - seq_b)) < 0x80000000u) ? 1u : 0u;
}

/* read==NULL 时按 XIP 映射地址 memcpy；否则走板级读。 */
/** @brief 通过端口回调从非易失存储读取数据。 */
static int flash_read(uint32_t addr, void *buf, uint16_t len)
{
    if((buf == 0) || (len == 0u))
    {
        return MOS_CFG_AB_ERR_ARG;
    }
    if(s_port->read != 0)
    {
        return (s_port->read(addr, buf, len) == 0) ? MOS_CFG_AB_OK : MOS_CFG_AB_ERR_STORE;
    }
    memcpy(buf, (const void *)(size_t)addr, len);
    return MOS_CFG_AB_OK;
}

/** @brief 通过可选端口回调解锁指定配置页。 */
static int flash_unlock(uint16_t page_index)
{
    if(s_port->unlock == 0)
    {
        return MOS_CFG_AB_OK;
    }
    return (s_port->unlock(page_index) == 0) ? MOS_CFG_AB_OK : MOS_CFG_AB_ERR_STORE;
}

/** @brief 通过可选端口回调重新锁定指定配置页，并传播保护失败。 */
static int flash_lock(uint16_t page_index)
{
    if(s_port->lock == 0)
    {
        return MOS_CFG_AB_OK;
    }
    return (s_port->lock(page_index) == 0) ? MOS_CFG_AB_OK : MOS_CFG_AB_ERR_STORE;
}

/*
 * 计算一条 RAM 记录的 CRC。
 * 先算到 crc 字段之前，再从 commit 之后算到记录尾。
 * crc/commit 不参与：commit 要最后写，写之前页上还是擦除态。
 */
static uint16_t calc_crc(const uint8_t *rec, uint16_t record_size)
{
    uint16_t crc;
    uint16_t tail_off;

    crc = crc16_ibm(rec, MOS_CFG_AB_CRC_OFF, 0xFFFFu);
    tail_off = (uint16_t)(MOS_CFG_AB_COMMIT_OFF + 2u);
    if(record_size > tail_off)
    {
        crc = crc16_ibm(rec + tail_off, (uint16_t)(record_size - tail_off), crc);
    }
    return crc;
}

/* 页上 CRC：头前 16 字节已读到 hdr，payload 及填充按块从 Flash 续算。 */
/* 调用者已绑定端口；以小块读取续算 CRC，避免为整页载荷分配临时缓冲。 */
static int flash_crc_check(uint32_t page_addr, const mos_cfg_ab_hdr_t *hdr)
{
    uint16_t crc;
    uint16_t off;
    uint16_t tail_off;
    uint16_t tail_len;
    uint8_t chunk[16];

    crc = crc16_ibm((const uint8_t *)hdr, MOS_CFG_AB_CRC_OFF, 0xFFFFu);
    tail_off = (uint16_t)(MOS_CFG_AB_COMMIT_OFF + 2u);
    if(hdr->record_size <= tail_off)
    {
        return MOS_CFG_AB_ERR_CHECK;
    }
    tail_len = (uint16_t)(hdr->record_size - tail_off);
    off = 0u;
    while(off < tail_len)
    {
        uint16_t n = (uint16_t)(tail_len - off);
        if(n > (uint16_t)sizeof(chunk))
        {
            n = (uint16_t)sizeof(chunk);
        }
        if(flash_read(page_addr + tail_off + off, chunk, n) != MOS_CFG_AB_OK)
        {
            return MOS_CFG_AB_ERR_STORE;
        }
        crc = crc16_ibm(chunk, n, crc);
        off = (uint16_t)(off + n);
    }
    return (crc == hdr->crc) ? MOS_CFG_AB_OK : MOS_CFG_AB_ERR_CHECK;
}

/*
 * 头字段必须和当前固件 desc 完全一致。
 * 三个 size 任一不同，说明布局变了或页损坏，整页作废。
 * 没有 commit 标记视为写到一半掉电。
 */
static uint8_t record_header_ok(const mos_cfg_ab_hdr_t *hdr)
{
    if(hdr->magic != MOS_CFG_AB_MAGIC)
    {
        return 0u;
    }
    if(hdr->format_version != s_desc->format_version)
    {
        return 0u;
    }
    if((hdr->header_size != s_desc->header_size) ||
       (hdr->record_size != s_desc->record_size) ||
       (hdr->payload_size != s_desc->payload_size))
    {
        return 0u;
    }
    if(hdr->record_size > s_port->page_size)
    {
        return 0u;
    }
    if(hdr->commit != MOS_CFG_AB_COMMIT_MARK)
    {
        return 0u;
    }
    return 1u;
}

/** @brief 判断记录头是否保持为整页擦除后的 0xFF 状态。 */
static uint8_t header_is_erased(const mos_cfg_ab_hdr_t *hdr)
{
    const uint8_t *bytes = (const uint8_t *)hdr;
    uint16_t i;

    for(i = 0u; i < (uint16_t)sizeof(*hdr); ++i)
    {
        if(bytes[i] != 0xFFu)
        {
            return 0u;
        }
    }
    return 1u;
}

/* 读取并验证一页的头、提交标志和 CRC，只返回元数据而不覆盖运行时镜像。
 * 业务跨字段 check 留到 load_slot，避免扫描双页时重复装载配置。
 */
static mos_cfg_ab_slot_t inspect_page(uint32_t page_addr)
{
    mos_cfg_ab_slot_t slot;
    mos_cfg_ab_hdr_t hdr;
    int crc_rc;

    slot.page_addr = page_addr;
    slot.sequence = 0u;
    slot.valid = 0u;
    slot.issue = SLOT_ISSUE_IO;

    if(flash_read(page_addr, &hdr, (uint16_t)sizeof(hdr)) != MOS_CFG_AB_OK)
    {
        return slot;
    }
    if(header_is_erased(&hdr) != 0u)
    {
        slot.issue = SLOT_ISSUE_EMPTY;
        return slot;
    }
    if((hdr.magic == MOS_CFG_AB_MAGIC) &&
       (hdr.format_version != s_desc->format_version))
    {
        slot.issue = SLOT_ISSUE_INCOMPATIBLE;
        return slot;
    }
    slot.issue = SLOT_ISSUE_CORRUPT;
    if(record_header_ok(&hdr) == 0u)
    {
        return slot;
    }
    crc_rc = flash_crc_check(page_addr, &hdr);
    if(crc_rc != MOS_CFG_AB_OK)
    {
        if(crc_rc == MOS_CFG_AB_ERR_STORE)
        {
            slot.issue = SLOT_ISSUE_IO;
        }
        return slot;
    }

    slot.sequence = hdr.sequence;
    slot.valid = 1u;
    slot.issue = SLOT_ISSUE_NONE;
    return slot;
}

/** @brief 从两个已检查槽位中选择序号更新的有效记录。 */
static mos_cfg_ab_slot_t select_latest(mos_cfg_ab_slot_t slot_a,
                                        mos_cfg_ab_slot_t slot_b)
{
    if((slot_a.valid != 0u) && (slot_b.valid != 0u))
    {
        return (seq_newer(slot_b.sequence, slot_a.sequence) != 0u) ? slot_b : slot_a;
    }
    if(slot_a.valid != 0u)
    {
        return slot_a;
    }
    return slot_b;
}

/*
 * 空白页、版本不匹配、CRC 失败、业务 check 失败时的兜底。
 * 整条记录先清零，填充字节确定后 CRC 才可复现。
 */
/** @brief 调用用户默认值回调并重置运行时记录元数据。 */
static void apply_default(mos_cfg_ab_load_status_t status)
{
    memset(s_desc->record, 0, s_desc->record_size);
    s_desc->set_default(payload_ptr());
    s_sequence = 0u;
    s_active_addr = 0u;
    s_have_active = 0u;
    s_from_flash = 0u;
    s_load_status = status;
}

/* 调用者传入 inspect_page 得到的有效槽；读入 RAM 后再次校验并运行时业务 check。
 * 任一检查失败都不更新活动页元数据，防止把损坏内容视为当前配置。
 */
static int load_slot(const mos_cfg_ab_slot_t *slot)
{
    const mos_cfg_ab_hdr_t *hdr;

    if((slot == 0) || (slot->valid == 0u))
    {
        return MOS_CFG_AB_ERR_STORE;
    }

    if(flash_read(slot->page_addr, s_desc->record, s_desc->record_size) != MOS_CFG_AB_OK)
    {
        return MOS_CFG_AB_ERR_STORE;
    }

    hdr = (const mos_cfg_ab_hdr_t *)s_desc->record;
    if((record_header_ok(hdr) == 0u) ||
       (hdr->sequence != slot->sequence) ||
       (calc_crc(rec_bytes(), s_desc->record_size) != hdr->crc))
    {
        return MOS_CFG_AB_ERR_CHECK;
    }

    if((s_desc->check != 0) && (s_desc->check(payload_ptr()) != 0))
    {
        return MOS_CFG_AB_ERR_CHECK;
    }

    s_sequence = slot->sequence;
    s_active_addr = slot->page_addr;
    s_have_active = 1u;
    s_from_flash = 1u;
    return MOS_CFG_AB_OK;
}

/** @brief 提交失败后恢复此前活动页或默认配置到 RAM 缓冲。 */
static void restore_runtime_record(mos_cfg_ab_load_status_t previous_status)
{
    if(s_have_active != 0u)
    {
        mos_cfg_ab_slot_t active = inspect_page(s_active_addr);
        if((active.valid != 0u) && (load_slot(&active) == MOS_CFG_AB_OK))
        {
            s_load_status = previous_status;
            return;
        }
        apply_default(MOS_CFG_AB_LOAD_DEFAULT_IO_ERROR);
        return;
    }
    apply_default(previous_status);
}

/* 优先应用序号最新且业务校验通过的页；不通过时尝试另一页，再回退默认值。
 * 两页扫描结果同时用于区分空白、损坏、版本不兼容和底层 I/O 状态。
 */
static int load_or_default(void)
{
    mos_cfg_ab_slot_t slot_a;
    mos_cfg_ab_slot_t slot_b;
    mos_cfg_ab_slot_t latest;
    mos_cfg_ab_slot_t other;
    int latest_rc;
    int other_rc = MOS_CFG_AB_ERR_CHECK;

    slot_a = inspect_page(s_port->page_a_addr);
    slot_b = inspect_page(s_port->page_b_addr);
    latest = select_latest(slot_a, slot_b);
    if(latest.valid == 0u)
    {
        if((slot_a.issue == SLOT_ISSUE_IO) || (slot_b.issue == SLOT_ISSUE_IO))
        {
            apply_default(MOS_CFG_AB_LOAD_DEFAULT_IO_ERROR);
        }
        else if((slot_a.issue == SLOT_ISSUE_INCOMPATIBLE) ||
                (slot_b.issue == SLOT_ISSUE_INCOMPATIBLE))
        {
            apply_default(MOS_CFG_AB_LOAD_DEFAULT_INCOMPATIBLE);
        }
        else if((slot_a.issue == SLOT_ISSUE_CORRUPT) ||
                (slot_b.issue == SLOT_ISSUE_CORRUPT))
        {
            apply_default(MOS_CFG_AB_LOAD_DEFAULT_CORRUPT);
        }
        else
        {
            apply_default(MOS_CFG_AB_LOAD_DEFAULT_EMPTY);
        }
        return MOS_CFG_AB_DEFAULTED;
    }
    latest_rc = load_slot(&latest);
    if(latest_rc == MOS_CFG_AB_OK)
    {
        other = (latest.page_addr == slot_a.page_addr) ? slot_b : slot_a;
        if((other.valid == 0u) &&
           (((other.issue == SLOT_ISSUE_EMPTY) && (latest.sequence != 1u)) ||
            (other.issue == SLOT_ISSUE_CORRUPT) ||
            (other.issue == SLOT_ISSUE_INCOMPATIBLE) ||
            (other.issue == SLOT_ISSUE_IO)))
        {
            s_load_status = MOS_CFG_AB_LOAD_RECOVERED;
            return MOS_CFG_AB_RECOVERED;
        }
        s_load_status = MOS_CFG_AB_LOAD_VALID;
        return MOS_CFG_AB_OK;
    }

    other = (latest.page_addr == slot_a.page_addr) ? slot_b : slot_a;
    if(other.valid != 0u)
    {
        other_rc = load_slot(&other);
        if(other_rc == MOS_CFG_AB_OK)
        {
            s_load_status = MOS_CFG_AB_LOAD_RECOVERED;
            return MOS_CFG_AB_RECOVERED;
        }
    }
    apply_default(((latest_rc == MOS_CFG_AB_ERR_STORE) ||
                   (other_rc == MOS_CFG_AB_ERR_STORE)) ?
                  MOS_CFG_AB_LOAD_DEFAULT_IO_ERROR :
                  MOS_CFG_AB_LOAD_DEFAULT_CORRUPT);
    return MOS_CFG_AB_DEFAULTED;
}

/* 就地填头。payload 已在 record 里，不先 memset 整条，以免清掉正在编辑的值。 */
/** @brief 在 RAM 中构造带序号和 CRC 的待写配置记录。 */
static void build_record(uint32_t sequence)
{
    mos_cfg_ab_hdr_t *hdr = hdr_ptr();

    hdr->magic = MOS_CFG_AB_MAGIC;
    hdr->format_version = s_desc->format_version;
    hdr->header_size = s_desc->header_size;
    hdr->record_size = s_desc->record_size;
    hdr->payload_size = s_desc->payload_size;
    hdr->sequence = sequence;
    hdr->commit = MOS_CFG_AB_COMMIT_MARK;
    hdr->crc = calc_crc(rec_bytes(), s_desc->record_size);
}

/*
 * 向目标页写入一条完整记录。
 * commit 必须最后写：中途掉电时半截记录没有标记，下次启动不会当成有效配置。
 */
/* 调用者保证 page_addr 是两个配置页之一；擦除后先写非 commit 区，最后写标记。
 * commit 最后落盘使掉电中断的半条记录不会被启动扫描选中。
 */
static int program_record(uint32_t page_addr, uint32_t sequence)
{
    const uint8_t *rec = rec_bytes();
    uint16_t idx = page_index_of(page_addr);
    uint16_t commit_off = MOS_CFG_AB_COMMIT_OFF;
    uint16_t after_len;
    mos_cfg_ab_slot_t check;
    int rc;

    build_record(sequence);
    after_len = (uint16_t)(s_desc->record_size - commit_off - 2u);

    rc = flash_unlock(idx);
    if(rc != MOS_CFG_AB_OK)
    {
        return rc;
    }
    if(s_port->erase(page_addr, idx) != 0)
    {
        (void)flash_lock(idx);
        return MOS_CFG_AB_ERR_STORE;
    }

    /* 先写 crc 之前的头 */
    if(s_port->write(page_addr, rec, commit_off) != 0)
    {
        (void)flash_lock(idx);
        return MOS_CFG_AB_ERR_STORE;
    }
    /* 再写 commit 之后：对齐填充 + payload + 记录尾填充 */
    if((after_len != 0u) &&
       (s_port->write(page_addr + commit_off + 2u, rec + commit_off + 2u, after_len) != 0))
    {
        (void)flash_lock(idx);
        return MOS_CFG_AB_ERR_STORE;
    }
    /* commit 半字最后落盘 */
    if(s_port->write(page_addr + commit_off, rec + commit_off, 2u) != 0)
    {
        (void)flash_lock(idx);
        return MOS_CFG_AB_ERR_STORE;
    }

    /* commit 已经落盘后，锁页只影响后续写保护，不能再否定持久化结果。
     * 即使锁失败也必须回读；有效记录应按成功处理，保证运行时与重启语义一致。 */
    (void)flash_lock(idx);
    check = inspect_page(page_addr);
    if((check.valid == 0u) || (check.sequence != sequence))
    {
        return MOS_CFG_AB_ERR_STORE;
    }
    return MOS_CFG_AB_OK;
}

/* 初始化前校验必需回调、地址范围、页间不重叠与半字对齐约束。 */
static int port_desc_ok(const mos_cfg_ab_port_t *port, const mos_cfg_ab_desc_t *desc)
{
    if((port == 0) || (desc == 0) || (desc->record == 0) || (desc->set_default == 0))
    {
        return MOS_CFG_AB_ERR_ARG;
    }
    if((port->erase == 0) || (port->write == 0))
    {
        return MOS_CFG_AB_ERR_ARG;
    }
    if(port->page_size == 0u)
    {
        return MOS_CFG_AB_ERR_ARG;
    }
    if((port->page_a_addr > (UINT32_MAX - ((uint32_t)port->page_size - 1u))) ||
       (port->page_b_addr > (UINT32_MAX - ((uint32_t)port->page_size - 1u))))
    {
        return MOS_CFG_AB_ERR_ARG;
    }
    {
        uint32_t distance = (port->page_a_addr > port->page_b_addr) ?
                            (port->page_a_addr - port->page_b_addr) :
                            (port->page_b_addr - port->page_a_addr);
        if(distance < port->page_size)
        {
            return MOS_CFG_AB_ERR_ARG;
        }
    }
    /* 地址/长度偶对齐，才能按半字写 commit */
    if(((port->page_size & 1u) != 0u) ||
       ((port->page_a_addr & 1u) != 0u) ||
       ((port->page_b_addr & 1u) != 0u))
    {
        return MOS_CFG_AB_ERR_ARG;
    }
    /* record 缓冲须 4 字节对齐，避免 Cortex-M0 强转 mos_cfg_ab_hdr_t 触发非对齐故障 */
    if((((uintptr_t)desc->record & 3u) != 0u) ||
       (desc->record_size < (uint16_t)(sizeof(mos_cfg_ab_hdr_t) + 2u)) ||
       ((desc->record_size & 1u) != 0u) ||
       ((desc->header_size & 1u) != 0u) ||
       (desc->header_size < (uint16_t)sizeof(mos_cfg_ab_hdr_t)) ||
       (desc->header_size >= desc->record_size) ||
       (desc->payload_size == 0u) ||
       (desc->payload_size > (uint16_t)(desc->record_size - desc->header_size)))
    {
        return MOS_CFG_AB_ERR_SIZE;
    }
    if(desc->record_size > port->page_size)
    {
        return MOS_CFG_AB_ERR_SIZE;
    }
    return MOS_CFG_AB_OK;
}

/** @brief 初始化 A/B 配置存储并加载最新记录或默认值。 */
int mos_cfg_ab_init(const mos_cfg_ab_port_t *port, const mos_cfg_ab_desc_t *desc)
{
    int rc;

    rc = port_desc_ok(port, desc);
    if(rc != MOS_CFG_AB_OK)
    {
        return rc;
    }

    /* 拷进模块静态区，调用方栈上的 desc 随后可以丢掉。 */
    s_port_store = *port;
    s_desc_store = *desc;
    s_port = &s_port_store;
    s_desc = &s_desc_store;

    s_load_status = MOS_CFG_AB_LOAD_UNINITIALIZED;
    return load_or_default();
}

/** @brief 返回当前活动配置有效载荷的只读指针。 */
const void *mos_cfg_ab_read(void)
{
    if(s_desc == 0)
    {
        return 0;
    }
    return payload_ptr();
}

/** @brief 返回可编辑的 RAM 配置副本并标记编辑事务开始。 */
void *mos_cfg_ab_begin_edit(void)
{
    if(s_desc == 0)
    {
        return 0;
    }
    return payload_ptr();
}

/*
 * 把当前 RAM 里的 payload 写到非活动页。
 * 有旧页时：写另一页并校验，旧页保留到下一次提交。
 * 无结构有效页时：先写 A，失败后再尝试 B，序号从 1 起。
 * 结构有效但业务无效页仍贡献序号，写入另一页以保留原记录。
 */
/** @brief 校验编辑副本并提交到另一 Flash 页。 */
int mos_cfg_ab_commit(void)
{
    mos_cfg_ab_slot_t latest;
    mos_cfg_ab_slot_t slot_a;
    mos_cfg_ab_slot_t slot_b;
    uint32_t target;
    uint32_t base_seq;
    uint32_t next_seq;
    mos_cfg_ab_load_status_t previous_status;
    uint8_t allow_fallback;
    int rc;

    if((s_port == 0) || (s_desc == 0))
    {
        return MOS_CFG_AB_ERR_ARG;
    }
    if((s_desc->check != 0) && (s_desc->check(payload_ptr()) != 0))
    {
        return MOS_CFG_AB_ERR_CHECK;
    }

    previous_status = s_load_status;
    slot_a = inspect_page(s_port->page_a_addr);
    slot_b = inspect_page(s_port->page_b_addr);
    latest = select_latest(slot_a, slot_b);
    if(s_have_active != 0u)
    {
        allow_fallback = 0u;
        /* 避开当前业务校验通过的活动页。结构有效但业务无效的高序号页
         * 只能贡献序号，不能导致唯一可用旧页被提前擦除。 */
        target = other_page(s_active_addr);
        base_seq = s_sequence;
        if((latest.valid != 0u) && (seq_newer(latest.sequence, base_seq) != 0u))
        {
            base_seq = latest.sequence;
        }
        next_seq = (base_seq == 0xFFFFFFFFUL) ? 1u : (base_seq + 1u);
    }
    else
    {
        if((slot_a.issue == SLOT_ISSUE_IO) || (slot_b.issue == SLOT_ISSUE_IO))
        {
            return MOS_CFG_AB_ERR_STORE;
        }
        if(latest.valid != 0u)
        {
            target = other_page(latest.page_addr);
            base_seq = latest.sequence;
            next_seq = (base_seq == 0xFFFFFFFFUL) ? 1u : (base_seq + 1u);
            allow_fallback = 0u;
        }
        else
        {
            target = s_port->page_a_addr;
            next_seq = 1u;
            allow_fallback = 1u;
        }
    }

    rc = program_record(target, next_seq);
    if((rc != MOS_CFG_AB_OK) && (s_have_active == 0u) &&
       (allow_fallback != 0u) &&
       (target == s_port->page_a_addr))
    {
        target = s_port->page_b_addr;
        rc = program_record(target, next_seq);
    }
    if(rc != MOS_CFG_AB_OK)
    {
        restore_runtime_record(previous_status);
        return rc;
    }
    s_sequence = next_seq;
    s_active_addr = target;
    s_have_active = 1u;
    s_from_flash = 1u;
    s_load_status = MOS_CFG_AB_LOAD_VALID;
    return MOS_CFG_AB_OK;
}

/** @brief 复制外部有效载荷并以一次 A/B 事务保存。 */
int mos_cfg_ab_save(const void *payload)
{
    mos_cfg_ab_load_status_t previous_status;
    int rc;

    if((s_desc == 0) || (payload == 0))
    {
        return MOS_CFG_AB_ERR_ARG;
    }
    previous_status = s_load_status;
    /* 只拷 sizeof(payload)，不要按 record 尾填充去读调用方对象。 */
    if(payload != payload_ptr())
    {
        memcpy(payload_ptr(), payload, s_desc->payload_size);
    }
    rc = mos_cfg_ab_commit();
    if(rc != MOS_CFG_AB_OK)
    {
        restore_runtime_record(previous_status);
    }
    return rc;
}

/** @brief 返回当前活动配置的提交序号。 */
uint32_t mos_cfg_ab_sequence(void)
{
    return s_sequence;
}

/** @brief 返回当前活动 Flash 槽位编号。 */
uint8_t mos_cfg_ab_active_slot(void)
{
    if((s_port == 0) || (s_have_active == 0u))
    {
        return 0xFFu;
    }
    return (s_active_addr == s_port->page_a_addr) ? 0u : 1u;
}

/** @brief 判断当前配置是否来自有效 Flash 记录而非默认值。 */
uint8_t mos_cfg_ab_from_flash(void)
{
    return s_from_flash;
}

/** @brief 返回最近一次初始化加载的详细来源或降级原因。 */
mos_cfg_ab_load_status_t mos_cfg_ab_load_status(void)
{
    return s_load_status;
}
