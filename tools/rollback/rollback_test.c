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
 *   --unlock-all the apps' "Unlock all" option (gcb_set_unlock_all_option: every venue and car open): the quick
 *                start then takes no CHEATS step
 *   --view-seat  the seat this machine watches (gcb_set_view_seat): two runs on different seats must hash alike (run them without ASLR)
 *   --view-detail  the high-quality view detail (gcb_set_view_detail: longer LOD switch and draw distances in the view passes): with --view,
 *                a run with it must hash as a run without it
 *   --view-margin  the high-quality look's wider clip (gcb_hle_set_view_margin(1.15): the interpreter's x / y clip for the FOV kick):
 *                with --view, a run with it must hash as a run without it
 *   --host-view-jitter  the peer runs set the host's view settings before every field they simulate, re-simulations included, each
 *                field differently (gcb_hle_set_aspect 4:3 / 16:9 / 21:9, gcb_hle_set_view_margin 1 / 1.15 and, in a seat match (--cars),
 *                gcb_set_view_detail 0 / 1), as a peer's window and high-quality look set them whenever it draws; the reference sets none:
 *                the hashes must still agree
 *   --view-state-out DIR / --view-state-in DIR   the view state before every reference field, written / put in from another run
 *                (view_state_swap: the simulation never reads it)
 * Every run first checks the region lists' contract: gcb_view_regions(NULL, 0) and the others return the count a full call writes ("REGIONS").
 *   --scramble-handles random|unvoiced   the sound handles the sim keeps set to random words, or voice_play_3d's to -1, before every
 *                reference field (sound_handles_scramble)
 *   --dump-dir   with --dump-from F: the hashed bytes after reference fields F .. F+3 to DIR/FIELD.bin (rb_snapshot.h machine_sim_dump; two
 *                runs' dumps compared)
 *   --diagnose   runs the first field twice from the start snapshot (the second time with the view off when RB_DIAG_RESIM is set) and prints
 *                the bytes that differ (DIFF lines: image addresses for lldb "image lookup -a", zone offsets for PROGRAM_HEAP_TRACE)
 *   --sound-rate R  the peer runs' match clock at rate R for the sound (gcb_match_set_sound_rate: the sound side runs ahead of the fields);
 *                its hashes must still equal the reference's, and with --view a SOUND line gives the mixer's frames per new field (800 / R)
 *   --ref-sound-rate R  the same for the reference; --audio-out FILE (with --view) writes the reference's sound, float stereo at 48 kHz
 *   --autopilot every seat's pad from the game's autopilot (full gas, gcb_autopilot_stick_car from the reference's state, recorded and
 *               replayed by the peer runs): unlike the scripted driver, the cars finish the race, so the finish runs in the check
 *   --sfx-off   the game's sound effects off from the reference's start: the sounds that follow the simulation stop moving, so the music alone
 *                tells the sound's pitch and tempo (a measurement: the hashes are not the game's)
 *   RB_BUILD_AT_SUBMIT=1  with --view: every frame built when the game closes its display list, as the web's simulation worker does
 *                (=0: built at the gfx task's start, as it did before)
 *   RB_OVERRUN_LOG=1  every array overrun the game made (OVERRUN lines: the array's address, the source line, the largest index); its hook
 *                is a static the sim hash covers, so compare --hash-out files only between runs with the same setting
 *   RB_RESIM_VIEW=1  re-simulates with the view on (debugging: tells a view pass that writes simulation state from a missed byte)
 * Prints SIZES, COSTS and one ROLLBACK line per peer run; exit 0 when every check holds. */
#include "gcb.h"
#include "native/program_heap.h"
#include "rb_snapshot.h"
#include "rb_state.h"
extern struct sfx_enable_t { signed char enabled; } sfx_enable;   /* game/native/types.h (--sfx-off; the header's `clock` meets <time.h>'s) */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <spawn.h>
#include <sys/mman.h>
#include <time.h>

#define MAX_SEATS 16
#define POSIX_SPAWN_DISABLE_ASLR 0x0100           /* Darwin's private posix_spawn flag (net_game.c) */

extern char **environ;

/* the same process again without address randomisation (net_game.c): two runs' hashes and dumps are then comparable */
static void reexec_without_aslr(char **argv)
{
    if (getenv("NET_GAME_NO_ASLR")) return;
    setenv("NET_GAME_NO_ASLR", "1", 1);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_DISABLE_ASLR | POSIX_SPAWN_SETEXEC);
    posix_spawn(NULL, argv[0], NULL, &at, argv, environ);
    fprintf(stderr, "rollback_test: cannot re-exec without ASLR\n");
    exit(2);
}
#define MAX_FIELDS 20000
#define RING 64                                   /* snapshots kept: the deepest rollback is RING - 1 fields */
#define MAX_EVENTS 64

typedef struct Pad { uint16_t buttons; int8_t x, y; } Pad;

typedef struct Options {
    const char *resources;
    int venue, car, players;
    uint32_t seed;
    int start_after, fields, delay, force_every, force_depth, view;
    const char *hash_out;
    const char *state_out;                        /* --state-out FILE: the race state by name (rb_state.c) at tick -1 and every 60 reference ticks */
    int diagnose;                                 /* --diagnose: one field twice from the start snapshot, the differing bytes on stderr */
    int cars, humans;                             /* --cars / --humans: a 16-seat match (gcb_set_seat_match; one local view, the rest remote) */
    char local_seats[64];                         /* --local-seats S,S..: peers that have every other seat remote */
    int nevents;                                  /* --events TICK:KIND:SEAT,..: the host's timeline events (kind takeover|park|return) */
    GcbTimelineEvent event[MAX_EVENTS];
    long event_tick[MAX_EVENTS];
    int force_around_events;                      /* --force-around-events D: a rollback from D ticks after each event to D ticks before it */
    int view_seat;                                /* --view-seat S: the seat this machine watches (gcb_set_view_seat) */
    int view_detail;                              /* --view-detail: gcb_set_view_detail(1) */
    int view_margin;                              /* --view-margin: gcb_hle_set_view_margin(1.15) */
    int host_view_jitter;                         /* --host-view-jitter: the peer runs change the host view settings at every field */
    const char *dump_dir;                         /* --dump-dir DIR --dump-from F: the hashed bytes after reference fields F .. F+3, DIR/FIELD.bin */
    long dump_from;
    const char *view_state_out;                   /* --view-state-out DIR: the view state (gcb_view_state_regions) before every reference field */
    const char *view_state_in;                    /* --view-state-in DIR: that state, from another run, put in before every reference field */
    int circuit_race;                             /* --circuit-race R: a circuit series' race (the direct start) */
    int venue_given;                              /* --venue was given (else --mode picks its first venue) */
    int scramble_handles;                         /* --scramble-handles random | unvoiced (sound_handles_scramble) */
    int unlock_all;                               /* --unlock-all: the apps' "Unlock all" option (gcb_set_unlock_all_option), on by default in the online version's apps */
    int trace_seat;                               /* --trace-seat S: the seat's car every 60 reference fields (TRACE lines) */
    int direct;                                   /* --direct: the direct start (game/race/match_start.h) instead of the menu presses */
    int mode;                                     /* --mode race|circuit|battle|stunt|obstacle (default: from the venue) */
    int circuit, laps, battle_win, points, minutes, mirror, backward;
    double sound_rate;                            /* --sound-rate R: the peer runs' match clock rate for the sound (gcb_match_set_sound_rate) */
    double ref_sound_rate;                        /* --ref-sound-rate R: the reference's (two references' --hash-out and --dump-dir compared) */
    const char *audio_out;                        /* --audio-out FILE: with --view, the reference's sound (float stereo 48 kHz, raw) */
    int sfx_off;                                  /* --sfx-off: the game's sound effects off from the reference's start (the music alone moves) */
    int autopilot;                                /* --autopilot: every seat on the game's autopilot (gas, the drone pilot's stick), so the race finishes */
} Options;

/* the test's own state lives outside the zones and the data sections: a restore never touches it */
typedef struct TestState {
    Options opt;
    long start;                                   /* the field of tick -1 (gcb_match_start_field); tick t is field start + 1 + t */
    uint64_t ref_hash[MAX_FIELDS];                /* by field - start */
    uint64_t start_hash;
    GcbSnapshotOps ring;                          /* rb_snapshot.c's ring under the match (gcb_match_begin) */
    uint64_t hash_at[MAX_FIELDS + RING];          /* a peer's hash of each field, the last time it simulated it */
    Pad predicted[MAX_FIELDS][MAX_SEATS];         /* what the peer used for each field */
    int event_known[MAX_EVENTS];                  /* a peer run: the event has reached the peer */
    double save_ms_total, save_ms_max, restore_ms_total, restore_ms_max, hash_ms_total, tick_ms_total, resim_ms_total;
    long saves, restores, hashes, ticks, resim_fields;
    long ticks_highest;                           /* the highest tick a peer run simulated (a step at or below it is a re-simulation) */
    GcbRegion view_state_regions[4096];   /* view_state_swap's list: here, outside the statics the hash covers */
    uint64_t scramble_state;              /* sound_handles_scramble's generator */
    long sound_frames, sound_fields;      /* --view: the mixer's frames a peer run made in its new fields, and those fields */
    Pad auto_pad[MAX_FIELDS + 1][MAX_SEATS];   /* --autopilot: each seat's pad of each field (by field - start), as the reference's state gave it */
    long first_finish;                    /* the reference's first field after which a car had finished (-1: none) */
    struct { uint32_t origin, max_index; unsigned line; long count, first_field; } overruns[256];   /* RB_OVERRUN_LOG=1: each array overrun */
    int noverruns;
} TestState;
static TestState *T;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

/* RB_OVERRUN_LOG=1: every array access past its end the game makes (native/overrun.h overrun_note_hook: the original's overruns, which the
 * overrun views carry out on the original's memory layout), by array and source line, printed at the end (OVERRUN lines): an overrun only
 * a race of more than four humans makes is a table of the 16 seats left at the original's size */
extern void (*overrun_note_hook)(const void *first, uint32_t array_origin, uint32_t index, unsigned line);
static long current_field(void);
static void overrun_note(const void *first, uint32_t origin, uint32_t index, unsigned line)
{
    (void)first;
    for (int i = 0; i < T->noverruns; i++)
        if (T->overruns[i].origin == origin && T->overruns[i].line == line) {
            T->overruns[i].count++;
            if (index > T->overruns[i].max_index) T->overruns[i].max_index = index;
            return;
        }
    if (T->noverruns < 256) {
        T->overruns[T->noverruns].origin = origin; T->overruns[T->noverruns].line = line; T->overruns[T->noverruns].max_index = index;
        T->overruns[T->noverruns].count = 1; T->overruns[T->noverruns].first_field = current_field();
        T->noverruns++;
    }
}

static uint32_t mix32(uint32_t x)
{
    x ^= x >> 16; x *= 0x7FEB352Du; x ^= x >> 15; x *= 0x846CA68Bu; x ^= x >> 16;
    return x;
}

/* the scripted driver of a seat: holds gas, brakes now and then, steers in segments of 11..30 fields */
static Pad input_for(int seat, long field)
{
    if (T->opt.autopilot) {
        long i = field - T->start;
        return T->auto_pad[i < 0 ? 0 : i > T->opt.fields ? T->opt.fields : i][seat];
    }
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

static long tick_of(long field) { return field - T->start - 1; }

/* the snapshot callbacks: rb_snapshot.c's ring, timed */
static void timed_save(void *user, long tick)
{
    double t0 = now_ms();
    T->ring.save(user, tick);
    double dt = now_ms() - t0;
    T->save_ms_total += dt; if (dt > T->save_ms_max) T->save_ms_max = dt;
    T->saves++;
}

static int timed_restore(void *user, long tick)
{
    double t0 = now_ms();
    int rc = T->ring.restore(user, tick);
    double dt = now_ms() - t0;
    T->restore_ms_total += dt; if (dt > T->restore_ms_max) T->restore_ms_max = dt;
    T->restores++;
    return rc;
}

static uint64_t sim_hash(void)
{
    double t0 = now_ms();
    uint64_t h = machine_sim_hash();
    T->hash_ms_total += now_ms() - t0;
    T->hashes++;
    return h;
}

static uint64_t ops_hash(void *user) { (void)user; return sim_hash(); }

static long current_field(void)
{
    GcbBootInfo info;
    gcb_boot_info(&info);
    return (long)info.field;
}

/* one field: the seats' pads and the timeline events of its tick (the events a peer has heard of: all of them in the reference) through
 * gcb_match_advance */
static int match_field(long f, const Pad *pads, int all_events)
{
    GcbTickInputs ti;
    memset(&ti, 0, sizeof ti);
    ti.tick = (int32_t)tick_of(f);
    ti.canonical = 1;
    ti.seat_count = T->opt.players;
    for (int s = 0; s < T->opt.players; s++)
        ti.inputs[s] = (uint32_t)pads[s].buttons << 16 | (uint32_t)(uint8_t)pads[s].x << 8 | (uint8_t)pads[s].y;
    for (int e = 0; e < T->opt.nevents && ti.nevents < GCB_MATCH_SEATS; e++)
        if (T->opt.event_tick[e] == ti.tick && (all_events || T->event_known[e])) ti.events[ti.nevents++] = T->opt.event[e];
    int rc = gcb_match_advance(&ti);
    if (rc == 0 && current_field() != f) { fprintf(stderr, "rollback_test: tick %d ran at field %ld, wanted %ld\n", ti.tick, current_field(), f); rc = -1; }
    return rc;
}

/* --host-view-jitter: the host's view settings before a peer's field, different from field to field and from one simulation of a field to
 * the next (the count of fields this run simulated), as a peer's drawing sets them at its own times */
static void host_view_jitter(long f)
{
    static const float aspects[] = { 4.0f / 3.0f, 16.0f / 9.0f, 21.0f / 9.0f };
    uint32_t h = mix32((uint32_t)f * 2654435761u ^ (uint32_t)(T->ticks + T->resim_fields) * 40503u);
    gcb_hle_set_aspect(aspects[h % 3]);
    gcb_hle_set_view_margin(h >> 8 & 1 ? 1.15f : 1.0f);
    /* the view detail only in a seat match, as every online match is: outside one it also picks the frame's display-list block
     * (frontend/gfx_frame_begin.c frame_needs_wide_block), which the task record keeps */
    if (T->opt.cars > 0) gcb_set_view_detail((int)(h >> 9 & 1));
}

/* one field of a peer: its pads, the tick (its snapshot goes into the ring) and its hash */
static int peer_field(long f, const Pad *pads)
{
    memcpy(T->predicted[f], pads, sizeof(Pad) * MAX_SEATS);
    if (T->opt.host_view_jitter) host_view_jitter(f);
    double t0 = now_ms();
    int resim = tick_of(f) <= T->ticks_highest;
    if (match_field(f, pads, 0) != 0) return -1;
    double dt = now_ms() - t0;
    if (resim) { T->resim_ms_total += dt; T->resim_fields++; } else { T->tick_ms_total += dt; T->ticks++; T->ticks_highest = tick_of(f); }
    T->hash_at[f] = sim_hash();
    return 0;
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

/* the host's events of field `known` reach the peer now (they travel with the remote inputs): 1 when there was one, which the peer's
 * simulation of that field lacked */
static int events_arrive(long known)
{
    int any = 0;
    for (int e = 0; e < T->opt.nevents; e++)
        if (!T->event_known[e] && T->opt.event_tick[e] == tick_of(known)) { T->event_known[e] = 1; any = 1; }
    return any;
}

/* re-simulates [from, to) from the state after field from - 1, the view off (gcb_match: a tick at or below the highest one is a
 * re-simulation) */
static int peer_rewind(long from, long to, uint32_t remote, long known, long *rolled_fields)
{
    if (to - from >= RING - 1) { fprintf(stderr, "rollback_test: a rollback of %ld fields is deeper than the ring\n", to - from); return -1; }
    if (gcb_match_rollback_to(tick_of(from)) != 0) { fprintf(stderr, "rollback_test: no snapshot before field %ld\n", from); return -1; }
    if (current_field() != from - 1) { fprintf(stderr, "rollback_test: restored to field %ld, wanted %ld\n", current_field(), from - 1); return -1; }
    for (long f = from; f < to; f++) {
        Pad pads[MAX_SEATS];
        peer_pads(f, remote, known, pads);
        if (peer_field(f, pads) != 0) return -1;
        (*rolled_fields)++;
    }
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

/* a forced rollback at `now`: every --force-every fields --force-depth deep, and --force-around-events D fields after each event back to D before
 * it; returns the field to re-simulate from, or -1 */
static long forced_rewind(long now)
{
    const Options *o = &T->opt;
    if (o->force_every > 0 && (now - T->start) % o->force_every == 0 && now - o->force_depth > T->start) return now - o->force_depth;
    for (int e = 0; o->force_around_events > 0 && e < o->nevents; e++) {
        long ef = T->start + 1 + o->event_tick[e];
        if (now == ef + o->force_around_events && ef - o->force_around_events > T->start) return ef - o->force_around_events;
    }
    return -1;
}

/* The peer whose remote seats are the bits of `remote`: returns the number of fields whose final state differs from the reference (-1: test error).
 * The host's timeline events reach the peer `delay` fields late, as the remote inputs do. */
static int peer_run(uint32_t remote, long *rollbacks, long *rolled_fields, long *forced)
{
    const Options *o = &T->opt;
    long end = T->start + o->fields;
    if (gcb_match_reset_to_start() != 0) { fprintf(stderr, "rollback_test: no start snapshot\n"); return -1; }
    if (sim_hash() != T->start_hash) { fprintf(stderr, "rollback_test: the restored start differs from the saved one\n"); return -1; }
    if (o->sound_rate > 0) gcb_match_forget_shown();   /* --sound-rate: the peer's fields are new ones (drawn, mixed, their lead taken), its rollbacks re-simulations */
    memset(T->event_known, 0, sizeof T->event_known);
    T->ticks_highest = -1;
    int bad = 0;
    long first_bad = -1;
    *rollbacks = *rolled_fields = *forced = 0;
    for (long now = T->start + 1; now <= end + o->delay; now++) {
        long known = now - o->delay;                /* the remote input of field `known` arrives at `now` */
        long sim_to = now <= end ? now : end + 1;   /* the fields simulated so far: [start + 1, sim_to) */
        long rewind_to = -1;
        int late_event = known > T->start && known <= end && events_arrive(known);
        if (known > T->start && known < sim_to && (mispredicted(remote, known) || late_event)) rewind_to = known;
        if (rewind_to < 0 && now <= end) {
            rewind_to = forced_rewind(now);   /* a forced rollback: the same inputs, the state must come out the same */
            if (rewind_to >= 0) (*forced)++;
        }
        if (rewind_to >= 0) {
            if (peer_rewind(rewind_to, sim_to, remote, known, rolled_fields) != 0) return -1;
            (*rollbacks)++;
        }
        if (known > T->start && known < sim_to) peer_check(known, &bad, &first_bad);
        if (now <= end) {
            Pad pads[MAX_SEATS];
            peer_pads(now, remote, known, pads);
            if (peer_field(now, pads) != 0) return -1;
            if (o->view) {   /* the speakers take everything the field made: the sound of a new field (a re-simulated one makes none) */
                float buf[2 * 4096];
                int n = gcb_audio_buffered();
                gcb_audio_render(buf, n < 4096 ? n : 4096);
                T->sound_frames += n;
                T->sound_fields++;
            }
            if (known >= now) peer_check(now, &bad, &first_bad);   /* no delay */
        }
    }
    if (bad) fprintf(stderr, "rollback_test: remote seats %04x: %d fields differ from the reference, the first at field %ld\n", remote, bad, first_bad);
    return bad;
}

/* a TRACE line: the car of seat `trace_seat` (its port's player car) after reference field start + i */
static void trace_seat(long i)
{
    int car = gcb_player_car_of(T->opt.trace_seat);
    GcbCar c;
    if (car < 0) return;
    gcb_car(car, &c);
    printf("TRACE tick=%ld seat=%d car=%d kind=%d lap=%d next_cp=%d place=%d dist=%.1f speed=%.1f pos=%.0f,%.0f,%.0f\n", i - 1, T->opt.trace_seat,
           car, c.kind, c.lap, c.nextCp, c.place, c.raceDist, c.speed, c.pos[0], c.pos[1], c.pos[2]);
}

static int parse_events(const char *v, Options *o)
{
    for (const char *c = v; *c && o->nevents < MAX_EVENTS;) {
        long tick; char kind[16]; int seat;
        if (sscanf(c, "%ld:%15[a-z]:%d", &tick, kind, &seat) != 3) return -1;
        int type = !strcmp(kind, "takeover") ? GCB_EV_AI_TAKEOVER : !strcmp(kind, "park") ? GCB_EV_PARK : !strcmp(kind, "return") ? GCB_EV_HUMAN_RETURN : 0;
        if (!type || tick < 0) return -1;
        o->event_tick[o->nevents] = tick;
        o->event[o->nevents].type = type;
        o->event[o->nevents].seat = seat;
        o->nevents++;
        while (*c && *c != ',') c++;
        if (*c == ',') c++;
    }
    return 0;
}

static int parse(int argc, char **argv, Options *o)
{
    memset(o, 0, sizeof *o);
    o->venue = 0; o->car = 2; o->players = 1; o->seed = 2049; o->start_after = 60; o->fields = 600; o->delay = 6; o->trace_seat = -1; o->mode = -1; o->view_seat = -1;
    if (argc < 2) return -1;
    o->resources = argv[1];
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--view")) { o->view = 1; continue; }
        if (!strcmp(a, "--view-detail")) { o->view_detail = 1; continue; }
        if (!strcmp(a, "--view-margin")) { o->view_margin = 1; continue; }
        if (!strcmp(a, "--host-view-jitter")) { o->host_view_jitter = 1; continue; }
        if (!strcmp(a, "--diagnose")) { o->diagnose = 1; continue; }
        if (!strcmp(a, "--direct")) { o->direct = 1; continue; }
        if (!strcmp(a, "--unlock-all")) { o->unlock_all = 1; continue; }
        if (!strcmp(a, "--sfx-off")) { o->sfx_off = 1; continue; }
        if (!strcmp(a, "--autopilot")) { o->autopilot = 1; continue; }
        if (!v) return -1;
        if (!strcmp(a, "--venue")) { o->venue = atoi(v); o->venue_given = 1; }
        else if (!strcmp(a, "--car")) o->car = atoi(v);
        else if (!strcmp(a, "--players")) o->players = atoi(v);
        else if (!strcmp(a, "--seed")) o->seed = (uint32_t)strtoul(v, NULL, 0);
        else if (!strcmp(a, "--start-after")) o->start_after = atoi(v);
        else if (!strcmp(a, "--fields")) o->fields = atoi(v);
        else if (!strcmp(a, "--delay")) o->delay = atoi(v);
        else if (!strcmp(a, "--force-every")) o->force_every = atoi(v);
        else if (!strcmp(a, "--force-depth")) o->force_depth = atoi(v);
        else if (!strcmp(a, "--hash-out")) o->hash_out = v;
        else if (!strcmp(a, "--state-out")) o->state_out = v;
        else if (!strcmp(a, "--cars")) o->cars = atoi(v);
        else if (!strcmp(a, "--humans")) o->humans = atoi(v);
        else if (!strcmp(a, "--local-seats")) snprintf(o->local_seats, sizeof o->local_seats, "%s", v);
        else if (!strcmp(a, "--events")) { if (parse_events(v, o) != 0) return -1; }
        else if (!strcmp(a, "--force-around-events")) o->force_around_events = atoi(v);
        else if (!strcmp(a, "--trace-seat")) o->trace_seat = atoi(v);
        else if (!strcmp(a, "--view-seat")) o->view_seat = atoi(v);
        else if (!strcmp(a, "--dump-dir")) o->dump_dir = v;
        else if (!strcmp(a, "--dump-from")) o->dump_from = atol(v);
        else if (!strcmp(a, "--view-state-out")) o->view_state_out = v;
        else if (!strcmp(a, "--view-state-in")) o->view_state_in = v;
        else if (!strcmp(a, "--scramble-handles")) o->scramble_handles = !strcmp(v, "random") ? 2 : !strcmp(v, "unvoiced") ? 3 : -1;
        else if (!strcmp(a, "--mode")) {
            o->mode = !strcmp(v, "circuit") ? GCB_MODE_CIRCUIT : !strcmp(v, "battle") ? GCB_MODE_BATTLE : !strcmp(v, "stunt") ? GCB_MODE_STUNT
                    : !strcmp(v, "obstacle") ? GCB_MODE_OBSTACLE : !strcmp(v, "race") ? GCB_MODE_RACE : -2;
            if (o->mode == -2) return -1;
        }
        else if (!strcmp(a, "--circuit")) o->circuit = atoi(v);
        else if (!strcmp(a, "--circuit-race")) o->circuit_race = atoi(v);
        else if (!strcmp(a, "--laps")) o->laps = atoi(v);
        else if (!strcmp(a, "--battle-win")) o->battle_win = atoi(v);
        else if (!strcmp(a, "--points")) o->points = atoi(v);
        else if (!strcmp(a, "--minutes")) o->minutes = atoi(v);
        else if (!strcmp(a, "--mirror")) o->mirror = atoi(v);
        else if (!strcmp(a, "--backward")) o->backward = atoi(v);
        else if (!strcmp(a, "--sound-rate")) o->sound_rate = atof(v);
        else if (!strcmp(a, "--ref-sound-rate")) o->ref_sound_rate = atof(v);
        else if (!strcmp(a, "--audio-out")) o->audio_out = v;
        else return -1;
        i++;
    }
    if (!o->venue_given && o->mode >= 0)   /* --mode alone: the mode's first venue (a battle or stunt on a race track is no match the game runs) */
        o->venue = o->mode == GCB_MODE_BATTLE ? 6 : o->mode == GCB_MODE_STUNT ? 14 : o->mode == GCB_MODE_OBSTACLE ? 18 : 0;
    if (o->venue >= 6 && o->venue <= 13 && !o->direct) o->players = 2;   /* the quick start's battle path is two players */
    if (o->humans > 0) o->players = o->humans;              /* a seat match: every human seat has a pad (ports 0..15) */
    if (o->scramble_handles < 0) return -1;
    if (o->players < 1 || o->players > MAX_SEATS || o->fields < 1 || o->fields >= MAX_FIELDS - 1 || o->delay < 0 || o->delay >= RING - 1) return -1;
    if (o->force_depth >= RING - 1) return -1;
    return 0;
}

/* The check that the simulation never reads the view state: a run on one view seat writes its view state before every field
 * (--view-state-out), and a run on another seat puts that in before every field (--view-state-in) in place of its own. The second run's sim
 * hashes must equal those of a plain run on its own seat: a byte the simulation read would make them differ. */
static void view_state_swap(const Options *o, long field)
{
    GcbRegion *regions = T->view_state_regions;
    int n = gcb_view_state_regions(regions, 4096);
    if (n > 4096) { fprintf(stderr, "rollback_test: %d view state regions\n", n); exit(1); }
    char path[1024], part[1040];
    snprintf(path, sizeof path, "%s/%ld.view", o->view_state_out ? o->view_state_out : o->view_state_in, field);
    snprintf(part, sizeof part, "%s.part", path);
    /* the writer renames a finished file into place; the reader waits for it and removes it once read (the two runs go side by side, so the
     * directory holds a few fields at a time) */
    FILE *f;
    if (o->view_state_out) {
        char behind[1024];   /* at most 32 fields ahead of the reader */
        snprintf(behind, sizeof behind, "%s/%ld.view", o->view_state_out, field - 32);
        for (int waited = 0; access(behind, F_OK) == 0 && waited < 120000; waited++) usleep(10000);
        f = fopen(part, "wb");
    }
    else {
        int waited = 0;
        while ((f = fopen(path, "rb")) == NULL && waited++ < 120000) usleep(10000);
    }
    if (!f) { fprintf(stderr, "rollback_test: cannot open %s\n", path); exit(1); }
    for (int i = 0; i < n; i++) {
        uint64_t len = regions[i].n;
        if (o->view_state_out) { fwrite(&len, sizeof len, 1, f); fwrite(regions[i].p, 1, regions[i].n, f); continue; }
        if (fread(&len, sizeof len, 1, f) != 1 || len != regions[i].n) { fprintf(stderr, "rollback_test: %s: region %d differs\n", path, i); exit(1); }
        if (fread((void *)regions[i].p, 1, regions[i].n, f) != regions[i].n) { fprintf(stderr, "rollback_test: %s short\n", path); exit(1); }
    }
    fclose(f);
    if (o->view_state_out) rename(part, path);
    else unlink(path);
}

/* The stronger check for the sound handles the sim keeps (gcb_view_sound_handle_regions): before every reference field they are set to random
 * words (--scramble-handles random; a generator of this run, outside the sim): handles of no sound, as a peer whose sounds ended or never
 * started would hold. --scramble-handles unvoiced: the handles voice_play_3d gives (gcb_view_voice_handle_regions) set to -1, the value it
 * returns when every voice entity is taken, which the sound side decides. (0 is no handle any call returns: a tag is the serial, at least 1,
 * over the node index (audio/snd_node_alloc.c); only the never used node 0 still has tag 0. snd_play and snd_start_cmd never return -1. The
 * other seat's handles are the swap check's.) The run's sim hashes must equal a plain
 * run's on the same seat: a simulation decision that read a handle would make them differ. */
static void sound_handles_scramble(const Options *o, long field)
{
    GcbRegion *regions = T->view_state_regions;
    int n = o->scramble_handles == 3 ? gcb_view_voice_handle_regions(regions, 4096) : gcb_view_sound_handle_regions(regions, 4096);
    if (n > 4096) { fprintf(stderr, "rollback_test: %d handle regions\n", n); exit(1); }
    for (int i = 0; i < n; i++) {
        uint8_t *p = (uint8_t *)regions[i].p;
        for (size_t k = 0; k < regions[i].n; k++) {
            T->scramble_state = T->scramble_state * 6364136223846793005ull + 1442695040888963407ull + (uint64_t)field;
            p[k] = o->scramble_handles == 3 ? 0xFF : (uint8_t)(T->scramble_state >> 56);
        }
    }
}

/* The region lists' contract (a host sizes its arrays from it): a call with no array, (NULL, 0), returns the count a full call writes. */
static int region_count_check(const char *name, int (*list)(GcbRegion *, int))
{
    int counted = list(NULL, 0);
    int written = list(T->view_state_regions, 4096);
    if (counted != written || written > 4096) {
        fprintf(stderr, "rollback_test: %s(NULL, 0) gives %d, a full call writes %d\n", name, counted, written);
        return -1;
    }
    return written;
}

static int region_counts_check(void)
{
    int view = region_count_check("gcb_view_regions", gcb_view_regions);
    int state = region_count_check("gcb_view_state_regions", gcb_view_state_regions);
    int handles = region_count_check("gcb_view_sound_handle_regions", gcb_view_sound_handle_regions);
    int voices = region_count_check("gcb_view_voice_handle_regions", gcb_view_voice_handle_regions);
    if (view < 0 || state < 0 || handles < 0 || voices < 0) return -1;
    printf("REGIONS view=%d view_state=%d sound_handles=%d voice_handles=%d (a NULL call counts each)\n", view, state, handles, voices);
    return 0;
}

int main(int argc, char **argv)
{
    reexec_without_aslr(argv);
    /* at a fixed address: T (a static the sim hash covers) then holds the same value in every run, whatever the run mapped before */
    T = mmap((void *)0x500000000ull, sizeof *T, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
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
        /* RB_BUILD_AT_SUBMIT=1: the frames built as the web's simulation worker builds them, when the game closes each display list
         * (gcb_hle_set_record_at_submit with gcb_hle_set_build_on_record): the hashes must not change */
        const char *at_submit = getenv("RB_BUILD_AT_SUBMIT");
        if (at_submit && at_submit[0] == '1') { gcb_hle_set_build_on_record(1); gcb_hle_set_record_at_submit(1); }
        if (at_submit && at_submit[0] == '0') gcb_hle_set_build_on_record(1);   /* RB_BUILD_AT_SUBMIT=0: built at the gfx task's start */
    }
    gcb_pak_setup(NULL);
    { const char *e = getenv("RB_OVERRUN_LOG"); if (e && e[0] == '1') overrun_note_hook = overrun_note; }
    GcbMatchConfig config;
    memset(&config, 0, sizeof config);
    config.mode = o->mode >= 0 ? o->mode : o->venue >= 6 && o->venue <= 13 ? GCB_MODE_BATTLE : o->venue >= 14 && o->venue <= 17 ? GCB_MODE_STUNT
                : o->venue == 18 ? GCB_MODE_OBSTACLE : GCB_MODE_RACE;
    config.venue = o->venue;
    config.car = o->car;
    config.players = o->humans > 0 ? 1 : o->players;
    config.seed = o->seed;
    config.start_after = o->start_after;
    config.hash_interval = 30;
    if (o->cars > 0) { config.cars = o->cars; config.humans = o->humans; config.local_views = 1; }   /* one view here; the other humans remote */
    if (o->direct) {
        config.direct = 1;
        config.humans = o->players;
        if (config.cars == 0) config.cars = config.mode == GCB_MODE_RACE || config.mode == GCB_MODE_CIRCUIT ? (o->players > 6 ? o->players : 6) : o->players;
        config.circuit = o->circuit;
        config.circuit_race = o->circuit_race;
        config.laps = o->laps;
        config.ai_level = config.catch_up = -1;
        config.battle_win = o->battle_win; config.points = o->points; config.minutes = o->minutes;
        config.mirror = o->mirror; config.backward = o->backward;
        for (int h = 0; h < MAX_SEATS; h++) { config.seat_car[h].car = o->car; config.seat_car[h].paint = -1; config.seat_car[h].team = h % 4; }
    }
    gcb_set_view_seat(o->view_seat);
    gcb_set_view_detail(o->view_detail);
    gcb_set_unlock_all_option(o->unlock_all);
    gcb_hle_set_view_margin(o->view_margin ? 1.15f : 1.0f);
    machine_snapshot_ring_ops(&T->ring, RING);
    GcbSnapshotOps ops = { T->ring.user, timed_save, timed_restore, ops_hash };
    if (gcb_match_begin(o->resources, &config, &ops) != 0) { fprintf(stderr, "rollback_test: the match start failed\n"); return 1; }
    if (region_counts_check() != 0) return 1;
    T->start = gcb_match_start_field();
    float audio_sink[2 * 4096];
    T->start_hash = sim_hash();
    MachineSimSizes sz;
    machine_sim_sizes(&sz);
    unsigned start_state = gcb_game_state();

    if (o->diagnose) {   /* the same field twice from the start: every differing byte is state the snapshot misses */
        MachineSnapshot *first = machine_snapshot_new(), *second = machine_snapshot_new();
        for (int k = 1; k <= 2; k++) {
            if (k == 2 && gcb_match_reset_to_start() != 0) return 1;   /* the first run goes on from the live state, as the reference does */
            Pad pads[MAX_SEATS];
            for (int s = 0; s < o->players; s++) pads[s] = input_for(s, T->start + 1);
            if (match_field(T->start + 1, pads, 1) != 0) return 1;
            machine_snapshot_save(k == 1 ? first : second);
            fprintf(stderr, "DIAGNOSE pass %d hash %016llx\n", k, (unsigned long long)sim_hash());
            for (long extra = 1; k == 1 && extra < o->fields; extra++) {   /* the first run goes on, as the reference does */
                for (int s = 0; s < o->players; s++) pads[s] = input_for(s, T->start + 1 + extra);
                if (match_field(T->start + 1 + extra, pads, 1) != 0) return 1;
            }
        }
        size_t d = machine_snapshot_diff(first, second, 40);
        printf("DIAGNOSE one field twice from the start snapshot: %zu bytes differ\n", d);
        return d ? 1 : 0;
    }
    /* the reference: every input and event on time */
    T->ref_hash[0] = T->start_hash;
    if (o->ref_sound_rate > 0) gcb_match_set_sound_rate(o->ref_sound_rate);
    if (o->sfx_off) sfx_enable.enabled = 0;   /* a measurement of the music: no new sound effect, none changes (the sim hashes differ) */
    FILE *hout = o->hash_out ? fopen(o->hash_out, "w") : NULL;
    FILE *sout = o->state_out ? fopen(o->state_out, "w") : NULL;
    FILE *aout = o->audio_out ? fopen(o->audio_out, "wb") : NULL;
    if (sout) race_state_write(sout, -1, 1);
    T->first_finish = -1;
    for (long i = 1; i <= o->fields; i++) {
        Pad pads[MAX_SEATS];
        if (o->autopilot)   /* the drone pilot's stick from the state now (a view pass: it changes nothing), full gas */
            for (int s = 0; s < o->players; s++) {
                Pad p = { 0x8000, gcb_autopilot_stick_car(gcb_player_car_of(s), 12), 0 };
                T->auto_pad[i][s] = p;
                if (i == 1) T->auto_pad[0][s] = p;
            }
        for (int s = 0; s < o->players; s++) pads[s] = input_for(s, T->start + i);
        if (o->view_state_out || o->view_state_in) {   /* the file's buffers in the view zone: the sim zone holds only the game's */
            program_heap_view_enter();
            view_state_swap(o, T->start + i);
            program_heap_view_leave();
        }
        if (o->scramble_handles > 0) sound_handles_scramble(o, T->start + i);
        double t0 = now_ms();
        if (match_field(T->start + i, pads, 1) != 0) { fprintf(stderr, "rollback_test: the reference stopped at field %ld\n", T->start + i); return 1; }
        T->tick_ms_total += now_ms() - t0;
        T->ticks++;
        T->ref_hash[i] = sim_hash();
        if (T->first_finish < 0) {
            int ncars = gcb_num_cars();
            for (int c = 0; c < ncars; c++) { GcbCar car; gcb_car(c, &car); if (car.finished) { T->first_finish = T->start + i; break; } }
            if (T->first_finish >= 0) printf("FIRST_FINISH field=%ld tick=%ld\n", T->first_finish, tick_of(T->first_finish));
        }
        if (hout) fprintf(hout, "%ld %016llx\n", T->start + i, (unsigned long long)T->ref_hash[i]);
        if (o->dump_dir && T->start + i >= o->dump_from && T->start + i < o->dump_from + 4) {
            char path[1024];
            snprintf(path, sizeof path, "%s/%ld.bin", o->dump_dir, T->start + i);
            machine_sim_dump(path);
        }
        if (o->view && aout) {   /* --audio-out: everything the field made */
            int n = gcb_audio_buffered();
            n = gcb_audio_render(audio_sink, n < 4096 ? n : 4096);
            fwrite(audio_sink, sizeof(float) * 2, (size_t)n, aout);
        } else if (o->view) gcb_audio_render(audio_sink, 800);   /* the speakers' pull, as the app's audio thread */
        if (o->trace_seat >= 0 && i % 60 == 0) trace_seat(i);
        if (sout && i % 60 == 0) race_state_write(sout, i - 1, 0);
    }
    if (hout) fclose(hout);
    if (sout) fclose(sout);
    if (aout) fclose(aout);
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
        if (o->sound_rate > 0) gcb_match_set_sound_rate(o->sound_rate);
        if (o->view) { float buf[2 * 4096]; while (gcb_audio_buffered() > 0) gcb_audio_render(buf, 4096); }
        T->sound_frames = T->sound_fields = 0;
        int bad = peer_run(remote, &rollbacks, &rolled, &forced);
        GcbViewCounts after;
        gcb_view_counts(&after);
        printf("ROLLBACK remote_seats=%04x delay=%d rollbacks=%ld forced=%ld resimulated_fields=%ld | view: frames_recorded=%ld frames_skipped=%ld "
               "audio_mixed=%ld audio_skipped=%ld | mismatches=%d %s\n", remote, o->delay, rollbacks, forced, rolled,
               after.frames_recorded - before.frames_recorded, after.frames_skipped - before.frames_skipped,
               after.audio_mixed - before.audio_mixed, after.audio_skipped - before.audio_skipped, bad, bad == 0 ? "ok" : "FAIL");
        if (o->view)   /* at the full rate a field makes 800 frames at 48 kHz; at rate r the sound side runs ahead: 800 / r */
            printf("SOUND remote_seats=%04x sound_rate=%.3f frames=%ld new_fields=%ld frames_per_field=%.2f\n", remote,
                   o->sound_rate > 0 ? o->sound_rate : 1.0, T->sound_frames, T->sound_fields,
                   T->sound_fields ? (double)T->sound_frames / (double)T->sound_fields : 0.0);
        if (bad != 0) failures++;
    }
    printf("COSTS snapshot_save_ms avg=%.3f max=%.3f restore_ms avg=%.3f max=%.3f sim_hash_ms avg=%.3f field_ms=%.3f resim_field_ms=%.3f "
           "(saves=%ld restores=%ld)\n",
           T->save_ms_total / (T->saves ? T->saves : 1), T->save_ms_max, T->restore_ms_total / (T->restores ? T->restores : 1), T->restore_ms_max,
           T->hash_ms_total / (T->hashes ? T->hashes : 1), tick_ms_ref / (ticks_ref ? ticks_ref : 1),
           T->resim_ms_total / (T->resim_fields ? T->resim_fields : 1), T->saves, T->restores);
    printf("SIZES start_field=%ld state=%08x snapshot=%zu statics=%zu zone=%zu stacks_used=%zu | left out: view_statics=%zu stacks_dead=%zu view_zone=%zu\n",
           T->start, start_state, sz.statics + sz.zone + sz.stacks_used, sz.statics, sz.zone, sz.stacks_used, sz.view_statics, sz.stacks_dead,
           sz.view_zone);
    for (int i = 0; i < T->noverruns; i++)
        printf("OVERRUN array=0x%08x line=%u max_index=%u count=%ld first_field=%ld\n", T->overruns[i].origin, T->overruns[i].line,
               T->overruns[i].max_index, T->overruns[i].count, T->overruns[i].first_field);
    printf("RESULT %s\n", failures ? "FAIL" : "ok");
    return failures ? 1 : 0;
}
