/* web/src/web_match.c — the web host's glue for the online match (gcb.h "the online match", gcb_match.c), for
 * web/online/src/wasm-game-timeline.ts (WasmGameTimeline, LinearMemorySnapshots).
 *
 * Two things JavaScript cannot do across this module's boundary itself:
 *   - its exports take only 32-bit values: the module is wasm64 lowered to wasm32 (web/build.sh), so a pointer, size_t or long of a
 *     C function crosses as a BigInt. The web_* functions below take and return u32 / i32, and web/src/match_exports.js publishes
 *     them under the names the timeline uses (_gcb_match_advance, _malloc, ...);
 *   - a call that runs the game switches fibers (Asyncify), and such an export hands JavaScript no return value. The calls that run
 *     the machine (begin, advance, rollback, reset) leave their result in web_match_result.
 * The snapshots are JavaScript's (LinearMemorySnapshots): GcbSnapshotOps here call the imports rush_snapshot_save / _restore / _hash
 * (web/src/match_library.js), and gcb_web_snapshot_ranges reports what a snapshot holds. */
#include <emscripten.h>
#include <emscripten/stack.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gcb.h"
#include "gcb_online.h"            /* OnlineMatch, OnlineResults */
#include "native/platform.h"       /* kernel_host_region */
#include "native/program_heap.h"   /* the sim zone */

/* the module's imports (web/src/match_library.js -> Module.rushSnapshotImports, LinearMemorySnapshots.imports()) */
extern void rush_snapshot_save(int tick);
extern int rush_snapshot_restore(int tick);

/* wasm-ld: the start of the program's data and the end of its static data (the C stack follows it, then __heap_base) */
extern unsigned char __global_base;
extern unsigned char __data_end;
/* fiber_emscripten.c: the Asyncify buffers of adopted contexts (meaningful only while that context is switched out) */
void fiber_emscripten_main_buffers(const void **p, size_t *n);
int fiber_emscripten_dead_ranges(uintptr_t (*out)[2], int max);

static int g_result;
int gcb_web_snapshot_ranges(unsigned out_address, int max);

EMSCRIPTEN_KEEPALIVE int web_match_result(void) { return g_result; }

static void ops_save(void *user, long tick) { (void)user; rush_snapshot_save((int)tick); }
/* GcbSnapshotOps.restore answers 0 when the state was kept; the import answers 1 then (LinearMemorySnapshots.restore) */
static int ops_restore(void *user, long tick) { (void)user; return rush_snapshot_restore((int)tick) == 1 ? 0 : -1; }
/* the sim hash: FNV-1a 64 in four lanes over the snapshot's ranges (gcb_web_snapshot_ranges). The aligned 64-bit words go to the lanes in
 * turn (word k to lane k mod 4: four independent multiply chains, about four times the speed of one), the bytes of a range's unaligned
 * head and tail to lane 0; the result is FNV-1a 64 over the four lanes and the word count. In the module: hashing tens of MB in
 * JavaScript BigInts took seconds, one chain about 15 ms. */
#define HASH_MAX_RANGES 2048

/* a list that would not fit where it goes: a dropped region would leave state in a snapshot or a hash that must not be there, or the
 * other way round (a desync or a corrupted rollback later), so the module stops here instead */
static void region_overflow(const char *what, int count, int max)
{
    fprintf(stderr, "web_match: %s: %d entries, room for %d\n", what, count, max);
    abort();
}

/* the view state a snapshot keeps but the sim hash leaves out (cameras, display lists, HUD: one peer's own view of the race; lane
 * ownview's gcb_view_state_regions). Weak: a bridge without it leaves nothing out. Re-read at every hash: some of it lies in heap
 * records that move. */
extern int gcb_view_state_regions(GcbRegion *out, int max) __attribute__((weak));

typedef struct { uintptr_t lo, hi; } HashHole;
static int hash_hole_cmp(const void *a, const void *b)
{
    const HashHole *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo;
}

#define FNV_PRIME 0x100000001b3ull
#define FNV_OFFSET 0xcbf29ce484222325ull
typedef struct { uint64_t lane[4]; uint64_t words; } LaneHash;

