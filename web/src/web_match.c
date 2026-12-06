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
#include "native/layout.h"         /* layout_roots, layout_structs: the names of the game's state (web_describe_address) */
#include "native/heap.h"           /* heap_record_containing */
#include "native/view_pass.h"      /* heap_record_index_drop */
#include "native/types.h"          /* game_car (web_view_car_state) */
#include "race/race_seats.h"       /* race_view_car */
#include "race/race_spectate.h"    /* a spectator's watched car */
#include "race/car_view_smooth.h"  /* the other cars eased after a rollback's correction: its stats */
#include <emscripten/heap.h>        /* emscripten_resize_heap */
#include "native/address_sort.h"   /* the holes in address order */
#include "render/ghost_car.h"       /* the leaderboards' ghost car */
#include "render/name_tags.h"       /* the other players' names over their cars */
#include <stddef.h>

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

/* the view state a snapshot keeps but the sim hash leaves out (cameras, display lists, HUD: one peer's own view of the race;
 * gcb_view_state_regions). Weak: a bridge without it leaves nothing out. Re-read at every hash: some of it lies in heap records that
 * move. */
extern int gcb_view_state_regions(GcbRegion *out, int max) __attribute__((weak));

typedef struct { uintptr_t lo, hi; } HashHole;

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

/* What the sim hash leaves out of the snapshot's ranges, into out (at most max; returns the count, which may exceed max):
 *   the view state (gcb_view_state_regions): this machine's own views, which differ between peers on different view seats;
 *   every fiber stack, whole (kernel_fiber_stacks [base, high)): the frames of a suspended thread, in its stack and its Asyncify buffer,
 *   hold the locals of the view passes that ran on it (natively too, rb_snapshot.c hashes no fiber stack). A snapshot keeps both. */
static int hash_holes(HashHole *out, int max, int stacks)
{
    int nview = gcb_view_state_regions ? gcb_view_state_regions(NULL, 0) : 0;
    int nstacks = stacks ? kernel_fiber_stacks(NULL, 0) : 0;
    int total = (nview > 0 ? nview : 0) + (nstacks > 0 ? nstacks : 0);
    if (total > max) return total;
    int n = 0;
    if (nview > 0) {
        GcbRegion view[nview];
        int got = gcb_view_state_regions(view, nview);
        if (got > nview) region_overflow("gcb_view_state_regions", got, nview);
        for (int i = 0; i < got; i++) out[n++] = (HashHole){ (uintptr_t)view[i].p, (uintptr_t)view[i].p + view[i].n };
    }
    if (nstacks > 0) {
        KernelStackRange stacks[nstacks];
        int got = kernel_fiber_stacks(stacks, nstacks);
        if (got > nstacks) region_overflow("kernel_fiber_stacks", got, nstacks);
        for (int i = 0; i < got; i++) out[n++] = (HashHole){ (uintptr_t)stacks[i].base, (uintptr_t)stacks[i].high };
    }
    HashHole scratch[n > 0 ? n : 1];
    address_sort(out, (size_t)n, sizeof out[0], offsetof(HashHole, lo), scratch);
    return n;
}

