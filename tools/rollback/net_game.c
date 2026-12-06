/* tools/rollback/net_game.c — one peer's game for the protocol tests (online/test/native-rollback.test.ts): the native game, driven
 * tick by tick over two FIFOs by a NetSession in Node, with the calls the web host makes on the Wasm module.
 *
 *   net_game RESOURCES IN_FIFO OUT_FIFO [--mode race|circuit|battle|stunt] [--track T] [--laps L] [--seed S] [--race-no N]
 *            [--teams 0|1] [--points P] [--minutes M] [--seats KIND:CAR:NAME[:COLOUR],...] [--start-after N] [--hash-interval K]
 *            [--view-seat S]   (the seat this peer watches: OnlineMatch.your_seat, gcb_set_view_seat)
 *            [--circuit-race R] [--standings P0,P1,..]
 *            [--local-name NAME]   (this machine's player as the ONLINE screens' host publishes it, with its seat: per-peer state that
 *                                   must stay out of the sim hash, as gcb_view_regions keeps the screens' statics)   (a circuit series' race and each seat's points so far: OnlineMatch.circuit_race, standings)
 *
 * The match request (the lobby's, as the ONLINE screens' OnlineMatch) becomes the match start through gcb_match_config_from_online:
 * power-on, no Controller Pak, the direct start (game/race/match_start.h: every seat's car, the mode's rules), the host's seed and laps;
 * tick 0 of the protocol is the first field after it. Everything goes through the bridge's match calls (gcb.h "the online match"),
 * with a ring of machine snapshots (rb_snapshot.h) as its snapshots. Once started it writes "ready start_field=N"; then commands, one line
 * each, every one answered with one line:
 *   step T C N I0 .. I(N-1) [M TYPE0 SEAT0 ..]   gcb_match_advance: tick T, canonical C, N seats' packed inputs, M timeline events -> "ok T"
 *   restore T            gcb_match_rollback_to(T): the state before tick T -> "ok T"
 *   hash T               gcb_match_state_hash(T) -> "hash T HEX"
 *   reset                gcb_match_reset_to_start -> "ok"
 *   stats                -> "stats ticks=.. resimulated=.. restores=.. tick_ms=.. resim_tick_ms=.. restore_ms=.. over=.."
 *   pilot SEAT           a bot player's pad for the seat, read from this peer's state: A held, the drone pilot's stick -> "pilot PACKED"
 *   results              gcb_match_results -> "results N over=0|1 races=R SEAT:KIND:TIME_MS:SCORE ..." in the mode's results order
 *                        (a drone's seat is its AI seat; time -1: not finished or not a race; score: battle kills, stunt points, a circuit
 *                        race's series points; R: a circuit's races)
 *   dump FILE            the bytes the hash covers, to FILE (debugging: two processes' dumps compared) -> "ok"
 *   frame FILE           the last frame's memory as the renderer reads it (8 MB; tools/render rdl_dump --task 0, rhle_render) -> "ok"
 *   quit
 * A step of a tick that was simulated before (after a restore) is a re-simulation: the view is off. The hash is
 * the raw sim memory hash (rb_snapshot.h): the process runs without ASLR and the program heap at fixed addresses, so two processes of
 * the same binary hash the same state alike, as two Wasm instances do. */
#include "gcb.h"
#include "gcb_online.h"
#include "native/program_heap.h"
#include "native/app.h"   /* gfx_page_read */
#include "rb_snapshot.h"

#include <errno.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define RING 32                              /* snapshots kept: the protocol rolls back at most rollbackWindow (10) ticks */
#define MAX_SEATS 16
#define MAX_TICKS 100000
#define POSIX_SPAWN_DISABLE_ASLR 0x0100      /* Darwin's private posix_spawn flag (the one lldb uses) */

extern char **environ;

typedef struct GameState {
    long ticks, resimulated, restores;
    double tick_ms, resim_ms, restore_ms;
    long highest;
} GameState;
static GameState *G;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

/* the same process again without address randomisation, so its statics and zones lie where every other instance's lie */
static void reexec_without_aslr(char **argv)
{
    if (getenv("NET_GAME_NO_ASLR")) return;
    setenv("NET_GAME_NO_ASLR", "1", 1);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_DISABLE_ASLR | POSIX_SPAWN_SETEXEC);
    int rc = posix_spawn(NULL, argv[0], NULL, &at, argv, environ);
    fprintf(stderr, "net_game: cannot re-exec without ASLR (%s)\n", strerror(rc));
    exit(2);
}

/* the 8 MB the renderer reads, page by page as the bridge's frame recording reads it (gfx_page_read: the frame blocks and vertex buffers
 * composed from the typed state); the first word is the byte-order mark rdl_dump looks for (the page source has no exception vector there) */
