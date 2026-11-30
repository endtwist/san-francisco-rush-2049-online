/*
 * pool_peaks.c -- the high-water marks of the scene node and sound pools, their run-out log and the tools' test limits (native/pool_peaks.h).
 * NEW (online).
 */
#include "native/pool_peaks.h"
#include <stdio.h>
#include <string.h>

/* the peaks and the test limits: one record, one view region */
static struct {
    PoolPeaks peaks;
    uint32_t test_limit[POOL_KINDS];
} pools;

void pool_peaks(PoolPeaks *out) { *out = pools.peaks; }

void pool_peaks_reset(void)
{
    uint8_t logged[POOL_KINDS];

    memcpy(logged, pools.peaks.logged, sizeof logged);   /* a run logs each kind once, whatever the resets */
    memset(&pools.peaks, 0, sizeof pools.peaks);
    memcpy(pools.peaks.logged, logged, sizeof logged);
}

void pool_peaks_note(PoolKind kind, uint32_t used, uint32_t capacity)
{
    if (pools.peaks.used[kind] < used)
        pools.peaks.used[kind] = used;
    pools.peaks.capacity[kind] = capacity;
}

void pool_ran_out(PoolKind kind, uint32_t capacity)
{
    static const char *const what[POOL_KINDS] = {
        "simulation's scene nodes are in use: a node is skipped",
        "view's scene nodes are in use: a node is skipped",
        "sound sources are in use: a sound is not played",
        "sound command blocks are in use: a sound command is not posted",
    };

    pools.peaks.skipped[kind]++;
    pools.peaks.capacity[kind] = capacity;
    if (pools.peaks.logged[kind])
        return;
    pools.peaks.logged[kind] = 1;
    fprintf(stderr, "[pools] all %u of the %s (logged once per run)\n", capacity, what[kind]);
}

void pool_test_limit_set(PoolKind kind, uint32_t limit) { pools.test_limit[kind] = limit; }

uint32_t pool_limited(PoolKind kind, uint32_t capacity)
{
    uint32_t limit = pools.test_limit[kind];

    return limit != 0 && limit < capacity ? limit : capacity;
}

void pool_peaks_region(const void **p, size_t *n)
{
    *p = &pools;
    *n = sizeof pools;
}