static void hash_bytes(LaneHash *h, const uint8_t *p, const uint8_t *end)
{
    while (p < end && ((uintptr_t)p & 7)) h->lane[0] = (h->lane[0] ^ *p++) * FNV_PRIME;
    while (p + 8 <= end && (h->words & 3)) { uint64_t *l = &h->lane[h->words++ & 3]; *l = (*l ^ *(const uint64_t *)p) * FNV_PRIME; p += 8; }
    uint64_t a = h->lane[0], b = h->lane[1], c = h->lane[2], d = h->lane[3];
    const uint64_t *w = (const uint64_t *)p;
    size_t n4 = (size_t)(end - p) / 32;
    for (size_t i = 0; i < n4; i++, w += 4) {
        a = (a ^ w[0]) * FNV_PRIME; b = (b ^ w[1]) * FNV_PRIME; c = (c ^ w[2]) * FNV_PRIME; d = (d ^ w[3]) * FNV_PRIME;
    }
    h->lane[0] = a; h->lane[1] = b; h->lane[2] = c; h->lane[3] = d;
    h->words += 4 * n4;
    p = (const uint8_t *)w;
    while (p + 8 <= end) { uint64_t *l = &h->lane[h->words++ & 3]; *l = (*l ^ *(const uint64_t *)p) * FNV_PRIME; p += 8; }
    while (p < end) h->lane[0] = (h->lane[0] ^ *p++) * FNV_PRIME;
}

static uint64_t hash_final(const LaneHash *h)
{
    uint64_t r = FNV_OFFSET;
    for (int i = 0; i < 4; i++) r = (r ^ h->lane[i]) * FNV_PRIME;
    return (r ^ h->words) * FNV_PRIME;
}

static uint64_t ops_hash(void *user)
{
    (void)user;
    uint32_t ranges[2 * HASH_MAX_RANGES];   /* on the C stack, which no snapshot holds */
    int n = gcb_web_snapshot_ranges((unsigned)(uintptr_t)ranges, HASH_MAX_RANGES);
    if (n > HASH_MAX_RANGES) region_overflow("the snapshot's ranges (hash)", n, HASH_MAX_RANGES);
    /* the view state's regions, as many as the bridge has (sized from its count; on the C stack, never in a snapshot) */
    int nview = gcb_view_state_regions ? gcb_view_state_regions(NULL, 0) : 0;
    GcbRegion view[nview > 0 ? nview : 1];
    HashHole holes[nview > 0 ? nview : 1];
    int nholes = 0;
    if (nview > 0) {
        nholes = gcb_view_state_regions(view, nview);
        if (nholes > nview) region_overflow("gcb_view_state_regions", nholes, nview);
        for (int i = 0; i < nholes; i++) holes[i] = (HashHole){ (uintptr_t)view[i].p, (uintptr_t)view[i].p + view[i].n };
        qsort(holes, (size_t)nholes, sizeof holes[0], hash_hole_cmp);
    }
    LaneHash h = { { FNV_OFFSET, FNV_OFFSET ^ 1, FNV_OFFSET ^ 2, FNV_OFFSET ^ 3 }, 0 };
    for (int i = 0; i < n; i++) {
        uintptr_t at = ranges[2 * i], end = ranges[2 * i + 1];
        for (int k = 0; k < nholes && at < end; k++) {   /* the range less the view state in it */
            if (holes[k].hi <= at || holes[k].lo >= end) continue;
            if (holes[k].lo > at) hash_bytes(&h, (const uint8_t *)at, (const uint8_t *)holes[k].lo);
            if (holes[k].hi > at) at = holes[k].hi;
        }
        if (at < end) hash_bytes(&h, (const uint8_t *)at, (const uint8_t *)end);
    }
    return hash_final(&h);
}

/* gcb_match_begin with the config from these values; the result (0: at tick -1) in web_match_result */
EMSCRIPTEN_KEEPALIVE void web_match_begin(unsigned resources, int venue, int car, int players, unsigned seed, int start_after,
                                          int hash_interval)
{
    static const GcbSnapshotOps ops = { NULL, ops_save, ops_restore, ops_hash };
    /* the view side's allocations (frame recording, mixing) in the view zone: a re-simulated tick, which records and mixes nothing,
     * then leaves the sim zone exactly as the first simulation of that tick did */
    gcb_set_view_scope(program_heap_view_enter, program_heap_view_leave);
    GcbMatchConfig config = { 0 };
    /* the quick start's venue (0-5 TRACK 1-6, 6-13 BATTLE 1-8, 14-17 STUNT 1-4, 18 the obstacle course) is its mode */
    config.mode = venue <= 5 ? GCB_MODE_RACE : venue <= 13 ? GCB_MODE_BATTLE : venue <= 17 ? GCB_MODE_STUNT : GCB_MODE_OBSTACLE;
    config.venue = venue;
    config.car = car;
    config.players = players;
    config.seed = seed;
    config.start_after = start_after;
    config.hash_interval = hash_interval;
    g_result = gcb_match_begin((const char *)(uintptr_t)resources, &config, &ops);
}

