/* GameCoreBridge/gcb_match.c -- HOST: the game side of an online match's input timeline (gcb.h "the online match"). NOT game code: it
 * decides which pad bytes each seat's controller gives the game at each tick (the network's, a parked seat's neutral pad, the drone
 * pilot's) and when the host's snapshots are taken. Every game rule still runs in the game. */
#include "gcb.h"
#include "native/app.h"
#include "native/platform.h"   /* kernel_seq_compact */
#include "race/race_seats.h"   /* race_seat_drone_request: the game's own drone AI takes a seat's car */
#include "race/race_spectate.h"   /* a spectator's watched car */
#include "race/match_start.h"  /* the direct start */
#include "race/car_view_smooth.h"   /* the other cars eased after a rollback's correction (view only) */
#include "native/view_pass.h"  /* every peer's view passes read the heap without changing it */
#include "native/snd.h"        /* the development trace of the sounds started */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SEAT_HUMAN = 0, SEAT_DRONE = 1, SEAT_PARKED = 2 };
#define HASHES_KEPT 64
/* The sound at real time (game/audio/musyx/snd_audio_frame.c snd_frame_lead): while the match's clock runs at rate r < 1 (the host slows it
 * for a lagging peer, online/lib/protocol/types.ts TimelineClock) the game simulates 60 r fields a second, and its sound side, which builds
 * the AI buffers one field plays, would make 1 / r too little sound: the page played it slower, a lower pitch and tempo. Each tick the sound
 * side runs ahead by the buffers the missing time holds (AI_BUFFERS_PER_FIELD x (1 / r - 1)), so the music and the voices keep their pitch and
 * tempo and the samples come at the wall clock's rate. A tick simulated again (a rollback's re-simulation) takes the lead it had, so the
 * sound side ends where its straight run did. The lead is view state: the sim hash leaves it out. */
#define SOUND_LEAD_TICKS 65536
/* the slowest rate the sound follows: at 0.9 a frame builds at most one AI buffer more than at the full rate (2.13 a field on average);
 * measured at 0.51 (3.75 a field) the larger audio tasks move the scheduler's queues, which the sim hash covers (rollback_test --ref-sound-rate).
 * The host's clock goes no slower than 0.95 (web/online worker-match.ts DEFAULT_MIN_RATE) */
#define SOUND_RATE_MIN 0.9
#define AI_BUFFERS_PER_FIELD (22047.0 / 192.0 / 60.0)   /* the DAC's rate / the frames of an AI buffer / fields a second (audio/audio_thread.h) */
extern uint32_t snd_frame_lead;   /* game/audio/musyx/snd_audio_frame.c */
static void sound_trace(u32 index, u32 owner, s32 how);

/* simulation state: what the timeline's events did, restored with every snapshot */
static uint8_t g_seat_mode[GCB_MATCH_SEATS];
static long g_simulated = -1;

/* the battle bot's memory of one car (gcb_battle_pilot) */
typedef struct BattleBot { float px[16], pz[16]; int ph, stuck, reverse, unwind; unsigned tick; long last_tick; uint32_t last_pad; } BattleBot;   /* last_tick: the simulated tick + 1 of its last decision */

/* host state: survives a restore (a view region: gcb_view_regions) */
typedef struct MatchHost {
    int active;
    GcbSnapshotOps ops;
    GcbMatchConfig config;
    long start_field;
    long highest;                     /* the highest tick ever simulated: a step at or below it is a re-simulation */
    int view_seat;                    /* the seat this machine watches (gcb_set_view_seat; -1: the game's own views) */
    int view_seat_set;
    BattleBot battle_bots[RACE_SEATS];
    long hash_tick[HASHES_KEPT];
    uint64_t hash[HASHES_KEPT];
    double sound_rate;                /* the match clock's rate (gcb_match_set_sound_rate; 0: the full rate) */
    double sound_lead_at[SOUND_LEAD_TICKS];   /* the lead after each tick (AI buffers since the match began), as it was simulated last */
} MatchHost;
static MatchHost g_host;

void gcb_match_host_region(const void **p, size_t *n) { *p = &g_host; *n = sizeof g_host; }

static long boot_field(void)
{
    GcbBootInfo info;
    gcb_boot_info(&info);
    return (long)info.field;
}

