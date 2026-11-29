/* tools/rollback/rollback_test.c — rollback of the native game, checked against a straight run.
 *
 * One process, the kernel in fiber mode, every allocation in the program heap (tools/rollback/build.sh). The match starts the way every
 * peer starts it (plans/online.md "Match start"): power-on, no Controller Pak, the quick start's menu presses for the venue and the
 * number of players, and the host's seed in the game's generator. From field START on, every seat's pad comes from an input script
 * (input_for: a pseudo-random driver per seat, the same on every run).
 *
 *   reference  START .. START+FIELDS with every input on time: the sim hash after each field;
 *   peer runs  from the snapshot at START again, once per seat that is "remote" for the peer: that seat's inputs arrive DELAY fields late.
 *              The peer predicts them (the last input it has, as online/lib/protocol does), keeps a snapshot of every field in a ring,
 *              and when a late input differs from what it predicted it restores the snapshot before that field and re-simulates up to
 *              now with the drawing and the mixing off (gcb_set_resimulating). Every --force-every fields it also rolls back --force-depth
 *              fields with no input change at all;
 *   check      the hash of every field once all of its inputs are known, against the reference: they must be identical, and so must
 *              the final state.
 *
 *   rollback_test RESOURCES [--venue V] [--car C] [--players 1|2] [--seed S] [--start-after N] [--fields N] [--delay D]
 *                 [--force-every K] [--force-depth N] [--view] [--hash-out FILE] [--cars N --humans H] [--local-seats S,S..]
 *   --cars/--humans  a 16-seat match (lane seats16: gcb_set_seat_match): N cars, H human seats, one local view; every human seat's pad
 *                is scripted (ports 0..H-1)
 *   --local-seats    instead of one remote seat per peer run: for each listed seat, a peer that has every other seat remote and late
 *   --view       the renderer feed and the mixer run as in the app (frames recorded, audio mixed) in the reference and in "now" fields
 *   --hash-out   writes "field hash" per reference field
 *   --diagnose   runs the first field twice from the start snapshot (the second time with the view off when RB_DIAG_RESIM is set) and prints
 *                the bytes that differ (DIFF lines: image addresses for lldb "image lookup -a", zone offsets for PROGRAM_HEAP_TRACE)
 *   RB_RESIM_VIEW=1  re-simulates with the view on (debugging: tells a view pass that writes simulation state from a missed byte)
 * Prints SIZES, COSTS and one ROLLBACK line per peer run; exit 0 when every check holds. */
#include "gcb.h"
#include "native/program_heap.h"
#include "rb_snapshot.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#define MAX_SEATS 16
#define MAX_FIELDS 20000
#define RING 64                                   /* snapshots kept: the deepest rollback is RING - 1 fields */

typedef struct Pad { uint16_t buttons; int8_t x, y; } Pad;

typedef struct Options {
    const char *resources;
    int venue, car, players;
    uint32_t seed;
    int start_after, fields, delay, force_every, force_depth, view;
    const char *hash_out;
    int diagnose;                                 /* --diagnose: one field twice from the start snapshot, the differing bytes on stderr */
    int cars, humans;                             /* --cars / --humans: a 16-seat match (gcb_set_seat_match; one local view, the rest remote) */
    char local_seats[64];                         /* --local-seats S,S..: peers that have every other seat remote */
} Options;

/* the test's own state lives outside the zones and the data sections: a restore never touches it */
typedef struct TestState {
    Options opt;
    long start;                                   /* the first scripted field is start + 1 */
    uint64_t ref_hash[MAX_FIELDS];                /* by field - start */
    uint64_t start_hash;
    MachineSnapshot *start_snap;
    MachineSnapshot *ring[RING];
    uint64_t hash_at[MAX_FIELDS + RING];          /* a peer's hash of each field, the last time it simulated it */
    Pad predicted[MAX_FIELDS][MAX_SEATS];         /* what the peer used for each field */
    double save_ms_total, save_ms_max, restore_ms_total, restore_ms_max, hash_ms_total, tick_ms_total, resim_ms_total;
    long saves, restores, hashes, ticks, resim_fields;
} TestState;
static TestState *T;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static uint32_t mix32(uint32_t x)
{
    x ^= x >> 16; x *= 0x7FEB352Du; x ^= x >> 15; x *= 0x846CA68Bu; x ^= x >> 16;
    return x;
}

