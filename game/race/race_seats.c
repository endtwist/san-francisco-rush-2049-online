/*
 * race_seats.c -- the match's seat counts (NEW, not original behaviour; race_seats.h).
 */
#include "race/race_seats.h"
#include "native/types.h"
#include "native/layout.h"
#include "render/car_native.h"
#include "native/array_bounds.h"
#include "native/track_b6.h"   /* route_count, route_list_point: the AI paths */

SeatMatch seat_match;

#define SEAT_ROWS (RACE_SEATS - ORIGINAL_RACE_CARS)   /* the seats past the original's six cars */

s32 race_car_limit(void)
{
    if (seat_match.cars > 0)
        return seat_match.cars < RACE_SEATS ? seat_match.cars : RACE_SEATS;
    return ORIGINAL_RACE_CARS;
}

s32 race_car_slots(void)
{
    return race_car_limit() > ORIGINAL_RACE_CARS ? RACE_SEATS : ORIGINAL_RACE_CARS;
}

int race_seat_autopilot(s32 slot)
{
    if (race_seat_drone_driven(slot))
        return 1;
    return seat_match.autopilot > 0 && slot < num_humans && slot >= num_humans - seat_match.autopilot;
}

/* ---- mid-race takeover (race_seats.h) ---- */
#define CAR_OWNER_INPUT 2    /* Car.kind of a human's car */
#define AI_PATHS 4
#define GSTATE_RACE_RUNNING 0x00600000u   /* pre-GO and racing: the cars and the AI lists exist */

void pp_ai_path_search(s32 flag, Car *car, CarData *nav);

static u32 car_bit(s32 car) { return (u32)car < RACE_SEATS ? 1u << car : 0u; }

int race_seat_drone_driven(s32 car) { return (seat_match.drone_cars & car_bit(car)) != 0; }

void race_seat_drone_request(s32 car, int on)
{
    if (on)
        seat_match.drone_request |= car_bit(car);
    else
        seat_match.drone_request &= ~car_bit(car);
}

/* the player record whose car is `car`, or NULL */


static s16 rr_total(void) { return (s16)((u32)rr_count >> 16); }
static void rr_total_set(s16 n) { rr_count = (s32)(((u32)rr_count & 0xFFFFu) | ((u32)(u16)n << 16)); }

/* removes car from a list of s16 car indices of length *n; returns its index, or -1 */
static s32 list_remove(s16 *list, s32 n, s32 car)
{
    s32 k, at = -1;

    for (k = 0; k < n; k++)
        if (list[k] == car) {
            at = k;
            break;
        }
    if (at < 0)
        return -1;
    for (k = at; k + 1 < n; k++)
        list[k] = list[k + 1];
    return at;
}

/* the navigation record of a car that was driven by a human: on the car's path, at the path point nearest to the car (every point is scanned: the
 * point a human's record holds is the start's), then the segment from the path search */
static void drone_navigation_init(Car *car, CarData *nav)
{
    s32 path = (s16)((u32)nav->route >> 16);
    s32 i, n, best = 0;
    f32 best_d = -1.0f;

    if (path < 0 || path >= AI_PATHS) {
        path = car->slot & (AI_PATHS - 1);
        nav->route = (s32)(((u32)(u16)path << 16) | (u16)path);
    }
    n = route_count(path);
    for (i = 0; i < n; i++) {
        const NlRoutePt8 *pt = route_list_point(path, i);
        f32 dx = (f32)pt->x - car->reckonRWR[0], dy = (f32)pt->y - car->reckonRWR[1], dz = (f32)pt->z - car->reckonRWR[2];
        f32 d = dx * dx + dy * dy + dz * dz;

        if (best_d < 0.0f || d < best_d) {
            best_d = d;
            best = i;
        }
    }
    nav->nav_point = (s32)(((u32)(u16)best << 16) | ((u32)nav->nav_point & 0xFFFFu));
    nav->nav_switch_flag = -1;
    nav->nav_along = 0.0f;
    nav->nav_across = 0.0f;
    nav->nav_switch_time = race_clock;
    pp_ai_path_search(0, car, nav);
}