/* gcb_match_begin from the ONLINE screens' match request (an OnlineMatch the page copied in from the screens' instance:
 * gcb_match_config_from_online); the result in web_match_result (-2: a match the canonical start cannot build yet) */
EMSCRIPTEN_KEEPALIVE void web_match_begin_online(unsigned resources, unsigned online_match)
{
    static const GcbSnapshotOps ops = { NULL, ops_save, ops_restore, ops_hash };
    GcbMatchConfig config;
    if (gcb_match_config_from_online((const OnlineMatch *)(uintptr_t)online_match, &config) != 0) { g_result = -2; return; }
    gcb_set_view_scope(program_heap_view_enter, program_heap_view_leave);
    g_result = gcb_match_begin((const char *)(uintptr_t)resources, &config, &ops);
}

/* the race's results now (gcb_match_results) into the OnlineResults at out; the number of places */
EMSCRIPTEN_KEEPALIVE int web_match_results(unsigned online_match, unsigned out)
{
    return gcb_match_results((const OnlineMatch *)(uintptr_t)online_match, (OnlineResults *)(uintptr_t)out);
}

/* the drone pilot's stick X for the car of the local player on controller `port` (a test driver of the page: RUSH_ONLINE_AUTOPILOT) */
EMSCRIPTEN_KEEPALIVE int web_autopilot_stick(int port) { return gcb_autopilot_stick_car(gcb_player_car_of(port), 12); }

/* the sizes of the ONLINE screens' records in this build (the page checks web/online's layout against them) */
EMSCRIPTEN_KEEPALIVE int web_online_record_size(int which)
{
    switch (which) {
    case 0: return (int)sizeof(OnlineState);
    case 1: return (int)sizeof(OnlineAction);
    case 2: return (int)sizeof(OnlineMatch);
    case 3: return (int)sizeof(OnlineResults);
    default: return -1;
    }
}

/* 0: the next ticks record no frame for the renderer (they will not be shown); 1 again for the ticks that may be */
EMSCRIPTEN_KEEPALIVE void web_match_frame_recording(int on) { gcb_set_frame_recording(on); }

/* the view side's counts (gcb_view_counts) as u32 at out: frames recorded, frames skipped, audio tasks mixed, audio tasks skipped */
EMSCRIPTEN_KEEPALIVE void web_view_counts(unsigned out)
{
    GcbViewCounts c;
    gcb_view_counts(&c);
    uint32_t *o = (uint32_t *)(uintptr_t)out;
    o[0] = (uint32_t)c.frames_recorded; o[1] = (uint32_t)c.frames_skipped; o[2] = (uint32_t)c.audio_mixed; o[3] = (uint32_t)c.audio_skipped;
}

EMSCRIPTEN_KEEPALIVE void web_match_advance(unsigned tick_inputs) { g_result = gcb_match_advance((const GcbTickInputs *)(uintptr_t)tick_inputs); }
EMSCRIPTEN_KEEPALIVE void web_match_rollback_to(int tick) { g_result = gcb_match_rollback_to(tick); }
EMSCRIPTEN_KEEPALIVE void web_match_reset_to_start(void) { g_result = gcb_match_reset_to_start(); }
EMSCRIPTEN_KEEPALIVE int web_match_state_hash(int tick, unsigned out) { return gcb_match_state_hash(tick, (uint64_t *)(uintptr_t)out); }
EMSCRIPTEN_KEEPALIVE int web_match_simulated_tick(void) { return (int)gcb_match_simulated_tick(); }
EMSCRIPTEN_KEEPALIVE int web_match_over(void) { return gcb_match_over(); }
/* the host's buffers (tick inputs, hash outputs, the snapshot's range list): the view zone, so the sim zone holds only the game's */
EMSCRIPTEN_KEEPALIVE unsigned web_malloc(unsigned bytes) { return (unsigned)(uintptr_t)program_heap_alloc(PROGRAM_ZONE_VIEW, bytes); }
EMSCRIPTEN_KEEPALIVE void web_free(unsigned p) { free((void *)(uintptr_t)p); }

/* ---- what a snapshot holds ----
 * The static data [__global_base, __data_end) less the holes (the view side's statics, gcb_view_regions with the match host's record;
 * the kernel's host fiber record, kernel_host_region; the adopted contexts' Asyncify buffers), then the sim zone [base, top) less the
 * dead bytes of the suspended fibers' stacks; the last range ends at the zone's top.
 * The C stack lies between __data_end and the heap: it is the host's, live during a save or a restore, and never in a snapshot. */
typedef struct { uintptr_t lo, hi; } Hole;
#define MAX_HOST_STATICS 1024

