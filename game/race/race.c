/*
 * race — race logic: place ranking, finish places, checkpoints and distance.
 *
 * Floats are single precision, and the file is built with -ffp-contract=off so each multiply and add rounds separately, as in the ROM. Float to int
 * conversion is a plain C cast (the same as MIPS trunc.w.s). race_rank_update places each car still racing by its race distance; locked places are
 * kept. race_finish_place locks a finished car's place and time. race_lap_time_record and race_split_time record a lap or split time for a slot.
 * race_passed_checkpoint and race_check_checkpoints do the checkpoint, lap and side bookkeeping of each car. race_distance_update is the per-frame
 * distance along the road. race_road_next and race_road_length walk the road graph; race_vec_normalize and race_vec_mag are vector helpers.
 * race_car_tracked tells whether a slot's car is being tracked. race_record_init and race_car_snapshot set up a car's race record and copy its
 * snapshot fields.
 *
 * ROM: 0x800D1AB0 (560 bytes)  race_rank_update
 * ROM: 0x800D1CE0 (884 bytes)  race_finish_place
 * ROM: 0x800D2054 (212 bytes)  race_lap_time_record
 * ROM: 0x800D2458 (112 bytes)  race_split_time
 * ROM: 0x800D24C8 (1120 bytes)  race_passed_checkpoint
 * ROM: 0x800F8EC8 (1024 bytes)  race_check_checkpoints
 * ROM: 0x800ECC18 (2644 bytes)  race_distance_update
 * ROM: 0x800BA00C (676 bytes)  race_road_length
 * ROM: 0x80098A54 (136 bytes)  race_vec_normalize
 * ROM: none (C helper)  race_vec_mag
 * ROM: 0x800EC270 (136 bytes)  race_record_init
 * ROM: part of 0x800E6AF8  race_clock_tick
 *
 * Native: the cars, their race records and the slot table are cars[], game_car[] and slots[]; the checkpoint table and its header are checkpoints[]
 * and cp_hdr; the road is route_pts->pts[] (the main road, map_net nodes) and road_graph.branches->b[] (each branch has its own points). The frame
 * arrays of the ROM (the sort lists and the times of the ranking functions) are locals of the size of the car table; an index past it is a fault.
 *
 */
#include "race.h"
#include "race/race_seats.h"
#include "native/types.h"
#include "native/array_bounds.h"


RaceHooks race_hooks;

void race_passed_checkpoint(Car *car, f32 t);
void pp_race_record_init(Car *car, CarData *rec);

#define CARS RACE_SEATS          /* car records and slots of a race: 6 in the original, the seats of the online version (race_seats.h) */
#define KIND_LOCAL_HUMAN 6      /* SlotStatus.kind of a local player's slot */
#define OWNER_INPUT 2           /* Car.kind of a car driven from an input struct */
#define GAME_MODE_NO_RACE 1     /* game mode with no race logic */
#define GAME_MODE_REPLAY 2
#define GSTATE_NO_LAPS 8        /* game state bit that suppresses lap counting */
#define BODY_SECTIONS 2         /* RoadBranch.type of a branch the nearest-node search skips */

/* ---- the callees of other subsystems: direct calls ----------------------- */
u32 snd_play(u32 index, u32 other, u32 value, u8 mode);   /* audio/snd_play.c: snd_play sfx / announcer */
u32 pp_event_post(s32 type, f32 delay, s32 func, s32 data, s32 nargs, ...);   /* memory/event_post.c: event_post, the laps-to-go banner */
s32 pp_time_to_digits(f32 value, u8 *out, u8 format);   /* hud/time_to_digits.c: time_to_digits */
void bv_deadline_add(f32 secs);   /* boot/boot_vi.c: viAddTicks */
f32 viGetTimeToDeadline(void);   /* boot/boot_vi.c: (deadline - tick) * seconds per tick */

