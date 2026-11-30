/* tools/rollback/dl_peak.c — the most a frame uses of its display-list areas, for sizing the frame blocks (native/gfx3d.h). NEW (online).
 *
 * One match on the app's bridge, started the way a host starts it (gcb_match_begin, the direct start): a venue, N cars of which H are humans
 * (default: the K local views in a race, the rest drones; every car in a battle, stunt or obstacle match, which have no drones), K local views
 * (the first K humans; the others are remote seats on scripted pads), the view on as in the app (every frame recorded for the renderer, gcb_frame_list_peaks), the high-quality view
 * detail on request. Every human holds the accelerator and steers by a slow pattern of its own, so the cars spread over the course. After
 * FIELDS fields it prints one line:
 *   PEAK venue=V mode=M cars=N humans=H views=K hq=H fields=F frames=.. recorded=.. wide_frames=.. cmds=.. matrices=.. lookats=.. vertices=.. cmds_2d=..
 *        dropped_frames=..
 *   POOLS scene_sim=USED/SIZE scene_view=.. sound_sources=.. sound_cmds=.. skipped=S,V,A,C
 * (the pools' high-water marks over the whole run, boot and menus included, gcb_pool_peaks: the simulation's scene nodes, the view's of the
 * online match, the sound sources and the sound command blocks; skipped: the requests each full pool gave nothing)
 * and exits 0 when no frame ran out of an area (dropped_frames 0) and no pool ran out, 1 when one did, 2 when the match could not run.
 *   --backward, --mirror  a race track's alternate direction, mirrored
 *   --pool-limits S,V,A,C  the pools count as full at S simulation scene nodes, V view scene nodes, A sound sources and C sound command blocks
 *                      (0: the pool's size; gcb_pool_test_limits), so the run goes through what a full pool does: exits 0 when it ran to the end
 *                      and some request was skipped, 1 when none was
 *   --original-blocks  every frame in the original's frame blocks (gcb_frame_blocks_original): a heavy match outgrows them, and the run checks
 *                      that it goes on (the frames drop what does not fit); exits 0 when it ran to the end and some frame dropped, 1 when none did
 *
 *   dl_peak RESOURCES [--venue V] [--cars N] [--humans H] [--views K] [--hq] [--fields F] [--seed S] [--backward] [--mirror]
 *          [--original-blocks] [--pool-limits S,V,A,C]
 */
#include "gcb.h"
#include "native/program_heap.h"
#include "rb_snapshot.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SEATS 16
#define BUTTON_A 0x8000u

static int mode_of(int venue)
{
    if (venue >= 6 && venue <= 13) return GCB_MODE_BATTLE;
    if (venue >= 14 && venue <= 17) return GCB_MODE_STUNT;
    if (venue == 18) return GCB_MODE_OBSTACLE;
    return GCB_MODE_RACE;
}

/* the pad of human `seat` at `field`: the accelerator held, the stick swept left and right on a period of its own */
static uint32_t pad_of(int seat, long field)
{
    long period = 90 + 37 * seat;
    long phase = field % period;
    int x = (int)((phase < period / 2 ? phase : period - phase) * 120 / (period / 2)) - 60;
    return BUTTON_A << 16 | (uint32_t)(uint8_t)(int8_t)x << 8;
}

static uint64_t sim_hash_of(void *user) { (void)user; return machine_sim_hash(); }