#define STATE_RACE_FIRST_FRAME 0x00200000u   /* the game states of a race that has begun: its first frame, racing */
#define STATE_RACING 0x00400000u
#define STATE_RACE_OVER 0x02800000u          /* the states after a race (references/race-rules.md) */

static int game_mode_of(int mode)
{
    switch (mode) {
    case GCB_MODE_CIRCUIT: return MATCH_GAME_CIRCUIT;
    case GCB_MODE_BATTLE: return MATCH_GAME_BATTLE;
    case GCB_MODE_STUNT: return MATCH_GAME_STUNT;
    case GCB_MODE_OBSTACLE: return MATCH_GAME_OBSTACLE;
    case GCB_MODE_PRACTICE: return MATCH_GAME_PRACTICE;
    default: return MATCH_GAME_RACE;
    }
}

static int seat_port_of(int seat);
static void view_seat_apply(void);

/* the game's match start (match_start.h) from the config, before the boot */
static void direct_start_set(const GcbMatchConfig *c)
{
    memset(&match_start, 0, sizeof match_start);
    match_start.game_mode = game_mode_of(c->mode);
    match_start.venue = c->venue;
    match_start.circuit = c->circuit;
    match_start.humans = c->humans > 0 ? c->humans : (c->players > 0 ? c->players : 1);
    match_start.cars = c->cars > 0 ? c->cars : match_start.humans;
    match_start.local_views = c->local_views;
    match_start.laps = c->laps;
    match_start.ai_level = c->ai_level;
    match_start.catch_up = c->catch_up;
    match_start.backward = c->backward;
    match_start.mirror = c->mirror;
    match_start.battle_win = c->battle_win;
    match_start.points = c->points;
    match_start.minutes = c->minutes;
    match_start.seed = c->seed;
    match_start.circuit_race = c->circuit_race;
    for (int s = 0; s < GCB_MATCH_SEATS && s < RACE_SEATS; s++) match_start.circuit_points[s] = c->circuit_points[s];
    for (int s = 0; s < GCB_MATCH_SEATS && s < RACE_SEATS; s++) {
        match_start.seat[s].car = c->seat_car[s].car;
        match_start.seat[s].paint = c->seat_car[s].paint;
        match_start.seat[s].team = c->seat_car[s].team;
        memcpy(match_start.seat[s].name, c->seat_car[s].name, sizeof match_start.seat[s].name - 1);
    }
    match_start.valid = 1;
}

/* why the game cannot run the config (NULL: it can): a mode on a venue of another mode, too many views or seats. A lobby bug may send such
 * a match; the game would hang (a battle's pickup respawn on a race track finds no slot) or fault (sixteen split-screen views). */
static const char *match_config_problem(const GcbMatchConfig *c)
{
    int humans = c->direct ? c->humans : c->players;
    int views = c->local_views > 0 ? c->local_views : humans;
    if (humans < 1 || humans > GCB_MATCH_SEATS) return "the humans are 1 to 16";
    if (c->cars > GCB_MATCH_SEATS || (c->cars > 0 && c->cars < humans)) return "the cars are the humans' and the drones', at most 16";
    if (views < 1 || views > 4) return "a machine shows 1 to 4 views (local_views)";
    switch (c->mode) {
    case GCB_MODE_RACE: if (c->venue < 0 || c->venue > 5) return "a race is on a race track (venue 0-5)"; break;
    case GCB_MODE_PRACTICE: if (c->venue < 0 || c->venue > 5 || humans != 1) return "practice is one car on a race track (venue 0-5)"; break;
    case GCB_MODE_CIRCUIT: if (c->direct && (c->circuit < 0 || c->circuit > 3)) return "a circuit is circuit 0-3"; break;
    case GCB_MODE_BATTLE: if (c->venue < 6 || c->venue > 13) return "a battle is in a battle arena (venue 6-13)"; break;
    case GCB_MODE_STUNT: if (c->venue < 14 || c->venue > 17) return "a stunt is in a stunt arena (venue 14-17)"; break;
    case GCB_MODE_OBSTACLE: if (c->venue != 18) return "the obstacle course is venue 18"; break;
    default: return "no such mode";
    }
    return NULL;
}