static void call_sfx(s32 id, s32 slot, s32 a2, s32 a3)
{
    (void)snd_play((u32)id, (u32)slot, (u32)a2, (u8)a3);
}
static void call_hud_message(s32 a0, f32 a1, s32 a2, s32 a3, s32 s10, s32 s14, s32 s18)
{
    (void)pp_event_post(a0, a1, a2, a3, s10, (u32)s14, (u32)s18);
}
/* NEW (the online version's 16 seats, race_seats.h): the split time texts of the human slots past the original's four. The original has a row
 * for each of its four players in road_walk_nodes[16..23]; a fifth human's row, road_walk_nodes[24..25], would be the first words of
 * snd_start_queue, the sound start commands that follow the array in memory (an 8-human online race wrote its finish times there: the
 * sound queue corrupted at the first finish of a car in slot 4 or later, a different state on every peer that re-simulated it). Nothing
 * reads the texts (the lap-time popup shows split_time[]); slots 0..3 keep the original's rows. */
static s32 split_text_seats[RACE_SEATS - ORIGINAL_PORTS][2];

/* the split time `t` of `slot` as text: the eight bytes (two words, big-endian byte order) of the slot's row in road_walk_nodes[16..23]
 * (slots 0..3), else in split_text_seats */
static void format_split_time(f32 t, s32 slot)
{
    s32 *word = slot >= ORIGINAL_PORTS ? ARRAY_AT(split_text_seats, slot - ORIGINAL_PORTS) : &ARRAY_AT(road_walk_nodes, 16 + slot * 2);
    u8 text[8];
    s32 k;

    for (k = 0; k < 8; k++)
        text[k] = (u8)((u32)word[k / 4] >> (24 - 8 * (k % 4)));
    pp_time_to_digits(t, text, 0x66);
    for (k = 0; k < 2; k++)
        word[k] = (s32)(((u32)text[4 * k] << 24) | ((u32)text[4 * k + 1] << 16) | ((u32)text[4 * k + 2] << 8) | text[4 * k + 3]);
}
static void call_distance_update(void)
{
    race_distance_update();
}
/* the remap of a branch position: `branch` and `node` in, the main-road node out (race_branch_remap) */
static void call_branch_remap(s32 b, s32 n, s32* ob, s32* on)
{
    s32 branch = b;
    s32 node = n;

    race_branch_remap(b, n, &branch, &node, 0);
    *ob = branch;
    *on = node;
}
static f32 call_music_get(void)
{
    return viGetTimeToDeadline();
}
static void call_music_set(f32 v)
{
    bv_deadline_add(v);
}

/* ---- vec3_length: vec3 magnitude ------------------------------------------
 * lwc1 x,y,z; f4=x*x; f6=y*y; f8=f4+f6; f10=z*z; f0=f10+f8; sqrt.s */
f32 race_vec_mag(const f32 v[3])
{
    f32 xy = v[0] * v[0] + v[1] * v[1];
    f32 s = v[2] * v[2] + xy;
    return sqrtf(s);
}

/* ---- race_rank_update ---------------------------------
 * Places every car that is still racing by its race distance (distance, truncated to int), behind the cars whose place is already locked. Cars
 * marked pl_excluded > 0 that have not finished are skipped and also do not take a place in this pass. Selection sort, descending distance; ties keep
 * the earlier list entry (strict `<`, which decides ties).
 *
 * list holds the slots still racing (indexed by the running count), dist the truncated distance of each slot (indexed by the slot). The ROM keeps
 * both in one frame; with at most six cars they do not meet. The original swaps list entries with a triple XOR, which zeroes list[i] when best == i;
 * reproduced as written. */