int main(int argc, char **argv)
{
    const char *resources = NULL;
    int venue = 1, cars = 16, humans = 0, views = 4, hq = 0, fields = 1800, original_blocks = 0, backward = 0, mirror = 0;
    uint32_t seed = 2049;
    unsigned limits[4] = { 0, 0, 0, 0 };
    int limited = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--hq")) { hq = 1; continue; }
        if (!strcmp(a, "--original-blocks")) { original_blocks = 1; continue; }
        if (!strcmp(a, "--backward")) { backward = 1; continue; }
        if (!strcmp(a, "--mirror")) { mirror = 1; continue; }
        if (a[0] != '-') { resources = a; continue; }
        if (!v) { fprintf(stderr, "dl_peak: %s needs a value\n", a); return 2; }
        if (!strcmp(a, "--venue")) venue = atoi(v);
        else if (!strcmp(a, "--cars")) cars = atoi(v);
        else if (!strcmp(a, "--humans")) humans = atoi(v);
        else if (!strcmp(a, "--views")) views = atoi(v);
        else if (!strcmp(a, "--fields")) fields = atoi(v);
        else if (!strcmp(a, "--seed")) seed = (uint32_t)strtoul(v, NULL, 0);
        else if (!strcmp(a, "--pool-limits")) {
            if (sscanf(v, "%u,%u,%u,%u", &limits[0], &limits[1], &limits[2], &limits[3]) != 4) { fprintf(stderr, "dl_peak: --pool-limits S,V,A,C\n"); return 2; }
            limited = 1;
        }
        else { fprintf(stderr, "dl_peak: unknown option %s\n", a); return 2; }
        i++;
    }
    if (humans == 0) humans = mode_of(venue) == GCB_MODE_RACE ? views : cars;
    if (!resources || views < 1 || views > 4 || humans < views || cars < humans || cars > MAX_SEATS || fields < 1) {
        fprintf(stderr, "usage: dl_peak RESOURCES [--venue V] [--cars N] [--humans H] [--views K] [--hq] [--fields F] [--seed S] [--backward] [--mirror] [--original-blocks] [--pool-limits S,V,A,C]\n");
        return 2;
    }
    setenv("RUSH_PAK", "none", 1);
    gcb_set_view_scope(program_heap_view_enter, program_heap_view_leave);
    program_heap_view_enter();
    gcb_audio_init(48000.0, 0);
    program_heap_view_leave();
    gcb_pak_setup(NULL);

    GcbMatchConfig config;
    memset(&config, 0, sizeof config);
    config.mode = mode_of(venue);
    config.venue = venue;
    config.car = 2;
    config.players = humans;
    config.seed = seed;
    config.start_after = 60;
    config.hash_interval = 30;
    config.direct = 1;
    config.humans = humans;
    config.cars = cars;
    config.local_views = views;
    config.ai_level = config.catch_up = -1;
    config.backward = backward;
    config.mirror = mirror;
    for (int h = 0; h < MAX_SEATS; h++) {
        config.seat_car[h].car = h % 13;
        config.seat_car[h].paint = -1;
        config.seat_car[h].team = h % 4;
    }
    gcb_set_view_detail(hq);
    gcb_frame_blocks_original(original_blocks);
    gcb_pool_test_limits(limits[0], limits[1], limits[2], limits[3]);
    GcbSnapshotOps ops;
    machine_snapshot_ring_ops(&ops, 8);   /* the match host keeps snapshots; nothing rolls back here */
    ops.hash = sim_hash_of;
    if (gcb_match_begin(resources, &config, &ops) != 0) { fprintf(stderr, "dl_peak: the match did not start\n"); return 2; }

    GcbFrameListPeaks peaks;
    gcb_frame_list_peaks(&peaks, 1);   /* the race's frames only, not the boot's */
    float audio_sink[2 * 4096];
    long start = gcb_match_start_field();
    for (long f = 1; f <= fields; f++) {
        GcbTickInputs ti;
        memset(&ti, 0, sizeof ti);
        ti.tick = (int32_t)(f - 1);
        ti.canonical = 1;
        ti.seat_count = humans;
        for (int s = 0; s < humans; s++) ti.inputs[s] = pad_of(s, start + f);
        if (gcb_match_advance(&ti) != 0) { fprintf(stderr, "dl_peak: the match stopped at field %ld\n", f); return 2; }
        gcb_audio_render(audio_sink, 800);   /* the speakers' pull, as the app's audio thread */
    }
    gcb_frame_list_peaks(&peaks, 0);
    GcbViewCounts vc;
    gcb_view_counts(&vc);
    printf("PEAK venue=%d mode=%d cars=%d humans=%d views=%d hq=%d fields=%d frames=%u recorded=%ld wide_frames=%u cmds=%u matrices=%u lookats=%u vertices=%u "
           "cmds_2d=%u dropped_frames=%u\n", venue, config.mode, gcb_num_cars(), humans, views, hq, fields, peaks.frames, vc.frames_recorded,
           peaks.wide_frames, peaks.cmds, peaks.matrices, peaks.lookats, peaks.vertices, peaks.cmds_2d, peaks.dropped_frames);
    GcbPoolPeaks pools;
    gcb_pool_peaks(&pools, 0);
    uint32_t skipped = pools.scene_sim.skipped + pools.scene_view.skipped + pools.sound_sources.skipped + pools.sound_cmds.skipped;
    printf("POOLS venue=%d cars=%d humans=%d views=%d hq=%d backward=%d mirror=%d scene_sim=%u/%u scene_view=%u/%u sound_sources=%u/%u "
           "sound_cmds=%u/%u skipped=%u,%u,%u,%u\n", venue, gcb_num_cars(), humans, views, hq, backward, mirror, pools.scene_sim.used,
           pools.scene_sim.capacity, pools.scene_view.used, pools.scene_view.capacity, pools.sound_sources.used, pools.sound_sources.capacity,
           pools.sound_cmds.used, pools.sound_cmds.capacity, pools.scene_sim.skipped, pools.scene_view.skipped, pools.sound_sources.skipped,
           pools.sound_cmds.skipped);
    if (original_blocks) return peaks.dropped_frames ? 0 : 1;
    if (limited) return skipped ? 0 : 1;
    return peaks.dropped_frames || skipped ? 1 : 0;
}