int gcb_match_begin(const char *resources_dir, const GcbMatchConfig *config, const GcbSnapshotOps *ops)
{
    if (g_host.active || !config || !ops || !ops->save || !ops->restore || !ops->hash) return -1;
    const char *problem = match_config_problem(config);
    if (problem) { fprintf(stderr, "gcb_match_begin: the game cannot run this match: %s\n", problem); return -1; }
    int view_seat = g_host.view_seat_set ? g_host.view_seat : -1;
    memset(&g_host, 0, sizeof g_host);
    g_host.view_seat = view_seat;
    g_host.view_seat_set = view_seat >= 0;
    g_host.ops = *ops;
    g_host.config = *config;
    if (g_host.config.start_after <= 0) g_host.config.start_after = 60;
    if (g_host.config.hash_interval <= 0) g_host.config.hash_interval = 30;
    for (int port = 0; port < 4; port++) gcb_pak_set(port, 0, NULL);   /* no accessory: nothing of a local Controller Pak enters the match */
    if (gcb_resources_init(resources_dir) < 0) return -1;
    if (config->direct) {
        direct_start_set(config);
    } else {
        if (config->cars > 0) gcb_set_seat_match(config->cars, config->humans, config->local_views, 0);
        gcb_boot_quickstart_players(config->venue, config->car, config->players);
        gcb_set_match_seed(config->seed);
        gcb_set_match_laps(config->laps);
    }
    view_seat_apply();
    view_pass_isolation = 1;
    { const char *e = getenv("RUSH_SMOOTH"); car_view_smooth_enable(!(e && strcmp(e, "0") == 0)); }
    if (gcb_boot_start(resources_dir) != 0) return -1;
    long race_field = -1;   /* tick 0 is start_after fields after the race's first frame, in both starts */
    while (race_field < 0 || boot_field() < race_field + g_host.config.start_after) {
        gcb_boot_tick();
        if (race_field < 0 && (gcb_game_state() == STATE_RACE_FIRST_FRAME || gcb_game_state() == STATE_RACING)) race_field = boot_field();
        if (boot_field() > 6000) return -1;   /* the race never began */
    }
    memset(g_seat_mode, SEAT_HUMAN, sizeof g_seat_mode);
    g_simulated = -1;
    g_host.start_field = boot_field();
    g_host.highest = -1;
    for (int i = 0; i < HASHES_KEPT; i++) g_host.hash_tick[i] = -1;
    g_host.active = 1;
    { const char *trace = getenv("RUSH_SOUND_TRACE"); snd_start_trace = trace && trace[0] == '1' ? sound_trace : NULL; }
    kernel_seq_compact();
    g_host.ops.save(g_host.ops.user, -1);
    return 0;
}

/* the view seat into the game (race_seats.h race_view_seat_set): the player of the seat's controller port (player h plays on port h) */
static void view_seat_apply(void)
{
    int port = g_host.view_seat_set ? seat_port_of(g_host.view_seat) : -1;
    race_view_seat_set(port);
}

void gcb_set_view_seat(int seat)
{
    g_host.view_seat = seat >= 0 && seat < GCB_MATCH_SEATS ? seat : -1;
    g_host.view_seat_set = g_host.view_seat >= 0;
    if (g_host.active) view_seat_apply();   /* the views take it at the next race's start */
}

int gcb_view_seat(void) { return g_host.view_seat_set ? g_host.view_seat : -1; }
int gcb_view_rumble(void) { return race_view_rumble(); }

long gcb_match_simulated_tick(void) { return g_simulated; }
long gcb_match_start_field(void) { return g_host.start_field; }

/* the controller port of seat s (GcbMatchConfig.seat_port; all 0: seat s on port s); -1: the seat has none */
static int seat_port_of(int seat)
{
    int any = 0;
    for (int s = 0; s < GCB_MATCH_SEATS; s++) any |= g_host.config.seat_port[s] != 0;
    if (!any) return seat;
    return g_host.config.seat_port[seat] - 1;
}

/* the drone AI exists in races only (references/ai-drivers.md: battle and stunt have no AI cars): there a taken-over seat parks */
static int mode_has_drones(void) { return g_host.config.mode == GCB_MODE_RACE || g_host.config.mode == GCB_MODE_CIRCUIT; }

static void seat_mode_set(int seat, int mode)
{
    int port = seat_port_of(seat);
    g_seat_mode[seat] = (uint8_t)mode;
    if (port >= 0) race_seat_drone_request(gcb_player_car_of(port), mode == SEAT_DRONE);   /* the game makes the change at its next sim step */
}