void race_rank_update(void)
{
    s16 list[CARS];
    s32 dist[CARS];
    s32 n = num_cars;
    s16 nskip = 0, cnt = 0;
    s16 i, j;

    memset(list, 0, sizeof list);
    memset(dist, 0, sizeof dist);
    for (i = 0; i < n; i++) {
        const Car *car = &ARRAY_AT(cars, i);
        s16 slot = car->slot;
        const CarData *rec = &ARRAY_AT(game_car, slot);

        if (rec->pl_excluded > 0 && car->laps < total_laps) {
            nskip++;
            continue;
        }
        if (rec->place_locked != 1) {
            ARRAY_AT(list, cnt) = slot;
            cnt++;
        }
    }
    if (cnt == 0) return;
    for (i = 0; i < cnt; i++) {
        s16 s = ARRAY_AT(list, i);

        ARRAY_AT(dist, s) = (s32)ARRAY_AT(game_car, s).distance;
    }
    for (i = 0; i < cnt; i++) {
        s16 best = i;

        for (j = (s16)(i + 1); j < cnt; j++)
            if (ARRAY_AT(dist, ARRAY_AT(list, best)) < ARRAY_AT(dist, ARRAY_AT(list, j))) best = j;
        ARRAY_AT(game_car, ARRAY_AT(list, best)).place = (s8)(u8)(i + n - cnt - nskip);
        ARRAY_AT(list, best) = (s16)(ARRAY_AT(list, best) ^ ARRAY_AT(list, i));
        ARRAY_AT(list, i) = (s16)(ARRAY_AT(list, i) ^ ARRAY_AT(list, best));
        ARRAY_AT(list, best) = (s16)(ARRAY_AT(list, best) ^ ARRAY_AT(list, i));
    }
}

/* ---- race_finish_place --------------------------------
 * Called when `slot` crosses the line on its last lap with race time t.
 * Locks the slot, then re-sorts all locked slots by finish time (bubble
 * sort, ascending) and assigns places 0..k; finally re-ranks the rest.
 *
 * list holds the locked slots and times their finish times (indexed by the
 * running count); the ROM keeps them in one frame together with the music
 * fade's saved words, which at most six cars never reach. */
void race_finish_place(s32 slot, f32 t)
{
    CarData *finisher = &ARRAY_AT(game_car, slot);
    s16 list[CARS];
    f32 times[CARS];
    s32 n, total;
    s16 i, k = -1, fincount = 0;
    const f32 nine = 9.0f;
    const f32 base = finish_base;   /* 5999.999f */

    memset(list, 0, sizeof list);
    memset(times, 0, sizeof times);
    finisher->place_locked = 1;
    finisher->fintime = t;
    n = num_cars;

    for (i = 0; i < n; i++) {
        s16 s = ARRAY_AT(cars, i).slot;
        const CarData *r = &ARRAY_AT(game_car, s);
        const Car *cc;

        if (r->place_locked != 1) continue;
        k++;
        ARRAY_AT(list, k) = s;
        cc = &ARRAY_AT(cars, s);                    /* car indexed by slot */
        ARRAY_AT(times, k) = r->fintime;
        if (cc->kind == OWNER_INPUT || race_seat_autopilot(s)) {   /* a human seat the AI drives finishes as a human (race_seats.h) */
            if (game_mode != GAME_MODE_REPLAY || cc == &cars[0])
                fincount++;
        }
        total = total_laps;
        if (r->pl_excluded > 0 && cc->laps < total) {
            f32 lap = lap_length;
            s32 q = (s32)(nine * lap);

            ARRAY_AT(times, k) = (base + (f32)q) - r->distance;
        }
    }

    if (ARRAY_AT(cars, slot).kind == OWNER_INPUT || race_seat_autopilot(slot)) {
        if (fincount == num_humans ||
            (game_mode == GAME_MODE_REPLAY && fincount == 1)) {
            if (race_over_b == 0) {
                race_over_b = 1;
                call_music_set(1.0f - call_music_get());
            }
        }
    }

    if (k > 0) {
        s16 a, b;

        for (a = 0; a < k; a++) {
            s16 m = (s16)(k - a);

            for (b = 0; b < m; b++) {
                f32 t1 = ARRAY_AT(times, b + 1), t0 = ARRAY_AT(times, b);

                if (t1 < t0) {                /* ROM order: both lists loaded, then stored */
                    s16 l0 = ARRAY_AT(list, b), l1 = ARRAY_AT(list, b + 1);

                    ARRAY_AT(times, b) = t1;
                    ARRAY_AT(times, b + 1) = t0;
                    ARRAY_AT(list, b + 1) = l0;
                    ARRAY_AT(list, b) = l1;
                }
            }
        }
    }
    for (i = 0; i < k + 1; i++) {
        s16 s = ARRAY_AT(list, i);
        CarData *r = &ARRAY_AT(game_car, s);

        if (r->pl_excluded > 0 && ARRAY_AT(cars, s).laps < total_laps)
            r->place = (s8)(u8)(track_state_block.nslots - k + i - 1);
        else
            r->place = (s8)(u8)i;
    }
    race_rank_update();
}

