/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_frb.h"

#include <stdio.h>
#include <string.h>

#define SS 128u
#define SC 3u
#define DS 8u
#define MEM_SIZE (SS * SC)
#define LONG_RUN_WRITES 600u

static uint8_t g_mem[MEM_SIZE];
static long g_ops_left;
static uint8_t g_dead;
static uint32_t g_rng;

static uint32_t rnd(void)
{
    g_rng = g_rng * 1103515245u + 12345u;
    return (g_rng >> 16) & 0x7FFFu;
}

static int ram_read(uint32_t offset, void *buf, size_t len, void *user)
{
    (void)user;
    if(g_dead || (offset > MEM_SIZE) || (len > MEM_SIZE - offset))
    {
        return -1;
    }
    memcpy(buf, &g_mem[offset], len);
    return 0;
}

static int ram_write(uint32_t offset, const void *buf, size_t len, void *user)
{
    const uint8_t *src = (const uint8_t *)buf;
    size_t i;
    size_t write_len = len;
    (void)user;
    if(g_dead || (offset > MEM_SIZE) || (len > MEM_SIZE - offset))
    {
        return -1;
    }
    if(g_ops_left == 0)
    {
        write_len = rnd() % (len + 1u);
        g_dead = 1u;
    }
    else if(g_ops_left > 0)
    {
        --g_ops_left;
    }
    for(i = 0u; i < write_len; ++i)
    {
        g_mem[offset + i] &= src[i];
    }
    return g_dead ? -1 : 0;
}

static int ram_erase(uint32_t offset, size_t len, void *user)
{
    size_t erase_len = len;
    size_t i;
    (void)user;
    if(g_dead || (offset > MEM_SIZE) || (len > MEM_SIZE - offset))
    {
        return -1;
    }
    if(g_ops_left == 0)
    {
        erase_len = rnd() % (len + 1u);
        g_dead = 1u;
    }
    else if(g_ops_left > 0)
    {
        --g_ops_left;
    }
    memset(&g_mem[offset], 0xFF, erase_len);
    if(g_dead)
    {
        for(i = erase_len; i < len; ++i)
        {
            g_mem[offset + i] |= (uint8_t)rnd();
        }
    }
    return g_dead ? -1 : 0;
}

static const mos_frb_ops_t g_ops = {
    ram_read,
    ram_write,
    ram_erase,
    NULL
};

static void fill_payload(uint8_t *data, uint32_t seq)
{
    memcpy(data, &seq, sizeof(seq));
    data[4] = (uint8_t)(seq * 7u);
    data[5] = 0x5Au;
    data[6] = (uint8_t)(seq >> 3);
    data[7] = 0xC3u;
}

static int check_payload(mos_frb_t *frb, uint32_t seq, unsigned cut)
{
    uint8_t expected[DS];
    uint8_t actual[DS];
    uint32_t timestamp;
    int rc;

    fill_payload(expected, seq);
    rc = mos_frb_read_by_seq(frb, seq, actual, &timestamp);
    if(rc != MOS_FRB_OK || memcmp(actual, expected, sizeof(actual)) != 0)
    {
        printf("FAIL payload cut=%u seq=%u rc=%d\n", cut, (unsigned)seq, rc);
        return 1;
    }
    return 0;
}

static int check_slot0_reclaim(void)
{
    mos_frb_t frb;
    mos_frb_t remounted;
    uint8_t payload[DS];
    uint32_t torn_seq = UINT32_C(0xFFFFFF01);
    uint32_t slot0;
    uint32_t seq;
    uint32_t timestamp;
    uint8_t expected[DS];

    g_dead = 0u;
    g_ops_left = -1;
    memset(g_mem, 0xFF, sizeof(g_mem));
    if(mos_frb_init(&frb, &g_ops, SS, SC, DS) != MOS_FRB_OK ||
       mos_frb_format(&frb) != MOS_FRB_OK)
    {
        printf("FAIL slot0 setup\n");
        return 1;
    }
    for(seq = 1u; seq <= frb.records_per_sector; ++seq)
    {
        fill_payload(payload, seq);
        if(mos_frb_write(&frb, payload, seq) != MOS_FRB_OK)
        {
            printf("FAIL slot0 initial write seq=%u\n", (unsigned)seq);
            return 1;
        }
    }

    slot0 = SS + (uint32_t)sizeof(mos_frb_sector_hdr_t);
    memcpy(&g_mem[slot0], &torn_seq, sizeof(torn_seq));
    memset(&g_mem[slot0 + offsetof(mos_frb_record_hdr_t, flags)], 0xFF,
           frb.record_size - offsetof(mos_frb_record_hdr_t, flags));
    g_mem[slot0 + sizeof(mos_frb_record_hdr_t) + DS] = 0u;
    g_mem[slot0 + sizeof(mos_frb_record_hdr_t) + DS + 1u] = 0u;

    if(mos_frb_init(&remounted, &g_ops, SS, SC, DS) != MOS_FRB_OK)
    {
        printf("FAIL slot0 remount\n");
        return 1;
    }
    for(seq = frb.records_per_sector + 2u;
        seq <= (4u * frb.records_per_sector); ++seq)
    {
        fill_payload(payload, seq);
        if(mos_frb_write(&remounted, payload, seq) != MOS_FRB_OK)
        {
            printf("FAIL slot0 wrap write seq=%u\n", (unsigned)seq);
            return 1;
        }
    }
    fill_payload(payload, 4u * frb.records_per_sector + 1u);
    if(mos_frb_write(&remounted, payload,
                     4u * frb.records_per_sector + 1u) != MOS_FRB_OK)
    {
        printf("FAIL slot0 reclaim write\n");
        return 1;
    }
    if(mos_frb_get_oldest_seq(&remounted) !=
           2u * frb.records_per_sector + 1u ||
       mos_frb_count(&remounted) !=
           mos_frb_get_latest_seq(&remounted) -
               mos_frb_get_oldest_seq(&remounted) + 1u)
    {
        printf("FAIL slot0 reclaim oldest=%u count=%u latest=%u\n",
               (unsigned)mos_frb_get_oldest_seq(&remounted),
               (unsigned)mos_frb_count(&remounted),
               (unsigned)mos_frb_get_latest_seq(&remounted));
        return 1;
    }
    fill_payload(expected, 2u * frb.records_per_sector + 1u);
    if(mos_frb_read_oldest(&remounted, payload, &timestamp) != MOS_FRB_OK ||
       memcmp(payload, expected, DS) != 0)
    {
        printf("FAIL slot0 oldest read\n");
        return 1;
    }
    if(mos_frb_read_latest(&remounted, payload, &timestamp) != MOS_FRB_OK ||
       mos_frb_verify(&remounted) != MOS_FRB_OK)
    {
        printf("FAIL slot0 latest/verify\n");
        return 1;
    }
    fill_payload(expected, mos_frb_get_latest_seq(&remounted) + 1u);
    memcpy(payload, expected, DS);
    if(mos_frb_write(&remounted, payload, timestamp + 1u) != MOS_FRB_OK ||
       mos_frb_read_latest(&remounted, payload, &timestamp) != MOS_FRB_OK ||
       memcmp(payload, expected, DS) != 0)
    {
        printf("FAIL slot0 continued write\n");
        return 1;
    }
    return 0;
}