static void apply_event(const GcbTimelineEvent *e)
{
    if (e->seat < 0 || e->seat >= GCB_MATCH_SEATS) return;
    switch (e->type) {
    case GCB_EV_AI_TAKEOVER: seat_mode_set(e->seat, mode_has_drones() ? SEAT_DRONE : SEAT_PARKED); break;
    case GCB_EV_PARK: seat_mode_set(e->seat, SEAT_PARKED); break;
    case GCB_EV_HUMAN_RETURN: seat_mode_set(e->seat, SEAT_HUMAN); break;
    default: break;   /* GCB_EV_HOST_CHANGE: who sends the timeline, nothing in the game */
    }
}

static void seat_pad(int seat, int port, uint32_t packed)
{
    uint16_t buttons = (uint16_t)((packed >> 16) & 0xFFFFu);
    int8_t x = (int8_t)((packed >> 8) & 0xFFu), y = (int8_t)(packed & 0xFFu);
    if (g_seat_mode[seat] != SEAT_HUMAN) { buttons = 0; x = 0; y = 0; }   /* parked, or the game's drone AI drives the car */
    gcb_set_pad(port, buttons, x, y);
}

/* RUSH_SOUND_TRACE=1 (development): a line for every sound the game starts during the match, on stderr: the tick, the sound, its owner (a
 * car slot) and how it started (a two-dimensional sound, one left quiet as another player's, a positioned voice), and whether the tick was a
 * re-simulation (whose sound is never mixed) */
static void sound_trace(u32 index, u32 owner, s32 how)
{
    static const char *const hows[] = { "play", "quiet", "voice" };
    fprintf(stderr, "[sound] tick %ld id %u owner %d %s%s\n", g_simulated + 1, (unsigned)index, (int)owner, hows[how >= 0 && how < 3 ? how : 0],
            gcb_resimulating() ? " resim" : "");
}

void gcb_match_set_sound_rate(double rate)
{
    g_host.sound_rate = rate < SOUND_RATE_MIN ? SOUND_RATE_MIN : rate < 1.0 ? rate : 1.0;
}

/* the sound side's lead for tick `tick` (SOUND_LEAD_TICKS): a new tick adds the buffers the slower clock leaves out to the lead of the tick
 * before it (the state it runs from, whatever ran since: a rollback, a reset to the start), a re-simulated one takes the lead it had. The lead
 * never jumps, so a frame builds at most one AI buffer more than the original's would. */
static void sound_lead_take(long tick, int resim)
{
    double *at = &g_host.sound_lead_at[(unsigned long)tick % SOUND_LEAD_TICKS];
    if (!resim) {
        double rate = g_host.sound_rate > 0.0 ? g_host.sound_rate : 1.0;
        double before = tick > 0 ? g_host.sound_lead_at[(unsigned long)(tick - 1) % SOUND_LEAD_TICKS] : 0.0;
        *at = before + AI_BUFFERS_PER_FIELD * (1.0 / rate - 1.0);
    }
    snd_frame_lead = (uint32_t)*at;
}

int gcb_match_advance(const GcbTickInputs *ti)
{
    if (!g_host.active || !ti || ti->tick != g_simulated + 1) return -1;
    for (int i = 0; i < ti->nevents && i < GCB_MATCH_SEATS; i++) apply_event(&ti->events[i]);
    for (int s = 0; s < ti->seat_count && s < GCB_MATCH_SEATS; s++) {
        int port = seat_port_of(s);
        if (port >= 0 && port < GCB_MATCH_SEATS) seat_pad(s, port, ti->inputs[s]);   /* ports 0..3 the controllers, 4..15 the seat pads */
    }
    int resim = ti->tick <= g_host.highest;
    sound_lead_take(ti->tick, resim);
    gcb_set_resimulating(resim);
    car_view_smooth_tick(ti->tick, resim);
    gcb_hle_set_record_tick(ti->tick);   /* the frame this tick builds, if any, carries its tick (draw-time interpolation) */
    GcbViewCounts before, after;
    gcb_view_counts(&before);
    gcb_boot_tick();
    gcb_set_resimulating(0);
    gcb_view_counts(&after);
    if (after.frames_recorded != before.frames_recorded) gcb_hle_note_frame_cars(gcb_hle_built_retag(ti->tick));   /* the tick of the state it shows */
    kernel_seq_compact();   /* the threads' order without the count of switches (the view side's wake-ups differ between peers) */
    g_simulated = ti->tick;
    if (ti->tick > g_host.highest) g_host.highest = ti->tick;
    g_host.ops.save(g_host.ops.user, ti->tick);
    if (ti->tick % g_host.config.hash_interval == 0) {
        int k = (int)((ti->tick / g_host.config.hash_interval) % HASHES_KEPT);
        g_host.hash_tick[k] = ti->tick;
        g_host.hash[k] = g_host.ops.hash(g_host.ops.user);
    }
    return 0;
}