/* ---- race_lap_time_record -----------------------------
 * Human slots only: lap time = t minus the earlier laps; best lap kept. */
void race_lap_time_record(s32 slot, f32 t)
{
    u8 idx;
    u32 j;
    f32 *lap;

    if (gstate & GSTATE_NO_LAPS) return;
    if (game_mode == GAME_MODE_NO_RACE) return;
    if (!(slot < num_humans)) return;
    idx = ARRAY_AT(lap_index, slot);
    lap = &ARRAY_AT(ARRAY_AT(lap_times, slot).t, idx);
    *lap = t;
    for (j = 0; j < idx; j++)
        *lap = *lap - ARRAY_AT(lap_times, slot).t[j];
    if (*lap < ARRAY_AT(best_lap, slot))
        ARRAY_AT(best_lap, slot) = *lap;
    ARRAY_AT(lap_index, slot) = (u8)(idx + 1);
}

/* ---- race_split_time ---------------------------------------- */
void race_split_time(s32 slot, f32 t)
{
    ARRAY_AT(laptime_timer, slot) = 6.0f;
    ARRAY_AT(split_time, slot) = t - ARRAY_AT(split_last, slot);
    ARRAY_AT(split_last, slot) = t;
    format_split_time(t, slot);
}

/* ---- race_passed_checkpoint --------------------------
 * `car` crossed the plane of its next checkpoint at race time t. */
/* ---- own_calls (NEW, the online version) --------------------------------
 * The announcer's calls of a human's laps, finish and lead are the calls of the players at this machine's speakers. The original's are its
 * local players' (a split screen shares them: laps_left is the race's fewest laps to go, lead_flag player 0's lead). Every peer of an online
 * match simulates every human's car, so there only the car this machine watches makes them (race_seats.h race_car_sounds_own): its finish
 * place, its own laps to go and the lead call of its own first place. The simulation's state (laps_left, lead_flag, lead_time) stays as
 * the original keeps it; the watched car's lead state is the view's own (own_lead, a view region: race_own_lead_region). */
static struct {
    s8 flag;
    f32 time;
} own_lead;

void race_own_lead_region(const void **p, size_t *n)
{
    *p = &own_lead;
    *n = sizeof own_lead;
}

/* the watched car started a lap with `left` laps to go: the final lap's call, or the laps-to-go banner as the original's */
static void own_laps_call(s32 slot, s32 left)
{
    if (left == 1) {
        if (sfx_enable.enabled) call_sfx(0x4A, slot, 1, 1);   /* final lap */
    } else if (left > 1) {
        call_hud_message(0, 2.0f, 1, 0, 2, left + 0x4F, 0x50);   /* N laps to go */
    }
}

/* the watched car's "first place" call, as the original's for player 0 (race_check_checkpoints) */
static void own_lead_call(void)
{
    s32 me = race_view_car(0);

    if (own_lead.time != 0.0f && (3.0f < timer_sec - own_lead.time || timer_sec < own_lead.time))
        own_lead.time = 0.0f;
    if (!race_view_has_driver(0) || ARRAY_AT(game_car, me).place != 0 || (gstate & GSTATE_NO_LAPS)) {
        own_lead.flag = 0;
        return;
    }
    if (own_lead.flag == 0 && own_lead.time == 0.0f) {
        own_lead.time = timer_sec;
        if (sfx_enable.enabled) call_sfx(0x10, me, 1, 1);
    }
    own_lead.flag = 1;
}

