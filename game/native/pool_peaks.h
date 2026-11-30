/*
 * pool_peaks.h -- the most the game used of its scene node pool and its sound pools, and what it skipped when one ran out (NEW, online).
 *
 * The scene nodes (render/scene_native.h): the simulation's part of `models` and, in an online match, the view's part. The sound sources
 * (SndNode, audio/snd_node_alloc.c) and the sound command blocks (snd_cmd_pool, audio/snd_cmd_alloc.c). A pool that is full gives a request
 * nothing: a scene node goes to the pool's discard record (scene_native.h), a sound is not played (its handle is -1, the original's "no
 * sound"), a sound command is not posted. Each kind logs one line per run. High-water marks since the last reset, for sizing the pools
 * (gcb_pool_peaks, tools/rollback/dl_peak.c). Not game state: the record is a view region of the bridge (gcb_view_regions), which snapshots
 * leave out, so the simulation never reads it. Plain C types: the bridge includes it without the native state's headers.
 */
#ifndef NATIVE_POOL_PEAKS_H
#define NATIVE_POOL_PEAKS_H
#include <stddef.h>
#include <stdint.h>

typedef enum PoolKind {
    POOL_SCENE_SIM,     /* the simulation's scene nodes */
    POOL_SCENE_VIEW,    /* the view's scene nodes (an online match's HUD icons) */
    POOL_SOUND_SOURCES, /* the sound sources */
    POOL_SOUND_CMDS,    /* the sound command blocks */
    POOL_KINDS
} PoolKind;

typedef struct PoolPeaks {
    uint32_t used[POOL_KINDS];      /* the most in use at once */
    uint32_t capacity[POOL_KINDS];  /* the pool's size when it was last used */
    uint32_t skipped[POOL_KINDS];   /* requests the full pool gave nothing */
    uint8_t logged[POOL_KINDS];     /* the run-out line was printed */
} PoolPeaks;

/* tools: a pool of `kind` counts as full at `limit` in use (0: its size), to run the run-out paths (dl_peak --pool-limits). Kept in the same view
 * region as the peaks. */
void pool_test_limit_set(PoolKind kind, uint32_t limit);
/* the size a pool of `capacity` has under the test limit */
uint32_t pool_limited(PoolKind kind, uint32_t capacity);

/* the peaks since the last reset */
void pool_peaks(PoolPeaks *out);
void pool_peaks_reset(void);
/* an allocation of `kind` left `used` of `capacity` in use */
void pool_peaks_note(PoolKind kind, uint32_t used, uint32_t capacity);
/* a request of `kind` found the pool full: counted, and logged once per run */
void pool_ran_out(PoolKind kind, uint32_t capacity);
/* the record and the test limits (a view region of the bridge) */
void pool_peaks_region(const void **p, size_t *n);

#endif