static void drone_take(s32 slot)
{
    Car *car = &cars[slot];
    CarData *rec = &game_car[slot];
    s16 n;

    car->s7CA = 1;
    car->autotrans = 1;   /* the AI does not shift: the automatic gearbox, as every drone's */
    car->drone_scale = 1.0f;   /* no catch-up for a human seat's car (drone_catchup.c) */
    car->time_boost = 1.0f;
    drone_navigation_init(car, rec);
    n = rr_total();
    if (n < RACE_SEATS) {
        rr_list[n] = (s16)slot;
        rr_total_set((s16)(n + 1));
    }
    if (ai_count < RACE_SEATS) {
        ai_list[ai_count].car_index = (s16)slot;
        ai_count = (s16)(ai_count + 1);
        track_state_block.sched_row = (s16)(track_state_block.sched_row + 1);   /* one more AI car from the next cycle of the schedule */
    }
    seat_match.drone_cars |= car_bit(slot);
}

static void drone_give_back(s32 slot)
{
    Car *car = &cars[slot];
    const PlayerRec *player = game_car[slot].pl_input;
    s32 k, at;

    seat_match.drone_cars &= ~car_bit(slot);
    car->s7CA = 0;
    car->drone_scale = 1.0f;
    car->time_boost = 1.0f;
    if (player != NULL) {
        car->transmission_type = (s8)player->active;   /* the player's gearbox again (race_init) */
        car->autotrans = (s8)((car->transmission_type & 1) ^ 1);
    }
    if (list_remove(rr_list, rr_total(), slot) >= 0)
        rr_total_set((s16)(rr_total() - 1));
    at = -1;
    for (k = 0; k < ai_count; k++)
        if (ai_list[k].car_index == slot) {
            at = k;
            break;
        }
    if (at >= 0) {
        for (k = at; k + 1 < ai_count; k++)
            ai_list[k].car_index = ai_list[k + 1].car_index;
        ai_count = (s16)(ai_count - 1);
        if (at < track_state_block.ai_cursor)
            track_state_block.ai_cursor = (s16)(track_state_block.ai_cursor - 1);
        if (track_state_block.ai_cursor >= ai_count)
            track_state_block.ai_cursor = 0;
        track_state_block.sched_row = (s16)(track_state_block.sched_row - 1);
    }
}

void race_seat_drones_update(void)
{
    u32 change = seat_match.drone_request ^ seat_match.drone_cars;
    s32 slot;

    if (change == 0 || !(gstate & GSTATE_RACE_RUNNING))
        return;
    for (slot = 0; slot < RACE_SEATS; slot++) {
        if (!(change & car_bit(slot)))
            continue;
        if (seat_match.drone_request & car_bit(slot)) {
            if (game_car[slot].pl_input != NULL && cars[slot].kind == CAR_OWNER_INPUT && cars[slot].in_game)
                drone_take(slot);
            else
                seat_match.drone_request &= ~car_bit(slot);   /* not a human's car in the race: nothing to take over */
        } else {
            drone_give_back(slot);
        }
    }
}

void race_seat_humans_apply(void)
{
    s32 humans = seat_match.humans < RACE_SEATS ? seat_match.humans : RACE_SEATS;
    s32 p;

    if (humans <= 0 || humans == num_humans)
        return;
    for (p = num_humans; p < humans; p++) {
        players[p] = players[num_humans > 0 ? num_humans - 1 : 0];
        players[p].port = (u8)p;
        players[p].car_slot = (u8)p;
    }
    num_humans = (s16)humans;
}

s32 race_seat_setup_player(s32 player)
{
    return player < ORIGINAL_PORTS ? player : 0;
}

s32 race_local_views(s32 humans)
{
    if (seat_match.local > 0 && seat_match.local < humans)
        return seat_match.local;
    return humans;
}