void race_passed_checkpoint(Car *car, f32 t)
{
    s16 last, slot;
    s32 lapped = 0;
    const SlotStatus *ent;

    car->last_cp = car->next_cp;
    last = car->last_cp;
    slot = car->slot;
    car->next_cp = (s16)(last + 1 == cp_hdr.count ? cp_hdr.loop_checkpoint : last + 1);
    if (cp_hdr.finish_checkpoint == last && car->laparmed != 0 &&
        game_mode != GAME_MODE_NO_RACE && !(gstate & GSTATE_NO_LAPS)) {
        lapped = 1;
        car->laps = (s8)(car->laps + 1);
    }
    if (car->laparmed == 0 &&
        cp_hdr.arming_checkpoint == car->last_cp)
        car->laparmed = 1;

    ent = &ARRAY_AT(slots, slot);
    if (ent->kind == KIND_LOCAL_HUMAN) {         /* local human player */
        s16 fin = cp_hdr.finish_checkpoint;
        s8 v;

        if (fin == car->last_cp && !(gstate & GSTATE_NO_LAPS)) {
            race_split_time(slot, t);
            fin = cp_hdr.finish_checkpoint;
        }
        v = fin == car->next_cp;
        if (v) v = total_laps == car->laps + 1;
        final_lap = v;
    }
    if (!lapped) return;

    race_lap_time_record(car->slot, t);
    if (total_laps == car->laps &&
        ARRAY_AT(game_car, slot).place_locked == 0)
        race_finish_place(car->slot, t);

    if (ent->kind != KIND_LOCAL_HUMAN) return;
    if (game_mode == GAME_MODE_REPLAY && slot != 0) return;
    {
        s16 total = total_laps;
        s32 left = total - car->laps;
        s8 old = laps_left;
        s8 now;

        laps_left = (s8)(old < left ? old : left);
        if (total == car->laps) {
            CarData *rec = &ARRAY_AT(game_car, slot);

            if (rec->place_locked != -1) {
                s32 snd;

                ARRAY_AT(finished, slot).controller = 1;
                ARRAY_AT(finish_cam, slot).circle_clock = timer_sec;
                switch (rec->place) {
                case 0:  snd = 0x40; break;
                case 1:  snd = 0x44; break;
                case 2:  snd = 0x43; break;
                default: snd = 0x41; break;
                }
                if (sfx_enable.enabled && race_car_sounds_own(slot)) call_sfx(snd, slot, 1, 1);   /* NEW (online): own_calls */
                rec->pl_active = 1;
                rec->collidable = 1;
                rec->collide_count = (s8)((u8)rec->collide_count | 1);
                rec->collide_time = 0.0f;
                car->done_a = 1;
                car->done_b = 1;
                car->flags = car->flags & ~8u;
                return;
            }
        }
        now = laps_left;
        if (race_view_is_set()) {   /* NEW (online): the laps of the car this machine watches, not the race's fewest (own_calls) */
            if (race_car_sounds_own(slot)) own_laps_call(slot, left);
            return;
        }
        if (old == now) return;
        if (now == 1) {
            if (sfx_enable.enabled) call_sfx(0x4A, slot, 1, 1);   /* final lap */
        } else {
            call_hud_message(0, 2.0f, 1, 0, 2, now + 0x4F, 0x50);       /* N laps to go */
        }
    }
}

/* ---- race_check_checkpoints --------------------------
 * Per tick: odometer, checkpoint plane crossing (radius test in x/z, crossing
 * time interpolated inside the tick), then distance/placing and the "you are
 * in first place" call for the local player. */