#define FRAME_IMAGE_BYTES 0x800000u
static int frame_image_write_in_view(const char *path);
/* the frame's memory as the renderer reads it, to a file: a host query, so its buffers (the image, the record encodings gfx_page_read
 * makes) are the view zone's; in the sim zone they would move the allocator's top and every later allocation with it */
static int frame_image_write(const char *path)
{
    program_heap_view_enter();
    int rc = frame_image_write_in_view(path);
    program_heap_view_leave();
    return rc;
}

static int frame_image_write_in_view(const char *path)
{
    uint8_t *img = calloc(1, FRAME_IMAGE_BYTES);
    if (!img) return -1;
    for (uint32_t pa = 0; pa < FRAME_IMAGE_BYTES; pa += 4096) gfx_page_read(pa, img + pa, 4096);
    static const uint8_t mark[4] = { 0x3c, 0x1a, 0x80, 0x00 };
    memcpy(img, mark, sizeof mark);
    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(img, 1, FRAME_IMAGE_BYTES, f) == FRAME_IMAGE_BYTES;
    if (f) fclose(f);
    free(img);
    return ok ? 0 : -1;
}

/* "step T C N I0 .. I(N-1) [M TYPE0 SEAT0 ..]" */
static int parse_step(const char *p, GcbTickInputs *ti)
{
    int k = 0;
    long t;
    memset(ti, 0, sizeof *ti);
    if (sscanf(p, "%ld %d %d%n", &t, &ti->canonical, &ti->seat_count, &k) != 3) return -1;
    if (ti->seat_count < 0 || ti->seat_count > GCB_MATCH_SEATS) return -1;
    ti->tick = (int32_t)t;
    p += k;
    for (int s = 0; s < ti->seat_count; s++) {
        unsigned long v;
        if (sscanf(p, "%lu%n", &v, &k) != 1) return -1;
        ti->inputs[s] = (uint32_t)v;
        p += k;
    }
    int m = 0;
    if (sscanf(p, "%d%n", &m, &k) == 1) {
        p += k;
        for (int i = 0; i < m && i < GCB_MATCH_SEATS; i++) {
            if (sscanf(p, "%d %d%n", &ti->events[i].type, &ti->events[i].seat, &k) != 2) return -1;
            p += k;
            ti->nevents = i + 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: net_game RESOURCES IN_FIFO OUT_FIFO [--mode M] [--track T] [--laps L] [--seed S] [--race-no N] [--seats KIND:CAR:NAME,...] "
                        "[--start-after N] [--hash-interval K]\n");
        return 2;
    }
    reexec_without_aslr(argv);
    G = mmap(NULL, sizeof *G, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (G == MAP_FAILED) return 2;
    /* the lobby's match request, as the ONLINE screens hand it to the match start (OnlineMatch, game/boot/online_link.h). On this function's
     * stack, not in the program's statics: the sim hash covers those, and your_seat is this peer's own */
    OnlineMatch match;
    memset(&match, 0, sizeof match);
    match.valid = 1;
    match.mode = ONLINE_MODE_RACE;
    match.laps = 1;
    match.seed = 2049;
    int start_after = -1, hash_interval = 30, view_seat = -1;   /* start_after -1: the online match's own (gcb_match_config_from_online) */
    const char *local_name = NULL;
    for (int i = 4; i + 1 < argc; i += 2) {
        const char *a = argv[i], *v = argv[i + 1];
        if (!strcmp(a, "--mode")) match.mode = !strcmp(v, "battle") ? ONLINE_MODE_BATTLE : !strcmp(v, "stunt") ? ONLINE_MODE_STUNT
                                               : !strcmp(v, "circuit") ? ONLINE_MODE_CIRCUIT : ONLINE_MODE_RACE;
        else if (!strcmp(a, "--track")) match.track = atoi(v);
        else if (!strcmp(a, "--laps")) match.laps = atoi(v);
        else if (!strcmp(a, "--seed")) match.seed = (uint32_t)strtoul(v, NULL, 0);
        else if (!strcmp(a, "--race-no")) match.race_no = atoi(v);
        else if (!strcmp(a, "--teams")) match.teams = atoi(v);
        else if (!strcmp(a, "--points")) match.points = atoi(v);
        else if (!strcmp(a, "--minutes")) match.minutes = atoi(v);
        else if (!strcmp(a, "--seats")) {   /* KIND:CAR:NAME[:COLOUR] per seat, comma separated; KIND human | ai | open */
            char buf[1024];
            snprintf(buf, sizeof buf, "%s", v);
            char *save = NULL;
            for (char *tok = strtok_r(buf, ",", &save); tok && match.seat_count < ONLINE_MAX_SEATS; tok = strtok_r(NULL, ",", &save)) {
                OnlineSeat *seat = &match.seats[match.seat_count++];
                char kind[16] = "", name[ONLINE_PLAYER_NAME] = "";
                int car = 0, colour = -1;
                sscanf(tok, "%15[^:]:%d:%15[^:]:%d", kind, &car, name, &colour);
                seat->colour = colour;
                seat->kind = !strcmp(kind, "human") ? ONLINE_SEAT_HUMAN : !strcmp(kind, "ai") ? ONLINE_SEAT_AI : ONLINE_SEAT_OPEN;
                seat->car = car;
                memcpy(seat->name, name, sizeof seat->name);
            }
        }
        else if (!strcmp(a, "--start-after")) start_after = atoi(v);
        else if (!strcmp(a, "--hash-interval")) hash_interval = atoi(v);
        else if (!strcmp(a, "--view-seat")) view_seat = atoi(v);
        else if (!strcmp(a, "--circuit-race")) match.circuit_race = atoi(v);
        else if (!strcmp(a, "--local-name")) local_name = v;
        else if (!strcmp(a, "--standings")) {
            const char *c = v;
            for (int k = 0; k < ONLINE_MAX_SEATS && *c; k++) {
                match.standings[k] = atoi(c);
                while (*c && *c != ',') c++;
                if (*c == ',') c++;
            }
        }
        else { fprintf(stderr, "net_game: unknown option %s\n", a); return 2; }
    }
    match.your_seat = view_seat;   /* the seat this peer watches (gcb_match_config_from_online: gcb_set_view_seat) */
    if (local_name) {   /* what the screens' host publishes on this machine: its player, its seat, the match it was handed */
        OnlineState mine;   /* on the stack: the mailbox copies it */
        memset(&mine, 0, sizeof mine);
        snprintf(mine.player_name, sizeof mine.player_name, "%s", local_name);
        mine.room.in_room = 1;
        mine.room.your_seat = view_seat;
        mine.match = match;
        online_link_publish(&mine);
    }
    GcbMatchConfig config;
    if (gcb_match_config_from_online(&match, &config) != 0) { fprintf(stderr, "net_game: the match start cannot build this match\n"); return 2; }
    if (start_after > 0) config.start_after = start_after;
    config.hash_interval = hash_interval;
    gcb_set_view_scope(program_heap_view_enter, program_heap_view_leave);
    GcbSnapshotOps ops;
    machine_snapshot_ring_ops(&ops, RING);
    if (gcb_match_begin(argv[1], &config, &ops) != 0) { fprintf(stderr, "net_game: the match start failed\n"); return 1; }
    G->highest = -1;

    FILE *in = fopen(argv[2], "r");
    FILE *out = fopen(argv[3], "w");
    if (!in || !out) { fprintf(stderr, "net_game: cannot open the FIFOs\n"); return 2; }
    setvbuf(out, NULL, _IOLBF, 0);
    ProgramZoneInfo zone;
    program_heap_zone_info(PROGRAM_ZONE_SIM, &zone);
    fprintf(out, "ready start_field=%ld zone=%p image=%p\n", gcb_match_start_field(), (void *)zone.base, (void *)&G);
    /* debugging: NET_GAME_PAGE_LOG=PREFIX writes each hashed tick's per-page hashes, its latest step, to PREFIX.<view seat>.<tick>
     * (rb_snapshot.h machine_sim_page_hashes; tools compare two peers') */
    const char *page_prefix = getenv("NET_GAME_PAGE_LOG");
    char line[4096];
    while (fgets(line, sizeof line, in)) {
        char cmd[16];
        long t = 0;
        int used = 0;
        if (sscanf(line, "%15s%n", cmd, &used) < 1) continue;
        const char *rest = line + used;
        if (!strcmp(cmd, "step")) {
            GcbTickInputs ti;
            if (parse_step(rest, &ti) != 0) { fprintf(out, "error bad step\n"); continue; }
            double t0 = now_ms();
            if (gcb_match_advance(&ti) != 0) { fprintf(out, "error step %d after %ld\n", ti.tick, gcb_match_simulated_tick()); continue; }
            if (page_prefix && ti.tick % hash_interval == 0) {   /* NET_GAME_PAGE_LOG=PREFIX: the latest step of each hashed tick */
                char path[1100];
                snprintf(path, sizeof path, "%s.%d.%d", page_prefix, view_seat, ti.tick);
                FILE *f = fopen(path, "wb");
                if (f) { machine_sim_page_hashes(f, ti.tick); fclose(f); }
            }
            if (page_prefix && getenv("NET_GAME_DUMP_TICK") && ti.tick == atoi(getenv("NET_GAME_DUMP_TICK"))) {
                char path[1100];   /* NET_GAME_DUMP_TICK=T: the hashed bytes after the latest step of tick T, to PREFIX.<view seat>.dump */
                snprintf(path, sizeof path, "%s.%d.dump", page_prefix, view_seat);
                machine_sim_dump(path);
            }
            double dt = now_ms() - t0;
            if (ti.tick <= G->highest) { G->resim_ms += dt; G->resimulated++; } else { G->tick_ms += dt; G->ticks++; G->highest = ti.tick; }
            fprintf(out, "ok %d\n", ti.tick);
        } else if (!strcmp(cmd, "restore")) {
            sscanf(rest, "%ld", &t);
            double t0 = now_ms();
            if (gcb_match_rollback_to(t) != 0) { fprintf(out, "error no snapshot before %ld\n", t); continue; }
            G->restore_ms += now_ms() - t0;
            G->restores++;
            fprintf(out, "ok %ld\n", t);
        } else if (!strcmp(cmd, "hash")) {
            uint64_t h;
            sscanf(rest, "%ld", &t);
            if (!gcb_match_state_hash(t, &h)) fprintf(out, "error no hash after %ld\n", t);
            else fprintf(out, "hash %ld %016llx\n", t, (unsigned long long)h);
        } else if (!strcmp(cmd, "reset")) {
            if (gcb_match_reset_to_start() != 0) fprintf(out, "error reset\n");
            else fprintf(out, "ok\n");   /* the fast-forward's steps are re-simulations (stats: resimulated) */
        } else if (!strcmp(cmd, "stats")) {
            fprintf(out, "stats ticks=%ld resimulated=%ld restores=%ld tick_ms=%.3f resim_tick_ms=%.3f restore_ms=%.3f over=%d\n", G->ticks,
                    G->resimulated, G->restores, G->tick_ms / (G->ticks ? G->ticks : 1), G->resim_ms / (G->resimulated ? G->resimulated : 1),
                    G->restore_ms / (G->restores ? G->restores : 1), gcb_match_over());
        } else if (!strcmp(cmd, "pilot")) {   /* "pilot SEAT": a bot player's pad for the seat from this peer's state (A held, the drone pilot's stick) */
            sscanf(rest, "%ld", &t);
            int port = t >= 0 && t < GCB_MATCH_SEATS && config.seat_port[t] ? config.seat_port[t] - 1 : (int)t;
            if (match.mode == ONLINE_MODE_BATTLE) {   /* battle: the battle bot (gcb_battle_pilot: pickups, then aim and fire) */
                fprintf(out, "pilot %lu\n", (unsigned long)gcb_battle_pilot(gcb_player_car_of(port)));
                continue;
            }
            int8_t stick = gcb_autopilot_stick_car(gcb_player_car_of(port), 12);
            fprintf(out, "pilot %lu\n", (unsigned long)(0x8000ul * 65536ul + ((unsigned long)(uint8_t)stick << 8)));
        } else if (!strcmp(cmd, "results")) {   /* "results N over=.. SEAT:KIND:TIME_MS:SCORE ..." */
            OnlineResults r;
            int n = gcb_match_results(&match, &r);
            fprintf(out, "results %d over=%d races=%d", n, gcb_match_over(), r.circuit_races);
            for (int i = 0; i < n; i++) fprintf(out, " %d:%d:%d:%d", r.places[i].seat, r.places[i].kind, r.places[i].time_ms, r.places[i].score);
            fprintf(out, "\n");
        } else if (!strcmp(cmd, "dump")) {   /* "dump FILE": the hashed bytes (machine_sim_dump), for comparing two processes */
            char path[1024];
            if (sscanf(rest, "%1023s", path) != 1 || machine_sim_dump(path) != 0) fprintf(out, "error dump\n");
            else fprintf(out, "ok\n");
        } else if (!strcmp(cmd, "frame")) {   /* "frame FILE": the last frame's memory as the renderer reads it (tools/render rdl_dump, rhle_render) */
            char path[1024];
            if (sscanf(rest, "%1023s", path) != 1 || frame_image_write(path) != 0) fprintf(out, "error frame\n");
            else fprintf(out, "ok\n");
        } else if (!strcmp(cmd, "quit")) {
            fprintf(out, "ok\n");
            break;
        } else {
            fprintf(out, "error unknown command %s\n", cmd);
        }
    }
    fflush(out);
    _exit(0);   /* the suspended game fibers are never unwound */
}