/* the scripted driver of a seat: holds gas, brakes now and then, steers in segments of 11..30 fields */
static Pad input_for(int seat, long field)
{
    uint32_t key = T->opt.seed * 0x9E3779B9u ^ (uint32_t)seat * 0x85EBCA6Bu;
    long segment = 0, at = 0;
    for (;;) {   /* segment lengths from the key: walk to the segment of `field` (fields are few, the walk is short) */
        long len = 11 + (long)(mix32(key ^ (uint32_t)segment * 0xC2B2AE35u) % 20u);
        if (at + len > field - T->start) break;
        at += len;
        segment++;
    }
    uint32_t r = mix32(key + (uint32_t)segment * 0x27D4EB2Fu);
    Pad p;
    p.buttons = (r & 7u) == 0 ? 0x4000 : 0x8000;   /* B (brake) one segment in eight, else A (gas) */
    p.x = (int8_t)((int)((r >> 8) % 161u) - 80);
    p.y = 0;
    return p;
}

static int pad_equal(Pad a, Pad b) { return a.buttons == b.buttons && a.x == b.x && a.y == b.y; }

static void set_pads(const Pad *pads)
{
    for (int s = 0; s < T->opt.players; s++) gcb_set_pad(s, pads[s].buttons, pads[s].x, pads[s].y);
}

static void tick(void)
{
    double t0 = now_ms();
    gcb_boot_tick();
    double dt = now_ms() - t0;
    if (gcb_resimulating()) { T->resim_ms_total += dt; T->resim_fields++; }
    else { T->tick_ms_total += dt; T->ticks++; }
}

static void save(MachineSnapshot *s, long field)
{
    double t0 = now_ms();
    machine_snapshot_save(s);
    double dt = now_ms() - t0;
    machine_snapshot_set_field(s, field);
    T->save_ms_total += dt; if (dt > T->save_ms_max) T->save_ms_max = dt;
    T->saves++;
}

static void restore(const MachineSnapshot *s)
{
    double t0 = now_ms();
    machine_snapshot_restore(s);
    double dt = now_ms() - t0;
    T->restore_ms_total += dt; if (dt > T->restore_ms_max) T->restore_ms_max = dt;
    T->restores++;
}

static uint64_t sim_hash(void)
{
    double t0 = now_ms();
    uint64_t h = machine_sim_hash();
    T->hash_ms_total += now_ms() - t0;
    T->hashes++;
    return h;
}

static long current_field(void)
{
    GcbBootInfo info;
    gcb_boot_info(&info);
    return (long)info.field;
}

/* one field of a peer: its pads, the tick, its snapshot in the ring and its hash */
static void peer_field(long f, const Pad *pads)
{
    memcpy(T->predicted[f], pads, sizeof(Pad) * MAX_SEATS);
    set_pads(pads);
    tick();
    save(T->ring[f % RING], f);
    T->hash_at[f] = sim_hash();
}

/* the pads a peer uses for field f when the remote seats' inputs up to `known` have arrived (remote: a bit per seat) */
static void peer_pads(long f, uint32_t remote, long known, Pad *pads)
{
    for (int s = 0; s < T->opt.players; s++) {
        pads[s] = input_for(s, f);
        if (f > known && (remote >> s & 1)) pads[s] = input_for(s, known > T->start ? known : T->start);   /* the newest known input predicts it */
    }
}

/* a remote seat's input of field `known`, now arrived, differs from what the peer used */
static int mispredicted(uint32_t remote, long known)
{
    for (int s = 0; s < T->opt.players; s++)
        if ((remote >> s & 1) && !pad_equal(input_for(s, known), T->predicted[known][s])) return 1;
    return 0;
}

/* re-simulates [from, to) from the ring's snapshot of from - 1, the view off */
static int peer_rewind(long from, long to, uint32_t remote, long known, long *rolled_fields)
{
    if (to - from >= RING - 1) { fprintf(stderr, "rollback_test: a rollback of %ld fields is deeper than the ring\n", to - from); return -1; }
    restore(T->ring[(from - 1) % RING]);
    if (current_field() != from - 1) { fprintf(stderr, "rollback_test: restored to field %ld, wanted %ld\n", current_field(), from - 1); return -1; }
    gcb_set_resimulating(!getenv("RB_RESIM_VIEW"));   /* RB_RESIM_VIEW=1 (debugging): re-simulate with the view on */
    for (long f = from; f < to; f++) {
        Pad pads[MAX_SEATS];
        peer_pads(f, remote, known, pads);
        peer_field(f, pads);
        (*rolled_fields)++;
    }
    gcb_set_resimulating(0);
    return 0;
}

