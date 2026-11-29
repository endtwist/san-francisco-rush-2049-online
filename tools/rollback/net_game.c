/* tools/rollback/net_game.c — one peer's game for the protocol tests (online/test/native-rollback.test.ts): the native game, driven
 * tick by tick over two FIFOs by a NetSession in Node, with the calls the web host makes on the Wasm module.
 *
 *   net_game RESOURCES IN_FIFO OUT_FIFO [--venue V] [--car C] [--players N] [--seed S] [--start-after N] [--hash-interval K]
 *
 * The match starts the canonical way (power-on, no Controller Pak, the quick start for the venue and the players, the host's seed);
 * tick 0 of the protocol is the first field after it. Everything goes through the bridge's match calls (gcb.h "the online match"),
 * with a ring of machine snapshots (rb_snapshot.h) as its snapshots. Once started it writes "ready start_field=N"; then commands, one line
 * each, every one answered with one line:
 *   step T C N I0 .. I(N-1) [M TYPE0 SEAT0 ..]   gcb_match_advance: tick T, canonical C, N seats' packed inputs, M timeline events -> "ok T"
 *   restore T            gcb_match_rollback_to(T): the state before tick T -> "ok T"
 *   hash T               gcb_match_state_hash(T) -> "hash T HEX"
 *   reset                gcb_match_reset_to_start -> "ok"
 *   stats                -> "stats ticks=.. resimulated=.. restores=.. tick_ms=.. resim_tick_ms=.. restore_ms=.. over=.."
 *   quit
 * A step of a tick that was simulated before (after a restore) is a re-simulation: the view is off. The hash is
 * the raw sim memory hash (rb_snapshot.h): the process runs without ASLR and the program heap at fixed addresses, so two processes of
 * the same binary hash the same state alike, as two Wasm instances do. */
#include "gcb.h"
#include "native/program_heap.h"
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
        fprintf(stderr, "usage: net_game RESOURCES IN_FIFO OUT_FIFO [--venue V] [--car C] [--players N] [--seed S] [--start-after N] [--hash-interval K]\n");
        return 2;
    }
    reexec_without_aslr(argv);
    G = mmap(NULL, sizeof *G, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (G == MAP_FAILED) return 2;
    GcbMatchConfig config = { .venue = 0, .car = 2, .players = 2, .seed = 2049, .start_after = 60, .hash_interval = 30 };
    for (int i = 4; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--venue")) config.venue = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--car")) config.car = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--players")) config.players = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--seed")) config.seed = (uint32_t)strtoul(argv[i + 1], NULL, 0);
        else if (!strcmp(argv[i], "--start-after")) config.start_after = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--hash-interval")) config.hash_interval = atoi(argv[i + 1]);
        else { fprintf(stderr, "net_game: unknown option %s\n", argv[i]); return 2; }
    }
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
            else { G->highest = -1; fprintf(out, "ok\n"); }
        } else if (!strcmp(cmd, "stats")) {
            fprintf(out, "stats ticks=%ld resimulated=%ld restores=%ld tick_ms=%.3f resim_tick_ms=%.3f restore_ms=%.3f over=%d\n", G->ticks,
                    G->resimulated, G->restores, G->tick_ms / (G->ticks ? G->ticks : 1), G->resim_ms / (G->resimulated ? G->resimulated : 1),
                    G->restore_ms / (G->restores ? G->restores : 1), gcb_match_over());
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