void race_check_checkpoints(void)
{
    s16 i;

    for (i = 0; i < track_state_block.nslots; i++) {
        CarData *rec = &ARRAY_AT(game_car, i);
        prev_pos_t *prev = &ARRAY_AT(prev_pos, i);
        f32 d[3];
        u8 st;

        d[0] = rec->pos[0] - prev->x;
        d[1] = rec->pos[1] - prev->y;
        d[2] = rec->pos[2] - prev->z;
        rec->odo = rec->odo + race_vec_mag(d);
        prev->x = rec->pos[0];
        prev->y = rec->pos[1];
        prev->z = rec->pos[2];

        st = ARRAY_AT(slots, i).kind;
        if (!(st == 0 || st == KIND_LOCAL_HUMAN)) continue;
        if (rec->clear != 0) continue;
        {
            Car *car = &ARRAY_AT(cars, i);
            const Checkpoint *cp;
            f32 dx, dy, dz, dot;
            s8 side;

            if (car->respawn != -1) continue;
            cp = &ARRAY_AT(checkpoints, car->next_cp);
            dx = rec->pos[0] - cp->pos[0];
            dy = rec->pos[1] - cp->pos[1];
            dz = rec->pos[2] - cp->pos[2];
            {
                f32 a = dx * cp->normal[0];
                f32 b = dy * cp->normal[1];
                f32 ab = a + b;
                f32 c = cp->normal[2] * dz;

                dot = c + ab;
            }
            side = dot < 0.0f ? -1 : 1;
            if (car->cp_side != side) {
                f32 r2;

                car->cp_side = side;
                r2 = dx * dx + dz * dz;
                if (r2 < (f32)cp->radius2) {
                    f32 frac = dot / (dot - ARRAY_AT(prev_dot, i));
                    f32 t = rec->time - tick_dt * frac;

                    race_passed_checkpoint(car, t);
                }
            }
            ARRAY_AT(prev_dot, i) = dot;
        }
    }

    if (game_mode == GAME_MODE_NO_RACE) return;
    call_distance_update();
    race_rank_update();

    {
        f32 lead = lead_time;

        if (lead != 0.0f && 3.0f < timer_sec - lead)
            lead_time = 0.0f;
    }
    if (race_view_is_set()) own_lead_call();   /* NEW (online): the lead call of the car this machine watches (own_calls) */
    if (local_player_count != 1) { lead_flag = 0; return; }
    {
        u8 me = players[0].car_slot;

        if (ARRAY_AT(game_car, me).place != 0 || (gstate & GSTATE_NO_LAPS)) {
            lead_flag = 0;
            return;
        }
        if (lead_flag == 0 && lead_time == 0.0f) {
            lead_time = timer_sec;
            if (sfx_enable.enabled && !race_view_is_set()) call_sfx(0x10, me, 1, 1);
        }
        lead_flag = 1;
    }
}

/* ===========================================================================
 * Race distance (race_distance_update and helpers)
 * ========================================================================= */

/* vec3_normalize_safe: normalize in place, returns the length */
f32 race_vec_normalize(f32 v[3])
{
    f32 xy = v[0] * v[0] + v[1] * v[1];
    f32 len = sqrtf(v[2] * v[2] + xy);
    if (len == 0.0f) {
        v[0] = 1.0f; v[1] = 0.0f; v[2] = 0.0f;
        return len;
    }
    {
        f32 inv = 1.0f / len;
        v[0] = v[0] * inv; v[1] = v[1] * inv; v[2] = v[2] * inv;
    }
    return len;
}

/* a node of the main road */
static const RoadPoint *road_node(s32 i) { return &ARRAY_AT(route_pts->pts, i); }
static const RoadBranch *road_branch(s32 b) { return &ARRAY_AT(road_graph.branches->b, b); }
static s16 cp_node(s32 c)    { return ARRAY_AT(checkpoints, c).node; }

/* horizontal length of one road step a -> b (dy forced to 0 in the ROM) */
static f32 road_step(s32 a, s32 b)
{
    const RoadPoint *na = road_node(a), *nb = road_node(b);
    f32 dx = (f32)(nb->x - na->x);
    f32 dy = 0.0f;
    f32 dz = (f32)(nb->z - na->z);
    f32 zz = dz * dz;
    f32 xy = dx * dx + dy * dy;
    return sqrtf(zz + xy);
}

/* ---- road length from node `from` to node `to` ---------------------------------------- */
f32 race_road_length(s32 from, s32 to)
{
    s32 end, i, nxt;
    f32 sum = 0.0f;
    if (to < from && to < cp_node(cp_hdr.loop_checkpoint))
        return -1.0f;
    end = to < from ? (s32)map_net : to;
    for (i = from; i < end; i++) {
        race_road_next(-1, i, NULL, &nxt);
        sum += road_step(i, nxt);
    }
    if (end != to) {
        for (i = cp_node(cp_hdr.loop_checkpoint); i < to; i++) {
            race_road_next(-1, i, NULL, &nxt);
            sum += road_step(i, nxt);
        }
    }
    return sum;
}

/* squared distance from integer car position p[] to a road node */
static f32 node_d2(const RoadPoint *node, const s16 p[3])
{
    f32 dx = (f32)(node->x - p[0]);
    f32 dy = (f32)(node->y - p[1]);
    f32 dz = (f32)(node->z - p[2]);
    f32 xy = dx * dx + dy * dy;
    return xy + dz * dz;
}