int main(void)
{
    unsigned cut;
    uint32_t reinit_failures = 0u;
    uint32_t seq_failures = 0u;
    uint32_t data_failures = 0u;
    uint32_t long_run_failures = 0u;
    uint32_t runs = 0u;

    for(cut = 0u; ; ++cut)
    {
        mos_frb_t frb;
        uint32_t committed = 0u;
        uint32_t latest;
        uint32_t keep;
        uint32_t seq;
        uint8_t payload[DS];
        int i;

        memset(g_mem, 0xFF, sizeof(g_mem));
        g_dead = 0u;
        g_ops_left = -1;
        g_rng = cut + 1u;
        if(mos_frb_init(&frb, &g_ops, SS, SC, DS) != MOS_FRB_OK)
        {
            printf("FAIL init cut=%u\n", cut);
            return 1;
        }
        g_ops_left = (long)cut;
        for(i = 0; i < 60 && !g_dead; ++i)
        {
            uint32_t next_seq = mos_frb_get_latest_seq(&frb) + 1u;
            fill_payload(payload, next_seq);
            if(mos_frb_write(&frb, payload, next_seq) == MOS_FRB_OK)
            {
                committed = next_seq;
            }
        }
        if(!g_dead)
        {
            break;
        }

        ++runs;
        g_dead = 0u;
        g_ops_left = -1;
        {
            mos_frb_t remounted;
            int rc = mos_frb_init(&remounted, &g_ops, SS, SC, DS);
            if(rc != MOS_FRB_OK)
            {
                printf("FAIL remount cut=%u rc=%d\n", cut, rc);
                ++reinit_failures;
                return 1;
            }
            latest = mos_frb_get_latest_seq(&remounted);
            if(latest != committed && latest != committed + 1u)
            {
                printf("FAIL sequence cut=%u committed=%u latest=%u\n",
                       cut, (unsigned)committed, (unsigned)latest);
                ++seq_failures;
                return 1;
            }
            keep = (committed > (SC - 1u) * remounted.records_per_sector) ?
                committed - (SC - 1u) * remounted.records_per_sector + 1u :
                1u;
            for(seq = keep; seq <= committed; ++seq)
            {
                if(check_payload(&remounted, seq, cut))
                {
                    ++data_failures;
                    return 1;
                }
            }

            for(i = 0; i < (int)LONG_RUN_WRITES; ++i)
            {
                uint32_t next_seq = mos_frb_get_latest_seq(&remounted) + 1u;
                fill_payload(payload, next_seq);
                rc = mos_frb_write(&remounted, payload, next_seq);
                if(rc != MOS_FRB_OK ||
                   mos_frb_read_latest(&remounted, payload, NULL) != MOS_FRB_OK)
                {
                    printf("FAIL long-run write cut=%u i=%d rc=%d\n", cut,
                           i, rc);
                    ++long_run_failures;
                    return 1;
                }
                if((i % 50) == 49)
                {
                    mos_frb_t check;
                    if(mos_frb_init(&check, &g_ops, SS, SC, DS) != MOS_FRB_OK ||
                       mos_frb_get_latest_seq(&check) !=
                           mos_frb_get_latest_seq(&remounted))
                    {
                        printf("FAIL long-run remount cut=%u i=%d\n", cut, i);
                        ++long_run_failures;
                        return 1;
                    }
                    remounted = check;
                    if(check_payload(&remounted,
                                     mos_frb_get_latest_seq(&remounted),
                                     cut))
                    {
                        ++long_run_failures;
                        return 1;
                    }
                }
            }
        }
    }

    if(check_slot0_reclaim()) { return 1; }
    printf("PASS mos_frb_powerfail_selftest runs=%u reinit_failures=%u "
           "sequence_failures=%u data_failures=%u long_run_failures=%u\n",
           runs, reinit_failures, seq_failures, data_failures,
           long_run_failures);
    return 0;
}