/* a field's state is final once every input of it is known: it must equal the reference's */
static void peer_check(long f, int *bad, long *first_bad)
{
    if (T->hash_at[f] != T->ref_hash[f - T->start]) {
        (*bad)++;
        if (*first_bad < 0) {
            *first_bad = f;
            fprintf(stderr, "rollback_test: field %ld: hash %016llx, the reference %016llx\n", f, (unsigned long long)T->hash_at[f],
                    (unsigned long long)T->ref_hash[f - T->start]);
        }
    }
}

/* The peer whose remote seats are the bits of `remote`: returns the number of fields whose final state differs from the reference (-1: test error). */
static int peer_run(uint32_t remote, long *rollbacks, long *rolled_fields, long *forced)
{
    const Options *o = &T->opt;
    long end = T->start + o->fields;
    restore(T->start_snap);
    if (sim_hash() != T->start_hash) { fprintf(stderr, "rollback_test: the restored start differs from the saved one\n"); return -1; }
    save(T->ring[T->start % RING], T->start);
    int bad = 0;
    long first_bad = -1;
    *rollbacks = *rolled_fields = *forced = 0;
    for (long now = T->start + 1; now <= end + o->delay; now++) {
        long known = now - o->delay;                /* the remote input of field `known` arrives at `now` */
        long sim_to = now <= end ? now : end + 1;   /* the fields simulated so far: [start, sim_to) */
        long rewind_to = -1;
        if (known > T->start && known < sim_to && mispredicted(remote, known)) rewind_to = known;
        if (rewind_to < 0 && now <= end && o->force_every > 0 && (now - T->start) % o->force_every == 0 && now - o->force_depth > T->start) {
            rewind_to = now - o->force_depth;       /* a forced rollback: the same inputs, the state must come out the same */
            (*forced)++;
        }
        if (rewind_to >= 0) {
            if (peer_rewind(rewind_to, sim_to, remote, known, rolled_fields) != 0) return -1;
            (*rollbacks)++;
        }
        if (known > T->start && known < sim_to) peer_check(known, &bad, &first_bad);
        if (now <= end) {
            Pad pads[MAX_SEATS];
            peer_pads(now, remote, known, pads);
            peer_field(now, pads);
            if (known >= now) peer_check(now, &bad, &first_bad);   /* no delay */
        }
    }
    if (bad) fprintf(stderr, "rollback_test: remote seats %04x: %d fields differ from the reference, the first at field %ld\n", remote, bad, first_bad);
    return bad;
}

static int parse(int argc, char **argv, Options *o)
{
    memset(o, 0, sizeof *o);
    o->venue = 0; o->car = 2; o->players = 1; o->seed = 2049; o->start_after = 60; o->fields = 600; o->delay = 6;
    if (argc < 2) return -1;
    o->resources = argv[1];
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--view")) { o->view = 1; continue; }
        if (!strcmp(a, "--diagnose")) { o->diagnose = 1; continue; }
        if (!v) return -1;
        if (!strcmp(a, "--venue")) o->venue = atoi(v);
        else if (!strcmp(a, "--car")) o->car = atoi(v);
        else if (!strcmp(a, "--players")) o->players = atoi(v);
        else if (!strcmp(a, "--seed")) o->seed = (uint32_t)strtoul(v, NULL, 0);
        else if (!strcmp(a, "--start-after")) o->start_after = atoi(v);
        else if (!strcmp(a, "--fields")) o->fields = atoi(v);
        else if (!strcmp(a, "--delay")) o->delay = atoi(v);
        else if (!strcmp(a, "--force-every")) o->force_every = atoi(v);
        else if (!strcmp(a, "--force-depth")) o->force_depth = atoi(v);
        else if (!strcmp(a, "--hash-out")) o->hash_out = v;
        else if (!strcmp(a, "--cars")) o->cars = atoi(v);
        else if (!strcmp(a, "--humans")) o->humans = atoi(v);
        else if (!strcmp(a, "--local-seats")) snprintf(o->local_seats, sizeof o->local_seats, "%s", v);
        else return -1;
        i++;
    }
    if (o->venue >= 6 && o->venue <= 13) o->players = 2;   /* battle is always two players (the quick start's battle path) */
    if (o->humans > 0) o->players = o->humans;              /* a seat match: every human seat has a pad (ports 0..15) */
    if (o->players < 1 || o->players > MAX_SEATS || o->fields < 1 || o->fields >= MAX_FIELDS - 1 || o->delay < 0 || o->delay >= RING - 1) return -1;
    if (o->force_depth >= RING - 1) return -1;
    return 0;
}