/* ---- race_distance_update ----------------------------
 * For each tracked, unfinished car: find the nearest road node (5 nodes
 * ahead of the last one first; widen to the current branch, the current
 * checkpoint segment, every branch, then the whole road only while the best
 * squared distance stays above the thresholds), accept it only if it lies in
 * the car's current checkpoint segment, then
 *   distance = completed laps + checkpoint segments passed this lap
 *            + road length from the last checkpoint's node to the node
 *            + projection of the car onto the node's direction (x/z). */
void race_distance_update(void)
{
    const f32 near_limit = near2;
    const f32 branch_limit = branch2;
    s16 ci;
    for (ci = 0; ci < num_cars; ci++) {
        s16 slot = ARRAY_AT(cars, ci).slot;
        Car *car = &ARRAY_AT(cars, slot);           /* car indexed by slot */
        CarData *rec;
        s16 p[3];
        f32 best2, along;
        s32 best = 0, bbr = -1, cur, k;
        if (!race_car_tracked(slot)) continue;
        rec = &ARRAY_AT(game_car, slot);
        if (rec->place_locked == 1) continue;

        p[0] = (s16)(s32)car->RWR[0];
        p[1] = (s16)(s32)car->RWR[1];
        p[2] = (s16)(s32)car->RWR[2];
        best2 = huge;

        cur = rec->mainnode;
        for (k = 0; k < 5; k++) {                 /* 5 nodes ahead on main road */
            f32 d2 = node_d2(road_node(cur), p);
            if (d2 < best2) { best2 = d2; best = cur; }
            race_road_next(-1, cur, NULL, &cur);
        }
        if (near_limit < best2) {
            s32 b = rec->branch;
            if (b >= 0) {                         /* along the current branch */
                s32 n = rec->node;
                s32 cnt = road_branch(b)->num;
                s32 lim = cnt - n < 6 ? (s16)cnt : (s16)(n + 5);
                for (k = n; k < lim; k++) {
                    const RoadPoint *node = &road_branch(rec->branch)->pts[k];
                    f32 d2 = node_d2(node, p);
                    if (d2 < best2) { best = k; bbr = rec->branch; best2 = d2; }
                }
            } else if (rec->node != rec->mainnode) {
                cur = rec->node;                  /* 5 nodes from the last nearest */
                for (k = 0; k < 5; k++) {
                    f32 d2 = node_d2(road_node(cur), p);
                    if (d2 < best2) { best2 = d2; best = cur; bbr = -1; }
                    race_road_next(-1, cur, NULL, &cur);
                }
            }
        }
        if (far2 < best2) {
            s16 nc = car->next_cp, lc = car->last_cp;
            s32 s1 = nc < lc ? (s16)map_net : cp_node(nc);
            s32 s0 = cp_node(lc);
            for (; s0 < s1; s0++) {               /* current checkpoint segment */
                f32 d2 = node_d2(road_node(s0), p);
                if (d2 < best2) {
                    best2 = d2; best = s0; bbr = -1;
                    if (d2 <= near_limit) break;
                }
            }
            if (s1 == s0) {
                s32 nb = road_graph.branch_count, a;
                for (a = 0; a < nb; a++) {        /* every branch */
                    const RoadBranch *br = road_branch(a);
                    s32 n, j;
                    if (br->type == BODY_SECTIONS) continue;
                    n = br->num;
                    for (j = 0; j < n; j++) {
                        f32 d2 = node_d2(&br->pts[j], p);
                        if (d2 < best2) {
                            best2 = d2; best = j; bbr = a;
                            if (d2 <= branch_limit) break;
                        }
                    }
                    if (j < n) break;
                }
                if (a == nb) {                    /* whole main road, wrapping */
                    s32 s = rec->mainnode;
                    for (;;) {
                        f32 d2 = node_d2(road_node(s), p);
                        if (d2 < best2) {
                            best2 = d2; best = s; bbr = -1;
                            if (d2 <= near_limit) break;
                        }
                        s++;
                        if (!(s < (s32)map_net)) s = 0;
                        if (s == rec->mainnode) break;
                    }
                }
            }
        }
        rec->branch = (s16)bbr;
        rec->node = (s16)best;
        if (lost2 < best2) continue;
        if (bbr >= 0) call_branch_remap(bbr, best, &bbr, &best);

        {
            s16 lc = car->last_cp, nc;
            s32 lim;
            if (best < cp_node(lc)) continue;
            nc = car->next_cp;
            lim = nc < lc ? (s32)map_net : cp_node(nc);
            if (!(best < lim)) continue;
        }
        rec->mainnode = (s16)best;
        if (rec->branch >= 0) {
            along = 0.0f;
        } else {
            s32 nxt;
            f32 dir[3], rx, rz;
            const RoadPoint *na, *nb;
            race_road_next(-1, best, NULL, &nxt);
            na = road_node(nxt); nb = road_node(best);
            /* the ROM also forms dir[1] = dy (overwritten with 0 before the
             * normalize) and rel[1] = car y - node y (never read): not
             * observable, so not written here. */
            dir[0] = (f32)(na->x - nb->x);
            dir[1] = 0.0f;
            dir[2] = (f32)(na->z - nb->z);
            race_vec_normalize(dir);
            rx = car->RWR[0] - (f32)nb->x;
            rz = car->RWR[2] - (f32)nb->z;
            {
                f32 zz = dir[2] * rz;
                f32 xx = rx * dir[0];
                along = zz + xx;
            }
        }
        rec->distance = 0.0f;
        {
            s32 laps = car->laps, j, v0;
            if (laps > 0) {
                f32 lapd = (f32)(laps - 1) * lap_length;
                f32 add = lap1_length + lapd;
                s16 lc = car->last_cp;
                s16 fin = cp_hdr.finish_checkpoint;
                rec->distance = rec->distance + add;
                v0 = lc < fin ? cp_hdr.count : lc;
                for (j = fin; j < v0; j++)
                    rec->distance = rec->distance + ARRAY_AT(checkpoints, j).seglen;
                if (v0 != car->last_cp) {
                    for (j = cp_hdr.loop_checkpoint; j < car->last_cp; j++)
                        rec->distance = rec->distance + ARRAY_AT(checkpoints, j).seglen;
                }
            } else {
                for (j = 0; j < car->last_cp; j++)
                    rec->distance = rec->distance + ARRAY_AT(checkpoints, j).seglen;
            }
        }
        {
            f32 rl = race_road_length(cp_node(car->last_cp), best);
            rec->distance = rec->distance + rl;
            rec->distance = rec->distance + along;
        }
    }
}