int gcb_match_rollback_to(long tick)
{
    if (!g_host.active || tick < 0 || tick > g_simulated + 1) return -1;
    if (g_host.ops.restore(g_host.ops.user, tick - 1) != 0) return -1;
    heap_record_index_drop();   /* a cache of the records that were live (native/view_pass.h) */
    nl_map_host_index_drop();   /* a cache of the address maps as they were (native/loaders/nl_core.h) */
    /* g_simulated and g_seat_mode came back with the state; the hashes of the ticks after it are void */
    for (int i = 0; i < HASHES_KEPT; i++) if (g_host.hash_tick[i] >= tick) g_host.hash_tick[i] = -1;
    return 0;
}

int gcb_match_state_hash(long tick, uint64_t *out)
{
    if (!g_host.active || tick < 0 || tick % g_host.config.hash_interval) return 0;
    int k = (int)((tick / g_host.config.hash_interval) % HASHES_KEPT);
    if (g_host.hash_tick[k] != tick) return 0;
    *out = g_host.hash[k];
    return 1;
}

int gcb_match_reset_to_start(void)
{
    if (!g_host.active || g_host.ops.restore(g_host.ops.user, -1) != 0) return -1;
    heap_record_index_drop();
    nl_map_host_index_drop();
    /* the fast-forward re-simulates every tick this machine has shown: highest stays, so each of them runs with the view off (no frame
     * recorded, no audio mixed: gcb_set_resimulating) and only the ticks past it are drawn */
    for (int i = 0; i < HASHES_KEPT; i++) g_host.hash_tick[i] = -1;
    return 0;
}

void gcb_match_forget_shown(void)
{
    /* the renderer's warm-up before tick 0 (web/online OnlineMatchRun.warmUpView) ran ticks nobody was shown: after its reset to the start,
     * the race's own ticks are drawn and mixed from tick 0 on, not run again with the view off */
    g_host.highest = -1;
}

int gcb_match_state_adopted(void)
{
    if (!g_host.active) return -1;
    heap_record_index_drop();   /* caches of the records and address maps of the state this machine had */
    nl_map_host_index_drop();
    for (int i = 0; i < HASHES_KEPT; i++) g_host.hash_tick[i] = -1;
    g_host.highest = g_simulated;   /* the ticks after the adopted one are new: drawn and mixed */
    return 0;
}

int gcb_set_view_car(int car) { return race_spectate_watch(car); }

int gcb_circuit_points(int car) { return match_circuit_points(car); }
int gcb_circuit_races(void) { return match_circuit_races(); }

int gcb_match_online(void) { return g_host.active && g_host.config.online; }

int gcb_match_over(void)
{
    int humans = 0, done = 0, cars = gcb_num_cars();
    for (int i = 0; i < cars; i++) {
        GcbCar c;
        gcb_car(i, &c);
        if (c.kind != 2) continue;
        humans++;
        done += c.finished != 0;
    }
    if (humans > 0 && done == humans) return 1;
    return (gcb_game_state() & STATE_RACE_OVER) != 0;   /* a battle's or stunt's end (points, time) leaves the racing state */
}

/* ---- the battle bot (test drivers: tools/rollback/net_game "pilot", the native online tests) ----
 * HOST, not game code: a pad from the car's state, as tools/playable/run.c `hunt P 1` drives it. Armed (pl_weapon != 8): steer at the nearest other
 * car in the game and fire (Z, the battle's weapon button: 3 fields on, 3 off); unarmed: drive to the nearest weapon pickup on show (level_objects
 * kinds 350..360, flags bit 1). A pickup is touched within its radius (6 units), inside the car's turning circle at full speed: the bot eases off
 * (no A, B over the wanted speed) as it closes in and while it turns hard. Stuck (moved under 4 units in 16 fields for 45 fields): back off (C-left,
 * the reverse gear) on full lock for 60 fields, then forward on the other lock for 45. Its memory is the match host's record (a view region): the
 * pad it gives goes into the match's inputs, which every peer replays alike. */