int main(int argc, char **argv)
{
    T = mmap(NULL, sizeof *T, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (T == MAP_FAILED) return 2;
    if (parse(argc, argv, &T->opt) != 0) {
        fprintf(stderr, "usage: rollback_test RESOURCES [--venue V] [--car C] [--players 1|2] [--seed S] [--start-after N] [--fields N] [--delay D] "
                        "[--force-every K] [--force-depth N] [--view] [--hash-out FILE]\n");
        return 2;
    }
    const Options *o = &T->opt;
    setenv("RUSH_PAK", "none", 1);
    gcb_set_view_scope(program_heap_view_enter, program_heap_view_leave);
    if (o->view) {
        program_heap_view_enter();
        gcb_audio_init(48000.0, 0);
        program_heap_view_leave();
    }
    if (gcb_resources_init(o->resources) < 0) { fprintf(stderr, "rollback_test: no resources in %s\n", o->resources); return 2; }
    gcb_pak_setup(NULL);
    if (o->cars > 0) gcb_set_seat_match(o->cars, o->humans, 1);   /* one view on this machine; the other humans are remote cars */
    gcb_boot_quickstart_players(o->venue, o->car, o->humans > 0 ? 1 : o->players);
    gcb_set_match_seed(o->seed);
    if (gcb_boot_start(o->resources) != 0) { fprintf(stderr, "rollback_test: boot failed\n"); return 1; }

    /* the canonical start: the quick start's presses, then start_after fields of neutral pads */
    while (gcb_boot_quickstart_end_field() < 0 || current_field() < gcb_boot_quickstart_end_field() + o->start_after) {
        gcb_boot_tick();
        if (current_field() > 4000) { fprintf(stderr, "rollback_test: the quick start never ended\n"); return 1; }
    }
    T->start = current_field();
    float audio_sink[2 * 4096];
    machine_snapshot_setup();
    T->start_snap = machine_snapshot_new();
    for (int i = 0; i < RING; i++) T->ring[i] = machine_snapshot_new();
    save(T->start_snap, T->start);
    T->start_hash = sim_hash();
    MachineSimSizes sz;
    machine_sim_sizes(&sz);
    unsigned start_state = gcb_game_state();

    if (o->diagnose) {   /* the same field twice from the same snapshot: every differing byte is state the snapshot misses */
        MachineSnapshot *first = machine_snapshot_new(), *second = machine_snapshot_new();
        for (int k = 1; k <= 2; k++) {
            if (k == 2) restore(T->start_snap);   /* the first run goes on from the live state, as the reference does */
            gcb_set_resimulating(k == 2 && getenv("RB_DIAG_RESIM") != NULL);   /* the second pass with the view off */
            Pad pads[MAX_SEATS];
            for (int s = 0; s < o->players; s++) pads[s] = input_for(s, T->start + 1);
            set_pads(pads);
            tick();
            save(k == 1 ? first : second, T->start + 1);
            fprintf(stderr, "DIAGNOSE pass %d hash %016llx\n", k, (unsigned long long)sim_hash());
            for (int extra = 1; k == 1 && extra < o->fields; extra++) {   /* the first run goes on, as the reference does */
                for (int s = 0; s < o->players; s++) pads[s] = input_for(s, T->start + 1 + extra);
                set_pads(pads);
                tick();
            }
        }
        size_t d = machine_snapshot_diff(first, second, 40);
        printf("DIAGNOSE one field twice from the start snapshot: %zu bytes differ\n", d);
        return d ? 1 : 0;
    }
    /* the reference: every input on time */
    T->ref_hash[0] = T->start_hash;
    FILE *hout = o->hash_out ? fopen(o->hash_out, "w") : NULL;
    for (long i = 1; i <= o->fields; i++) {
        Pad pads[MAX_SEATS];
        for (int s = 0; s < o->players; s++) pads[s] = input_for(s, T->start + i);
        set_pads(pads);
        tick();
        T->ref_hash[i] = sim_hash();
        if (hout) fprintf(hout, "%ld %016llx\n", T->start + i, (unsigned long long)T->ref_hash[i]);
        if (o->view) gcb_audio_render(audio_sink, 800);   /* the speakers' pull, as the app's audio thread */
    }
    if (hout) fclose(hout);
    GcbViewCounts vc;
    gcb_view_counts(&vc);
    int humans = 0, cars = gcb_num_cars();
    for (int i = 0; i < cars; i++) { GcbCar c; gcb_car(i, &c); humans += c.kind == 2; }
    printf("REFERENCE fields=%d end_field=%ld state=%08x cars=%d human_cars=%d frames_recorded=%ld audio_mixed=%ld\n", o->fields, current_field(),
           gcb_game_state(), cars, humans, vc.frames_recorded, vc.audio_mixed);
    long ticks_ref = T->ticks; double tick_ms_ref = T->tick_ms_total;

    int failures = 0;
    /* the peer runs: each seat remote alone, or (--local-seats) for each listed seat a peer that has every other seat remote */
    uint32_t runs[MAX_SEATS];
    int nruns = 0;
    if (o->local_seats[0]) {
        uint32_t all = o->players >= 32 ? 0xFFFFFFFFu : (1u << o->players) - 1;
        for (const char *c = o->local_seats; *c && nruns < MAX_SEATS;) {
            int seat = atoi(c);
            if (seat >= 0 && seat < o->players) runs[nruns++] = all & ~(1u << seat);
            while (*c && *c != ',') c++;
            if (*c == ',') c++;
        }
    } else {
        for (int seat = 0; seat < o->players; seat++) runs[nruns++] = 1u << seat;
    }
    for (int run = 0; run < nruns; run++) {
        uint32_t remote = runs[run];
        long rollbacks, rolled, forced;
        GcbViewCounts before;
        gcb_view_counts(&before);
        int bad = peer_run(remote, &rollbacks, &rolled, &forced);
        GcbViewCounts after;
        gcb_view_counts(&after);
        printf("ROLLBACK remote_seats=%04x delay=%d rollbacks=%ld forced=%ld resimulated_fields=%ld | view: frames_recorded=%ld frames_skipped=%ld "
               "audio_mixed=%ld audio_skipped=%ld | mismatches=%d %s\n", remote, o->delay, rollbacks, forced, rolled,
               after.frames_recorded - before.frames_recorded, after.frames_skipped - before.frames_skipped,
               after.audio_mixed - before.audio_mixed, after.audio_skipped - before.audio_skipped, bad, bad == 0 ? "ok" : "FAIL");
        if (bad != 0) failures++;
    }
    printf("COSTS snapshot_save_ms avg=%.3f max=%.3f restore_ms avg=%.3f max=%.3f sim_hash_ms avg=%.3f field_ms=%.3f resim_field_ms=%.3f "
           "(saves=%ld restores=%ld)\n",
           T->save_ms_total / (T->saves ? T->saves : 1), T->save_ms_max, T->restore_ms_total / (T->restores ? T->restores : 1), T->restore_ms_max,
           T->hash_ms_total / (T->hashes ? T->hashes : 1), tick_ms_ref / (ticks_ref ? ticks_ref : 1),
           T->resim_ms_total / (T->resim_fields ? T->resim_fields : 1), T->saves, T->restores);
    printf("SIZES start_field=%ld state=%08x snapshot=%zu statics=%zu zone=%zu stacks_used=%zu | left out: view_statics=%zu stacks_dead=%zu view_zone=%zu\n",
           T->start, start_state, machine_snapshot_bytes(T->start_snap), sz.statics, sz.zone, sz.stacks_used, sz.view_statics, sz.stacks_dead,
           sz.view_zone);
    printf("RESULT %s\n", failures ? "FAIL" : "ok");
    return failures ? 1 : 0;
}