/* ===========================================================================
 * Race start / clock
 * ========================================================================= */

/* ---- race_record_init ---------------------------------
 *   the nav point = 0xFFFF (half 0, switch flag -1); nav along / across = 0.0;
 *   nav_switch_time = race clock; AI cars (kind 1) take a round-robin
 *   0..3 value into both halves of the route word, others get the upper half 0;
 *   lap counting is armed at once when the arming checkpoint is 0;
 *   road search restarts from node 0 on the main road. */
void pp_race_record_init(Car *car, CarData *rec);

void pp_race_record_init(Car *car, CarData *rec)
{
    rec->nav_point = 0xFFFF;
    rec->nav_along = 0.0f;
    rec->nav_across = 0.0f;
    rec->nav_switch_time = race_clock;
    if (car->kind == 1) {
        s32 v = drone_route_cursor.next_drone_route;                      /* the round-robin counter of the AI cars */

        rec->route = (s32)(((u32)(u16)v << 16) | (u16)v);
        v++;
        drone_route_cursor.next_drone_route = v < 4 ? v : 0;
    } else {
        rec->route = (s32)((u32)rec->route & 0xFFFFu);
    }
    if (cp_hdr.arming_checkpoint == 0)
        car->laparmed = 1;
    rec->branch = -1;
    rec->node = 0;
    rec->mainnode = 0;
}

/* ---- race clock fragment of race_sim_step ----------------------------------- */
void race_clock_tick(void)
{
    s32 n;
    if (running == 0) return;
    n = framecount + 1;
    framecount = n;
    race_clock = (f32)n * tick_len;
}