#define BATTLE_NO_WEAPON 8
#define PAD_A 0x8000u       /* gas */
#define PAD_B 0x4000u       /* brake */
#define PAD_Z 0x2000u       /* battle: the weapon */
#define PAD_C_LEFT 0x0002u  /* the reverse gear */
static uint32_t battle_pilot_decide(BattleBot *b, int car, const float me[3], const float nose[3], int weapon);
uint32_t gcb_battle_pilot(int car)
{
    if (car < 0 || car >= RACE_SEATS) return 0;
    BattleBot *b = &g_host.battle_bots[car];
    float me[3], nose[3];
    int weapon;
    if (!app_car_battle_view(car, me, nose, &weapon)) return 0;
    /* one decision a simulated tick: a host asks once a frame, maybe more often than the ticks advance (its counters are in ticks) */
    long now = gcb_match_simulated_tick() + 1;   /* 0: no decision yet */
    if (b->last_tick == now) return b->last_pad;
    b->last_tick = now;
    view_pass_enter();   /* a host query: it reads the state as a view pass does, never making a record (gcb_autopilot_stick_car) */
    b->last_pad = battle_pilot_decide(b, car, me, nose, weapon);
    view_pass_leave();
    return b->last_pad;
}

static uint32_t battle_pilot_decide(BattleBot *b, int car, const float me[3], const float nose[3], int weapon)
{
    float other[3], other_nose[3];
    int other_weapon;
    float x = me[0], z = me[2], tx = x, tz = z, best = 1e30f;
    int armed = weapon != BATTLE_NO_WEAPON;
    if (armed) {
        for (int q = 0; q < race_car_slots(); q++) {
            if (q == car || !app_car_battle_view(q, other, other_nose, &other_weapon)) continue;
            float dx = other[0] - x, dz = other[2] - z;
            if (dx * dx + dz * dz >= best) continue;
            best = dx * dx + dz * dz; tx = x + dx; tz = z + dz;
        }
    } else {
        for (int i = 0; i < app_level_objects(); i++) {
            if (!app_battle_pickup(i, other)) continue;
            float dx = other[0] - x, dz = other[2] - z;
            if (dx * dx + dz * dz >= best) continue;
            best = dx * dx + dz * dz; tx = x + dx; tz = z + dz;
        }
    }
    tx -= x; tz -= z;
    float hx = nose[0], hz = nose[2];
    float mx = x - b->px[b->ph], mz = z - b->pz[b->ph];
    b->px[b->ph] = x; b->pz[b->ph] = z; b->ph = (b->ph + 1) & 15;
    if (mx * mx + mz * mz < 16.0f) b->stuck++; else b->stuck = 0;
    if (b->stuck > 45 && !b->reverse && !b->unwind) { b->reverse = 60; b->stuck = 0; }
    float ang = atan2f(hx * tz - hz * tx, hx * tx + hz * tz);
    int st = (int)(ang * -90.0f);
    if (st > 80) st = 80;
    if (st < -80) st = -80;
    if (b->reverse) {   /* backing off, the wheel turned the other way; then forward on full lock away from what held the car */
        if (--b->reverse == 0) { b->unwind = 45; b->stuck = 0; }
        return (PAD_C_LEFT * 65536u) + ((uint32_t)(uint8_t)(int8_t)(st >= 0 ? -80 : 80) << 8);
    }
    if (b->unwind) {
        b->unwind--;
        return (PAD_A * 65536u) + ((uint32_t)(uint8_t)(int8_t)(st >= 0 ? 80 : -80) << 8);
    }
    GcbCar c;
    gcb_car(car, &c);
    float dist = best < 1e29f ? sqrtf(best) : 1e9f;
    float want = armed ? 1e9f : 20.0f + dist * 0.6f;   /* closing in on a pickup */
    if (fabsf(ang) > 0.8f && want > 30.0f) want = 30.0f;   /* a hard turn */
    uint32_t buttons = c.speed < want ? PAD_A : 0;
    if (c.speed > want + 15.0f) buttons |= PAD_B;
    if (armed && best < 1e29f && (b->tick++ % 6) < 3) buttons |= PAD_Z;
    return buttons * 65536u + ((uint32_t)(uint8_t)(int8_t)st << 8);
}