static uint64_t ops_hash(void *user)
{
    (void)user;
    uint32_t ranges[2 * HASH_MAX_RANGES];   /* on the C stack, which no snapshot holds */
    int n = gcb_web_snapshot_ranges((unsigned)(uintptr_t)ranges, HASH_MAX_RANGES);
    if (n > HASH_MAX_RANGES) region_overflow("the snapshot's ranges (hash)", n, HASH_MAX_RANGES);
    /* the holes, as many as there are (sized from their count; on the C stack, never in a snapshot) */
    int room = hash_holes(NULL, 0, 1);
    HashHole holes[room > 0 ? room : 1];
    int nholes = hash_holes(holes, room, 1);
    if (nholes > room) region_overflow("the hash's holes", nholes, room);
    LaneHash h = { { FNV_OFFSET, FNV_OFFSET ^ 1, FNV_OFFSET ^ 2, FNV_OFFSET ^ 3 }, 0 };
    for (int i = 0; i < n; i++) {
        uintptr_t at = ranges[2 * i], end = ranges[2 * i + 1];
        for (int k = 0; k < nholes && at < end; k++) {   /* the range less the holes in it */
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

/* the battle team of each car slot and whether its paint is that team's colour, as i32 pairs at out (16 slots): team_table[slot] and
 * 1 when SlotStatus.car_type is rgb_four[team] (the team colour a battle's car wears), else 0; tests of the online team pick */
EMSCRIPTEN_KEEPALIVE void web_match_car_teams(unsigned out)
{
    int32_t *o = (int32_t *)(uintptr_t)out;
    for (int s = 0; s < 16; s++) {
        int t = team_table[s];
        o[2 * s] = t;
        o[2 * s + 1] = t >= 0 && t < 4 && slots[s].car_type == rgb_four[t];
    }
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

/* the view side's counts (gcb_view_counts) as u32 at out: frames recorded, frames skipped, audio tasks mixed, audio tasks skipped, the
 * recorded frames' build time (us, wrapping), the texture cache's hits, misses and resets, the online post-race fields not drawn */
EMSCRIPTEN_KEEPALIVE void web_view_counts(unsigned out)
{
    GcbViewCounts c;
    gcb_view_counts(&c);
    uint32_t *o = (uint32_t *)(uintptr_t)out;
    o[0] = (uint32_t)c.frames_recorded; o[1] = (uint32_t)c.frames_skipped; o[2] = (uint32_t)c.audio_mixed; o[3] = (uint32_t)c.audio_skipped;
    o[4] = (uint32_t)c.build_us;
    o[5] = (uint32_t)c.tex_hits; o[6] = (uint32_t)c.tex_misses; o[7] = (uint32_t)c.tex_resets;
    o[8] = (uint32_t)c.post_race_hidden;
}

EMSCRIPTEN_KEEPALIVE void web_match_advance(unsigned tick_inputs) { g_result = gcb_match_advance((const GcbTickInputs *)(uintptr_t)tick_inputs); }
EMSCRIPTEN_KEEPALIVE void web_match_rollback_to(int tick) { g_result = gcb_match_rollback_to(tick); }
EMSCRIPTEN_KEEPALIVE void web_match_reset_to_start(void) { g_result = gcb_match_reset_to_start(); }
EMSCRIPTEN_KEEPALIVE void web_match_forget_shown(void) { gcb_match_forget_shown(); }
EMSCRIPTEN_KEEPALIVE int web_match_state_hash(int tick, unsigned out) { return gcb_match_state_hash(tick, (uint64_t *)(uintptr_t)out); }
EMSCRIPTEN_KEEPALIVE int web_match_simulated_tick(void) { return (int)gcb_match_simulated_tick(); }
EMSCRIPTEN_KEEPALIVE int web_match_over(void) { return gcb_match_over(); }
/* the match clock's rate in millionths (1000000: the full rate): the sound side keeps real time while it is slower (gcb_match_set_sound_rate) */
EMSCRIPTEN_KEEPALIVE void web_match_set_sound_rate(int millionths) { gcb_match_set_sound_rate(millionths / 1e6); }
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
    {
        Hole scratch[nholes > 0 ? nholes : 1];
        address_sort(holes, (size_t)nholes, sizeof holes[0], offsetof(Hole, lo), scratch);
    }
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

/* ---- a spectator (web/online SpectatorRun: a machine that watches a race it joined while it ran) ---- */

/* the linear memory reaches `end` (a state written from another machine may reach past this one's sim zone top); 1 when it does */
EMSCRIPTEN_KEEPALIVE int web_match_reserve(unsigned end)
{
    if ((size_t)end <= emscripten_get_heap_size()) return 1;
    return emscripten_resize_heap((size_t)end);
}

/* the state at a canonical tick was written over this machine's start (gcb_match_state_adopted); 0, or -1 with no match */
EMSCRIPTEN_KEEPALIVE int web_match_state_adopted(void) { return gcb_match_state_adopted(); }

/* the view watches car slot `car` (-1: the view seat's own); returns the car watched */
EMSCRIPTEN_KEEPALIVE int web_set_view_car(int car) { return gcb_set_view_car(car); }
/* the next car of the race in `direction` (+1 / -1) from the watched one, watched; returns it */
EMSCRIPTEN_KEEPALIVE int web_view_car_step(int direction) { return race_spectate_step(direction); }

/* the watched car as i32 at out: [0] the car (-1: none), [1] the cars of the race, [2] its place (1 = first), [3] its lap, [4] the race's laps
 * (0: none), [5] its player (-1: a drone's car); then its racer name, 16 bytes NUL-terminated */
EMSCRIPTEN_KEEPALIVE void web_spectate_info(unsigned out)
{
    int32_t *o = (int32_t *)(uintptr_t)out;
    u8 name[16] = { 0 };
    s32 place = 0, lap = 0, laps = 0;
    o[0] = race_spectate_car();
    o[1] = race_spectate_cars();
    view_pass_enter();
    int known = race_spectate_info(name, (s32)sizeof name, &place, &lap, &laps);
    view_pass_leave();
    o[2] = known ? place : 0;
    o[3] = known ? lap : 0;
    o[4] = known ? laps : 0;
    o[5] = o[0] >= 0 ? race_player_of_car(o[0]) : -1;
    memcpy(o + 6, name, sizeof name);
}

/* ---- desync diagnosis (web/online NetMatch's desync records) ---- */

/* the sim hash of the live state now, as the hash ticks take it (ops_hash), to out (u64): the forced-desync test checks that the byte it
 * flips is hashed */
EMSCRIPTEN_KEEPALIVE void web_match_live_hash(unsigned out) { *(uint64_t *)(uintptr_t)out = ops_hash(NULL); }

/* what the sim hash leaves out now (hash_holes: the view state, and with stacks 1 the fiber stacks) as [start, end) u32 pairs at out, at
 * most max; returns the count (may exceed max). A desync's page compare leaves them out, as the hash does; a debugging compare of the
 * stacks' live frames asks without the stacks. */
EMSCRIPTEN_KEEPALIVE int web_hash_holes(unsigned out, int max, int stacks)
{
    int room = hash_holes(NULL, 0, stacks);
    HashHole holes[room > 0 ? room : 1];
    int n = hash_holes(holes, room, stacks);
    uint32_t *o = (uint32_t *)(uintptr_t)out;
    for (int i = 0; i < n && i < max; i++) {
        o[2 * i] = (uint32_t)holes[i].lo;
        o[2 * i + 1] = (uint32_t)holes[i].hi;
    }
    return n;
}

/* the member of struct sid that holds native byte offset off (the last member starting at or before it), or NULL */
static const LayoutMember *member_at(int32_t sid, uint32_t off)
{
    if (sid < 0 || (unsigned)sid >= layout_nstructs) return NULL;
    const LayoutStruct *st = &layout_structs[sid];
    const LayoutMember *best = NULL;
    for (uint32_t i = st->first; i < st->first + st->nmem; i++)
        if (layout_members[i].native_off <= off && (!best || layout_members[i].native_off >= best->native_off)) best = &layout_members[i];
    return best;
}

/* "<struct>[<element>].<member>+<bytes>" for byte off of an array of struct sid elements stride bytes apart */
static int name_in_struct(char *o, size_t max, const char *what, int32_t sid, uint32_t stride, uint32_t off)
{
    uint32_t elem = stride ? off / stride : 0, in = stride ? off % stride : off;
    const LayoutMember *m = member_at(sid, in);
    if (m) return snprintf(o, max, "%s[%u].%s+%u", what, elem, m->name, in - m->native_off);
    return snprintf(o, max, "%s[%u]+%u", what, elem, in);
}

/* What the byte at `address` is, as text at out (at most max bytes, NUL-terminated); returns its length. A heap record's struct, element and
 * member (with the sim zone offset), a layout root's name, element and member, or the address in the statics or the sim zone. */
EMSCRIPTEN_KEEPALIVE int web_describe_address(unsigned address, unsigned out, int max)
{
    char *o = (char *)(uintptr_t)out;
    size_t cap = max > 0 ? (size_t)max : 0;
    if (!cap) return 0;
    const uint8_t *p = (const uint8_t *)(uintptr_t)address;
    ProgramZoneInfo sim;
    program_heap_zone_info(PROGRAM_ZONE_SIM, &sim);
    int n;
    {   /* a game thread's fiber stack: the lower half its Asyncify buffer (the saved frames, up to the used end), the upper half its C stack */
        const void *base;
        size_t bytes;
        const char *thread = kernel_fiber_stack_owner(p, &base, &bytes);
        if (thread) {
            uintptr_t dead[128][2];
            int nd = fiber_emscripten_dead_ranges(dead, 128);
            const char *part = "live";
            for (int i = 0; i < nd && i < 128; i++)
                if ((uintptr_t)p >= dead[i][0] && (uintptr_t)p < dead[i][1]) part = "dead";
            uintptr_t off = (uintptr_t)p - (uintptr_t)base;
            if (off < bytes / 2) n = snprintf(o, cap, "fiber stack of %s: Asyncify buffer +0x%lx (%s)", thread, (unsigned long)off, part);
            else n = snprintf(o, cap, "fiber stack of %s: C stack, 0x%lx below its top (%s)", thread, (unsigned long)(bytes - off), part);
            return n < 0 ? 0 : (int)((size_t)n < cap ? (size_t)n : cap - 1);
        }
    }
    if (p >= sim.base && p < sim.top) {
        const HeapRecordEntry *r = heap_record_containing(p);
        unsigned zoff = (unsigned)(p - sim.base);
        if (r) {
            uint32_t size = layout_structs[r->sid].native_size;
            char what[96];
            snprintf(what, sizeof what, "heap %s", layout_structs[r->sid].name);
            n = name_in_struct(o, cap, what, r->sid, size, (uint32_t)(p - (const uint8_t *)r->host));
            if (n >= 0 && (size_t)n < cap) n += snprintf(o + n, cap - (size_t)n, " (sim zone+0x%x)", zoff);
        } else {
            n = snprintf(o, cap, "sim zone+0x%x (no heap record)", zoff);
        }
        heap_record_index_drop();   /* the index is a cache of the view side: leave none built by a host query */
        return n < 0 ? 0 : (int)((size_t)n < cap ? (size_t)n : cap - 1);
    }
    for (unsigned i = 0; i < layout_nroots; i++) {
        const LayoutRoot *r = &layout_roots[i];
        uint32_t elems = r->seats > r->count ? r->seats : r->count;
        uint32_t stride = r->native_stride ? r->native_stride : r->width;
        const uint8_t *lo = r->ptr, *hi = lo + (size_t)(elems ? elems : 1) * stride;
        if (p < lo || p >= hi) continue;
        uint32_t off = (uint32_t)(p - lo);
        if (r->sid >= 0) n = name_in_struct(o, cap, r->name, r->sid, stride, off);
        else n = snprintf(o, cap, "%s[%u]+%u", r->name, stride ? off / stride : 0, stride ? off % stride : off);
        return n < 0 ? 0 : (int)((size_t)n < cap ? (size_t)n : cap - 1);
    }
    n = snprintf(o, cap, "static 0x%x", address);
    return n < 0 ? 0 : (int)((size_t)n < cap ? (size_t)n : cap - 1);
}

/* the watched car's state now (debugging the frames a test captures), as i32 at out: its car slot, crash, wreck, respawn event, respawn
 * counter (gcb_car_wreck), camera mode (CarData.render_state), place locked, place, speed (ft/s, rounded) */
EMSCRIPTEN_KEEPALIVE void web_view_car_state(unsigned out)
{
    int32_t *o = (int32_t *)(uintptr_t)out;
    int car = race_view_car(0);
    GcbWreck w;
    GcbCar c;
    gcb_car_wreck(car, &w);
    gcb_car(car, &c);
    o[0] = car; o[1] = w.crash; o[2] = w.wreck; o[3] = w.respawnEvent; o[4] = w.respawn;
    o[5] = game_car[car & 15].render_state; o[6] = game_car[car & 15].place_locked; o[7] = c.place; o[8] = (int32_t)(c.speed + 0.5f);
}

/* what decides whether car `car`'s body is drawn (debugging the frames a test captures), as i32 at out: Car.in_game (-1: no such
 * car), CarData.flags, collidable, colour alpha (CarData.color), in_tunnel, render_state, view_slot, the flags word of its root scene
 * node (car_part_slots[car].model_nodes[0]: bit 31 hides it everywhere, bit 8 + v in view v) and of its body node
 * (car_part_slots[car].node), Car.respawn, Car.done_b, Car.hide_car, the slot's kind (SlotStatus.kind: 0 drone, 6 human), Car.clock and
 * CarData.collide_time in ms, the game's frame counter (framecount) (16 words) */
EMSCRIPTEN_KEEPALIVE void web_car_body_state(int car, unsigned out)
{
    int32_t *o = (int32_t *)(uintptr_t)out;
    memset(o, 0, 16 * sizeof *o);
    if (car < 0 || car >= race_car_slots()) { o[0] = -1; return; }
    const CarData *c = &game_car[car];
    const Car *m = &cars[car];
    const CarPartSlot *s = &car_part_slots[car];
    o[0] = m->in_game; o[1] = (int32_t)c->flags; o[2] = c->collidable; o[3] = (int32_t)c->color; o[4] = c->in_tunnel;
    o[5] = c->render_state; o[6] = c->view_slot;
    o[7] = s->model_nodes[0] > 0 ? (int32_t)models[s->model_nodes[0]].flags : 0;
    o[8] = s->node > 0 ? (int32_t)models[s->node].flags : 0;
    o[9] = m->respawn; o[10] = m->done_b; o[11] = m->hide_car;
    o[12] = slots[car].kind; o[13] = (int32_t)(m->clock * 1000.0f); o[14] = (int32_t)(c->collide_time * 1000.0f);
    o[15] = (int32_t)framecount;
}

/* every car's position at match tick `tick`, a tick that recorded a frame (gcb_hle_frame_cars): x, y, z (ft) and kind (2 human, 1 AI) as
 * 4 f32 per car at out (16 cars' room); the number of cars, 0 when that tick is not among the last few. The net stats' jitter and
 * correction measures (web/online/src/net-stats.ts) */
EMSCRIPTEN_KEEPALIVE int web_frame_cars(int tick, unsigned out) { return gcb_hle_frame_cars(tick, (float (*)[4])(uintptr_t)out); }

/* what the easing of the other cars did in this match (race/car_view_smooth.h): car ticks drawn off their simulated pose, snaps past the
 * snap distance, the largest offset in thousandths of a foot; 3 i32 at out */
EMSCRIPTEN_KEEPALIVE void web_smooth_stats(unsigned out)
{
    CarViewSmoothStats s;
    car_view_smooth_stats(&s);
    int32_t *o = (int32_t *)(uintptr_t)out;
    o[0] = (int32_t)s.eased_car_ticks; o[1] = (int32_t)s.snaps; o[2] = (int32_t)(s.max_offset_ft * 1000.0f);
}

/* ---- leaderboard runs (web/online/src/leaderboard-run.ts; web/README.md "Leaderboards") ----
 * A run for the boards is a match of one human seat from the direct start (gcb.h GcbMatchConfig.direct): single race, practice or stunt,
 * played on this page alone. Its board's rules are fixed here, so every run of a board starts alike and replays alike (the lobby's
 * verifier runs this module in Node over the run's input log):
 *   race      6 cars (the player and 5 drones), the game's default laps, drones' difficulty and catch-up;
 *   practice  the player's car alone (game_mode 1);
 *   stunt     the player's car alone in the arena, the game's default time limit;
 *   race alone  the race of SOLO_RACE (game_mode 0, its laps, its timing) with the player's car alone: no drones. TIME TRIAL on a race
 *             track (web/online/src/browser/records-run.ts, RunSetup.drones false): the player and the ghost, which is drawn, not raced.
 *             The match's car count only: the game's race code is the same as for any race of one human and no AI fill.
 * direction 0 forward, 1 mirrored, 2 backward (race and practice). */
enum { SOLO_RACE = 0, SOLO_PRACTICE = 1, SOLO_STUNT = 2, SOLO_RACE_ALONE = 3 };
#define SOLO_RACE_CARS 6
#define BEST_LAP_NONE 5999.0f   /* best_lap[] before a lap is done (race_lap_state_reset: 5999.999) */

/* the result in web_match_result: 0 at tick -1; -2 a board that does not exist */
EMSCRIPTEN_KEEPALIVE void web_match_begin_solo(unsigned resources, int mode, int track, int direction, int car, int paint, unsigned seed,
                                               int hash_interval)
{
    static const GcbSnapshotOps ops = { NULL, ops_save, ops_restore, ops_hash };
    GcbMatchConfig config = { 0 };
    int tracks = mode == SOLO_STUNT ? 4 : 6;
    if (mode < SOLO_RACE || mode > SOLO_RACE_ALONE || track < 0 || track >= tracks || direction < 0 || direction > 2 ||
        (mode == SOLO_STUNT && direction != 0) || car < 0 || car > 12) {
        g_result = -2;
        return;
    }
    config.mode = mode == SOLO_RACE || mode == SOLO_RACE_ALONE ? GCB_MODE_RACE : mode == SOLO_PRACTICE ? GCB_MODE_PRACTICE : GCB_MODE_STUNT;
    config.venue = mode == SOLO_STUNT ? 14 + track : track;
    config.direct = 1;
    config.car = car;
    config.players = config.humans = 1;
    config.local_views = 1;
    config.cars = mode == SOLO_RACE ? SOLO_RACE_CARS : 1;
    config.ai_level = config.catch_up = -1;
    config.mirror = direction == 1;
    config.backward = direction == 2;
    config.seed = seed;
    config.start_after = 60;
    config.hash_interval = hash_interval > 0 ? hash_interval : 30;
    config.seat_port[0] = 1;
    config.seat_car[0].car = car;
    config.seat_car[0].paint = paint >= 0 && paint <= 2 ? paint : -1;
    gcb_set_view_seat(0);
    gcb_set_view_scope(program_heap_view_enter, program_heap_view_leave);
    g_result = gcb_match_begin((const char *)(uintptr_t)resources, &config, &ops);
}

/* the run's result now, as i32 at out: [0] over (gcb_match_over), [1] the car finished the race, [2] its race time in ms (-1: not
 * finished), [3] its best lap in ms (-1: no lap done), [4] laps done, [5] the stunt score. A host query: read as a view pass reads */
EMSCRIPTEN_KEEPALIVE void web_solo_result(unsigned out)
{
    int32_t *o = (int32_t *)(uintptr_t)out;
    int car = gcb_player_car_of(0);
    GcbCar c;
    GcbCarScores scores;
    view_pass_enter();
    gcb_car(car, &c);
    gcb_car_scores(car, &scores);
    float best = car >= 0 && car < 16 ? best_lap[car] : BEST_LAP_NONE + 1.0f;
    view_pass_leave();
    o[0] = gcb_match_over();
    o[1] = c.finished != 0;
    o[2] = c.finished ? (int32_t)(c.finishTime * 1000.0f + 0.5f) : -1;
    o[3] = best < BEST_LAP_NONE ? (int32_t)(best * 1000.0f + 0.5f) : -1;
    o[4] = c.lap;
    o[5] = scores.stunt_score;
}

/* the pose of the local player's car as its model's root node holds it (what the frame draws), as f32 at out: the 3x3 rotation (row-major),
 * then the world position; and [12..14] the car's physics position (GcbCar.pos). Returns 0 when the car has no model yet */
EMSCRIPTEN_KEEPALIVE int web_car_pose(unsigned out)
{
    float *o = (float *)(uintptr_t)out;
    int car = gcb_player_car_of(0);
    if (car < 0 || car >= RACE_SEATS) return 0;
    int node = (int)car_part_slots[car].model_nodes[0];
    if (node <= 0 || node >= (int)(sizeof models / sizeof models[0]) || models[node].obj == NULL) return 0;
    const Xform *x = models[node].obj;
    for (int i = 0; i < 9; i++) o[i] = x->m[i];
    o[9] = x->pos_x; o[10] = x->pos_y; o[11] = x->pos_z;
    GcbCar c;
    view_pass_enter();
    gcb_car(car, &c);
    view_pass_leave();
    o[12] = c.pos[0]; o[13] = c.pos[1]; o[14] = c.pos[2];
    return 1;
}

/* the ghost car this instance draws (render/ghost_car.h): pose as web_car_pose gives it (12 f32 at pose), drawn with the local player's car
 * model; active 0 removes it */
EMSCRIPTEN_KEEPALIVE void web_ghost_set(int active, unsigned pose)
{
    const float *p = (const float *)(uintptr_t)pose;
    if (!active || !p) { ghost_car_set(0, 0, NULL, NULL); return; }
    ghost_car_set(1, gcb_player_car_of(0), p, p + 9);
}

/* the models the ghost car's walks drew so far (a test checks that a ghost was drawn) */
EMSCRIPTEN_KEEPALIVE int web_ghost_models_drawn(void) { return ghost_car_models_drawn(); }

/* the car bodies the views drew (render/ghost_car.h car_bodies_counts) as CAR_BODIES_COUNTS i32 at out: frames checked, frames with a
 * racing car's body missing, the last frame's cars with a missing body (bit per car), its ghosting cars, its racing cars, the models the
 * ghosting cars' translucent walks drew so far, the ghosting cars' frames, those with the body shown, the runs of shown frames, those
 * shorter than one and a half fields, the cars drawn beyond their cull distance */
EMSCRIPTEN_KEEPALIVE void web_car_bodies(unsigned out) { car_bodies_counts((s32 *)(uintptr_t)out); }

/* the other players' names over their cars (render/name_tags.h): the page's "Show player names", and the tags view `view` drew last frame
 * as i32 at out (name_tags_state: the count, then per tag the player, x, y, alpha, depth and distance; at most `max` tags) */
EMSCRIPTEN_KEEPALIVE void web_name_tags_set(int on) { name_tags_set(on); }
EMSCRIPTEN_KEEPALIVE int web_name_tags(int view, unsigned out, int max) { return name_tags_state(view, (int *)(uintptr_t)out, max); }

/* where the game is, as i32 at out: [0] the game state word (gcb_game_state: the race states 0x00040000 .. 0x02000000, the front end
 * below them), [1] the post-race screen's mode (results_screen_mode: 3 the high-score entry, 5 the top-5 table). A board run from the
 * game's menus plays on through the post-race screens after its log ends (web/online/src/browser/solo-session.ts) */
EMSCRIPTEN_KEEPALIVE void web_solo_phase(unsigned out)
{
    int32_t *o = (int32_t *)(uintptr_t)out;
    o[0] = (int32_t)gcb_game_state();
    o[1] = (int32_t)results_screen_mode;
}