s32 race_local_humans(void)
{
    return race_local_views(num_humans);
}

#define CAR_PARTICLES 4   /* the records of a car's explosion pool (car_particles_<k>) */

static CarSlot car_slots_seats[SEAT_ROWS][CAR_SLOT_COUNT];
static CarParticle car_particles_seats[SEAT_ROWS][CAR_PARTICLES];
static int seat_rows_ready;

static void seat_rows_init(void)
{
    if (seat_rows_ready)
        return;
    seat_rows_ready = 1;
    seat_run_add(car_slots_seats, SEAT_ROWS * CAR_SLOT_COUNT, SID_CarSlot, sizeof(CarSlot), layout_structs[SID_CarSlot].n64_size, "car_slots_seats");
    seat_run_add(car_particles_seats, SEAT_ROWS * CAR_PARTICLES, SID_CarParticle, sizeof(CarParticle), layout_structs[SID_CarParticle].n64_size,
                 "car_particles_seats");
}

CarSlot *car_slots_seat_row(s32 car)
{
    seat_rows_init();
    return car_slots_seats[car - ORIGINAL_RACE_CARS];
}

CarParticle *car_particles_seat_row(s32 car)
{
    seat_rows_init();
    return car_particles_seats[car - ORIGINAL_RACE_CARS];
}

/* NEW content (not in the original): the start grid of the seats past 6. The original's race grid (grid_ofs rows 0 .. 5) is pairs of cars 20 units
 * apart, x 0 / 17 and -8.5 / 8.5 in turn: (0, 0) (17, 0) (-8.5, -20) (8.5, -20) (0, -40) (17, -40); places 6 .. 15 continue the pairs. The
 * original's arena rows (6 .. 11, slots 0 .. 5) are -3.4 3.4 -23.8 -17 -10.2 10.2 sideways (odd multiples of 3.4: -1 1 -7 -5 -3 3); slots
 * 6 .. 15 take the next odd multiples, 5 7 -9 9 -11 11 -13 13 -15 15. */
static const grid_ofs_t race_grid_seats[SEAT_ROWS] = {
    { -8.5f, 0.0f, -60.0f }, { 8.5f, 0.0f, -60.0f },
    { 0.0f, 0.0f, -80.0f }, { 17.0f, 0.0f, -80.0f },
    { -8.5f, 0.0f, -100.0f }, { 8.5f, 0.0f, -100.0f },
    { 0.0f, 0.0f, -120.0f }, { 17.0f, 0.0f, -120.0f },
    { -8.5f, 0.0f, -140.0f }, { 8.5f, 0.0f, -140.0f },
};
static const grid_ofs_t arena_grid_seats[SEAT_ROWS] = {
    { 17.0f, 0.0f, 0.0f }, { 23.8f, 0.0f, 0.0f },
    { -30.6f, 0.0f, 0.0f }, { 30.6f, 0.0f, 0.0f },
    { -37.4f, 0.0f, 0.0f }, { 37.4f, 0.0f, 0.0f },
    { -44.2f, 0.0f, 0.0f }, { 44.2f, 0.0f, 0.0f },
    { -51.0f, 0.0f, 0.0f }, { 51.0f, 0.0f, 0.0f },
};
#define GRID_ROW_RACE_SEATS GRID_ROWS_ORIGINAL                 /* rows 12 .. 21: race places 6 .. 15 */
#define GRID_ROW_ARENA_SEATS (GRID_ROWS_ORIGINAL + SEAT_ROWS)   /* rows 22 .. 31: arena slots 6 .. 15 */

s32 grid_row_race(s32 place)
{
    return place < ORIGINAL_RACE_CARS ? place : GRID_ROW_RACE_SEATS + place - ORIGINAL_RACE_CARS;
}

s32 grid_row_arena(s32 slot)
{
    return slot < ORIGINAL_RACE_CARS ? slot + ORIGINAL_RACE_CARS : GRID_ROW_ARENA_SEATS + slot - ORIGINAL_RACE_CARS;
}

