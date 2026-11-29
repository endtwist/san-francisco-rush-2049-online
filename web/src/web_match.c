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
#include <stdlib.h>
#include <string.h>
#include "gcb.h"
#include "native/platform.h"       /* kernel_host_region */
#include "native/program_heap.h"   /* the sim zone */

/* the module's imports (web/src/match_library.js -> Module.rushSnapshotImports, LinearMemorySnapshots.imports()) */
extern void rush_snapshot_save(int tick);
extern int rush_snapshot_restore(int tick);
extern void rush_snapshot_hash(unsigned out_address);

/* wasm-ld: the start of the program's data and the end of its static data (the C stack follows it, then __heap_base) */
extern unsigned char __global_base;
extern unsigned char __data_end;
/* fiber_emscripten.c: the Asyncify buffers of adopted contexts (meaningful only while that context is switched out) */
void fiber_emscripten_main_buffers(const void **p, size_t *n);
int fiber_emscripten_dead_ranges(uintptr_t (*out)[2], int max);

static int g_result;

EMSCRIPTEN_KEEPALIVE int web_match_result(void) { return g_result; }

static void ops_save(void *user, long tick) { (void)user; rush_snapshot_save((int)tick); }
/* GcbSnapshotOps.restore answers 0 when the state was kept; the import answers 1 then (LinearMemorySnapshots.restore) */
static int ops_restore(void *user, long tick) { (void)user; return rush_snapshot_restore((int)tick) == 1 ? 0 : -1; }
static uint64_t ops_hash(void *user)
{
    static uint64_t out;
    (void)user;
    rush_snapshot_hash((unsigned)(uintptr_t)&out);
    return out;
}

/* gcb_match_begin with the config from these values; the result (0: at tick -1) in web_match_result */
EMSCRIPTEN_KEEPALIVE void web_match_begin(unsigned resources, int venue, int car, int players, unsigned seed, int start_after,
                                          int hash_interval)
{
    static const GcbSnapshotOps ops = { NULL, ops_save, ops_restore, ops_hash };
    /* the view side's allocations (frame recording, mixing) in the view zone: a re-simulated tick, which records and mixes nothing,
     * then leaves the sim zone exactly as the first simulation of that tick did */
    gcb_set_view_scope(program_heap_view_enter, program_heap_view_leave);
    GcbMatchConfig config = { venue, car, players, seed, start_after, hash_interval };
    g_result = gcb_match_begin((const char *)(uintptr_t)resources, &config, &ops);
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
#define MAX_HOLES 128

static int hole_cmp(const void *a, const void *b)
{
    const Hole *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo;
}

EMSCRIPTEN_KEEPALIVE int gcb_web_snapshot_ranges(unsigned out_address, int max)
{
    uint32_t *out = (uint32_t *)(uintptr_t)out_address;
    Hole holes[MAX_HOLES];
    int nholes = 0, n = 0;

    GcbRegion view[MAX_HOLES - 2];
    int nview = gcb_view_regions(view, MAX_HOLES - 2);
    if (nview > MAX_HOLES - 2) nview = MAX_HOLES - 2;
    for (int i = 0; i < nview; i++) holes[nholes++] = (Hole){ (uintptr_t)view[i].p, (uintptr_t)view[i].p + view[i].n };
    const void *p;
    size_t bytes;
    kernel_host_region(&p, &bytes);
    if (p) holes[nholes++] = (Hole){ (uintptr_t)p, (uintptr_t)p + bytes };
    fiber_emscripten_main_buffers(&p, &bytes);
    if (p) holes[nholes++] = (Hole){ (uintptr_t)p, (uintptr_t)p + bytes };
    qsort(holes, (size_t)nholes, sizeof holes[0], hole_cmp);
    /* the sim zone less the dead bytes of the suspended fibers' stacks (fiber_emscripten_dead_ranges) */
    uintptr_t dead[MAX_HOLES][2];
    int ndead = fiber_emscripten_dead_ranges(dead, MAX_HOLES);
    if (ndead > MAX_HOLES) ndead = MAX_HOLES;
    Hole zone_holes[MAX_HOLES];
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