/* the browser app's host statics: SDL, the renderer, the page glue, the C library and everything else of the app that is not the
 * game. The build lists them from the link map (web/tools/host_statics.py -> rush2049.host_statics.json) and the page hands the list in
 * before the match begins: a snapshot leaves them out, so a rollback never writes back a renderer's, SDL's or the mixer output's state.
 * The match module (Node, no host) has none. */
static Hole g_host_statics[MAX_HOST_STATICS];
static int g_host_statics_count;

/* `count` [lo, hi) u32 pairs at `pairs`; returns the count kept (at most MAX_HOST_STATICS) */
EMSCRIPTEN_KEEPALIVE int web_snapshot_exclude(unsigned pairs, int count)
{
    const uint32_t *p = (const uint32_t *)(uintptr_t)pairs;
    if (count > MAX_HOST_STATICS) region_overflow("the host statics (web_snapshot_exclude)", count, MAX_HOST_STATICS);
    if (count < 0) count = 0;
    for (int i = 0; i < count; i++) g_host_statics[i] = (Hole){ p[2 * i], p[2 * i + 1] };
    g_host_statics_count = count;
    return count;
}

static int hole_cmp(const void *a, const void *b)
{
    const Hole *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo;
}

EMSCRIPTEN_KEEPALIVE int gcb_web_snapshot_ranges(unsigned out_address, int max)
{
    uint32_t *out = (uint32_t *)(uintptr_t)out_address;
    /* the view regions, as many as the bridge has (sized from its count); every list here lies on the C stack, which no snapshot holds */
    int nview_max = gcb_view_regions(NULL, 0);
    GcbRegion view[nview_max > 0 ? nview_max : 1];
    int nview = gcb_view_regions(view, nview_max);
    if (nview > nview_max) region_overflow("gcb_view_regions", nview, nview_max);
    Hole holes[nview + 2 + MAX_HOST_STATICS];
    int nholes = 0, n = 0;
    for (int i = 0; i < nview; i++) holes[nholes++] = (Hole){ (uintptr_t)view[i].p, (uintptr_t)view[i].p + view[i].n };
    const void *p;
    size_t bytes;
    kernel_host_region(&p, &bytes);
    if (p) holes[nholes++] = (Hole){ (uintptr_t)p, (uintptr_t)p + bytes };
    fiber_emscripten_main_buffers(&p, &bytes);
    if (p) holes[nholes++] = (Hole){ (uintptr_t)p, (uintptr_t)p + bytes };
    for (int i = 0; i < g_host_statics_count; i++) holes[nholes++] = g_host_statics[i];
    qsort(holes, (size_t)nholes, sizeof holes[0], hole_cmp);
    /* the sim zone less the dead bytes of the suspended fibers' stacks (fiber_emscripten_dead_ranges) */
    uintptr_t dead[128][2];
    int ndead = fiber_emscripten_dead_ranges(dead, 128);
    if (ndead > 128) region_overflow("the fibers' dead stack ranges", ndead, 128);
    Hole zone_holes[128];
    for (int i = 0; i < ndead; i++) zone_holes[i] = (Hole){ dead[i][0], dead[i][1] };
    qsort(zone_holes, (size_t)ndead, sizeof zone_holes[0], hole_cmp);

    uintptr_t at = (uintptr_t)&__global_base, end = (uintptr_t)&__data_end;
    for (int i = 0; i < nholes && at < end; i++) {
        if (holes[i].hi <= at || holes[i].lo >= end) continue;
        if (holes[i].lo > at) {
            if (n < max) { out[2 * n] = (uint32_t)at; out[2 * n + 1] = (uint32_t)holes[i].lo; }
            n++;
        }
        if (holes[i].hi > at) at = holes[i].hi;
    }
    if (at < end) {
        if (n < max) { out[2 * n] = (uint32_t)at; out[2 * n + 1] = (uint32_t)end; }
        n++;
    }
    ProgramZoneInfo sim;
    program_heap_zone_info(PROGRAM_ZONE_SIM, &sim);
    at = (uintptr_t)sim.base;
    end = (uintptr_t)sim.top;
    for (int i = 0; i < ndead && at < end; i++) {
        if (zone_holes[i].hi <= at || zone_holes[i].lo >= end) continue;
        if (zone_holes[i].lo > at) {
            if (n < max) { out[2 * n] = (uint32_t)at; out[2 * n + 1] = (uint32_t)zone_holes[i].lo; }
            n++;
        }
        if (zone_holes[i].hi > at) at = zone_holes[i].hi;
    }
    /* the last range ends at the zone's top (LinearMemorySnapshots zeroes what lies past the restored top) */
    if (n < max) { out[2 * n] = (uint32_t)at; out[2 * n + 1] = (uint32_t)end; }
    n++;
    return n;
}