int grid_row_is_race_seat(s32 row)
{
    return row >= GRID_ROW_RACE_SEATS && row < GRID_ROW_ARENA_SEATS;
}

const grid_ofs_t *grid_row(s32 row)
{
    if ((u32)row < GRID_ROWS_ORIGINAL)
        return &grid_ofs[row];
    if (grid_row_is_race_seat(row))
        return &race_grid_seats[row - GRID_ROW_RACE_SEATS];
    if (row >= GRID_ROW_ARENA_SEATS && row < GRID_ROW_ARENA_SEATS + SEAT_ROWS)
        return &arena_grid_seats[row - GRID_ROW_ARENA_SEATS];
    return &ARRAY_AT(grid_ofs, row);   /* past every row: what the original's address names (overrun.h) */
}

/* NEW content (not in the original): the AI round-robin rows of 7 .. 16 AI cars. The original's rows 0 .. 6 spread the count over the fewest ticks
 * with at most 3 a tick, the larger shares first (4: 2 2, 5: 3 2, 6: 3 3); these do the same. */
#define AI_ROWS_ORIGINAL 7
#define AI_ROW_COLUMNS 7
#define AI_ROWS_SEATS (RACE_SEATS + 1 - AI_ROWS_ORIGINAL)   /* rows 7 .. 16: every car of a 16-car match may be an AI car */
static const s16 ai_schedule_seats[AI_ROWS_SEATS][AI_ROW_COLUMNS] = {
    { 3, 2, 2, -1, -1, -1, -1 },   /*  7 */
    { 3, 3, 2, -1, -1, -1, -1 },   /*  8 */
    { 3, 3, 3, -1, -1, -1, -1 },   /*  9 */
    { 3, 3, 2, 2, -1, -1, -1 },    /* 10 */
    { 3, 3, 3, 2, -1, -1, -1 },    /* 11 */
    { 3, 3, 3, 3, -1, -1, -1 },    /* 12 */
    { 3, 3, 3, 2, 2, -1, -1 },     /* 13 */
    { 3, 3, 3, 3, 2, -1, -1 },     /* 14 */
    { 3, 3, 3, 3, 3, -1, -1 },     /* 15 */
    { 3, 3, 3, 3, 2, 2, -1 },      /* 16 */
};

/* NEW content: the row of five AI cars with two or more humans (row 7 + 5), which the original never needs (a six-car race of two humans has
 * four drones); a human seat taken over by the AI makes it (race_seat_drone_request). The rule of rows 7 .. 11: at most two a tick. */
#define AI_ROW_TWO_HUMANS_FIVE 12
static const s16 ai_schedule_two_humans_five[] = { 2, 2, 1, -1 };

s32 ai_schedule_multi_human_rows(void)
{
    return race_car_limit() > ORIGINAL_RACE_CARS ? 0 : AI_ROWS_ORIGINAL;
}

s16 ai_schedule_entry(s32 row, s32 col)
{
    if (race_car_limit() <= ORIGINAL_RACE_CARS && row == AI_ROW_TWO_HUMANS_FIVE && (u32)col < 4)
        return ai_schedule_two_humans_five[col];
    if (race_car_limit() > ORIGINAL_RACE_CARS && row >= AI_ROWS_ORIGINAL + AI_ROWS_SEATS)
        row = AI_ROWS_ORIGINAL + AI_ROWS_SEATS - 1;   /* past the 16-car row (two humans' offset with every car an AI's): the 16-car row */
    /* a race of the original's six cars reads the original's table, rows 7 .. 11 included (a battle's row is one of them) */
    if (race_car_limit() > ORIGINAL_RACE_CARS && row >= AI_ROWS_ORIGINAL && row < AI_ROWS_ORIGINAL + AI_ROWS_SEATS && (u32)col < AI_ROW_COLUMNS)
        return ai_schedule_seats[row - AI_ROWS_ORIGINAL][col];
    return ARRAY_AT(ai_schedule, row * 3 + col);
}
