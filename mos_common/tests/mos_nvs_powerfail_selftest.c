/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos_nvs.h"

#include <stdio.h>
#include <string.h>

#ifndef SS
#define SS 256u
#endif
#ifndef SC
#define SC 3u
#endif
#ifndef WBS
#define WBS 1u
#endif
#ifndef FIRST_SEED
#define FIRST_SEED 1u
#endif
#ifndef LAST_SEED
#define LAST_SEED 3u
#endif

#define MEM_SIZE (SS * SC)
#define NID 6
#define NOPS 120

typedef struct
{
    int len;
    uint8_t data[48];
} value_t;

static uint8_t g_mem[MEM_SIZE];
static long g_ops_left;
static uint8_t g_dead;
static uint32_t g_nor_violations;
static uint32_t g_rng;
static value_t g_committed[NID + 1];
static value_t g_pending;
static int g_pending_id;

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
        if((g_mem[offset + i] & src[i]) != src[i])
        {
            ++g_nor_violations;
        }
        g_mem[offset + i] &= src[i];
    }
    return g_dead ? -1 : 0;
}

static int ram_erase(uint32_t offset, size_t len, void *user)
{
    size_t erase_len = len;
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
    return g_dead ? -1 : 0;
}

static const mos_nvs_ops_t g_ops = {
    ram_read,
    ram_write,
    ram_erase,
    NULL
};

static int check_values(mos_nvs_t *fs, unsigned seed, long cut, const char *tag)
{
    int id;
    uint8_t buf[64];

    for(id = 1; id <= NID; ++id)
    {
        int32_t n = mos_nvs_read(fs, (uint16_t)id, buf, sizeof(buf));
        int old_ok = (g_committed[id].len < 0) ?
            (n == MOS_NVS_ERR_NOT_FOUND) :
            (n == g_committed[id].len &&
             memcmp(buf, g_committed[id].data, (size_t)n) == 0);
        int pending_ok = 0;

        if(id == g_pending_id)
        {
            pending_ok = (g_pending.len == 0) ?
                (n == MOS_NVS_ERR_NOT_FOUND) :
                (n == g_pending.len &&
                 memcmp(buf, g_pending.data, (size_t)n) == 0);
        }
        if(!old_ok && !pending_ok)
        {
            printf("FAIL %s seed=%u cut=%ld id=%d got=%ld old_len=%d\n",
                   tag, seed, cut, id, (long)n, g_committed[id].len);
            return 1;
        }
    }
    return 0;
}

int main(void)
{
    unsigned seed;
    uint32_t mismatches = 0u;
    uint32_t remount_failures = 0u;
    uint32_t post_write_failures = 0u;

    for(seed = FIRST_SEED; seed <= LAST_SEED; ++seed)
    {
        long cut;

        for(cut = -1; ; ++cut)
        {
            mos_nvs_t fs;
            int i;
            int rc;

            g_rng = seed;
            g_dead = 0u;
            g_ops_left = -1;
            g_pending_id = 0;
            memset(g_mem, 0xFF, sizeof(g_mem));
            for(i = 0; i <= NID; ++i) { g_committed[i].len = -1; }

            rc = mos_nvs_init(&fs, &g_ops, (uint16_t)SS, (uint16_t)SC,
                              (uint8_t)WBS, 0xFFu);
            if(rc != MOS_NVS_OK)
            {
                printf("FAIL init seed=%u rc=%d\n", seed, rc);
                return 1;
            }
            if(cut >= 0) { g_ops_left = cut; }

            for(i = 0; i < NOPS && !g_dead; ++i)
            {
                int id = 1 + (int)(rnd() % NID);
                int len = (int)(rnd() % 41u);
                int j;
                int32_t n;

                g_pending.len = len;
                for(j = 0; j < len; ++j)
                {
                    g_pending.data[j] = (uint8_t)rnd();
                }
                g_pending_id = id;
                n = (len != 0) ?
                    mos_nvs_write(&fs, (uint16_t)id, g_pending.data,
                                  (size_t)len) :
                    mos_nvs_delete(&fs, (uint16_t)id);
                if(g_dead) { break; }
                if(n < 0 && n != MOS_NVS_ERR_FULL &&
                   !(len == 0 && n == MOS_NVS_ERR_NOT_FOUND))
                {
                    printf("FAIL write seed=%u cut=%ld op=%d id=%d len=%d rc=%ld\n",
                           seed, cut, i, id, len, (long)n);
                    return 1;
                }
                if(n >= 0)
                {
                    g_committed[id] = g_pending;
                    if(len == 0) { g_committed[id].len = -1; }
                }
                g_pending_id = 0;
                if(cut < 0 && check_values(&fs, seed, cut, "live"))
                {
                    ++mismatches;
                    return 1;
                }
            }

            if(g_dead)
            {
                mos_nvs_t remounted;
                uint8_t value[8] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
                uint8_t actual[8];

                g_dead = 0u;
                g_ops_left = -1;
                rc = mos_nvs_init(&remounted, &g_ops, (uint16_t)SS,
                                  (uint16_t)SC, (uint8_t)WBS, 0xFFu);
                if(rc != MOS_NVS_OK)
                {
                    printf("FAIL remount seed=%u cut=%ld rc=%d\n", seed, cut,
                           rc);
                    ++remount_failures;
                    return 1;
                }
                if(check_values(&remounted, seed, cut, "after-powerfail"))
                {
                    ++mismatches;
                    return 1;
                }
                rc = (int)mos_nvs_write(&remounted, (uint16_t)NID, value,
                                        sizeof(value));
                if(rc != (int)sizeof(value) && rc != 0 &&
                   rc != MOS_NVS_ERR_FULL)
                {
                    printf("FAIL post-write seed=%u cut=%ld rc=%d\n", seed,
                           cut, rc);
                    ++post_write_failures;
                    return 1;
                }
                if(rc >= 0 &&
                   (mos_nvs_read(&remounted, (uint16_t)NID, actual,
                                 sizeof(actual)) != (int32_t)sizeof(actual) ||
                    memcmp(actual, value, sizeof(value)) != 0))
                {
                    printf("FAIL post-read seed=%u cut=%ld\n", seed, cut);
                    ++post_write_failures;
                    return 1;
                }
            }
            else if(cut >= 0)
            {
                break;
            }
        }
    }

    printf("PASS mos_nvs_powerfail_selftest SS=%u SC=%u WBS=%u "
           "mismatches=%u remount_failures=%u post_write_failures=%u "
           "nor_violations=%u\n",
           (unsigned)SS, (unsigned)SC, (unsigned)WBS, mismatches,
           remount_failures, post_write_failures, g_nor_violations);
    return (mismatches || remount_failures || post_write_failures ||
            g_nor_violations) ? 1 : 0;
}
