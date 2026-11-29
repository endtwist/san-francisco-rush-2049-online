/*
 * race_seats.c -- the match's seat counts (NEW, not original behaviour; race_seats.h).
 */
#include "race/race_seats.h"
#include "native/types.h"
#include "native/layout.h"
#include "render/car_native.h"
#include "native/array_bounds.h"
#include "native/array_idx.h"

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
    return seat_match.autopilot > 0 && slot < num_humans && slot >= num_humans - seat_match.autopilot;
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
    s32 humans = seat_match.humans < RACE_SEATS ? seat_match.humans : RACE_SEATS;

    /* the match's humans are in the sim (race_seat_humans_apply): the local ones are its local views; before that (the menus) every human
     * is a local player */
    if (humans > 0 && num_humans == humans)
        return race_local_views(num_humans);
    return num_humans;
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

s32 ai_schedule_multi_human_rows(void)
{
    return race_car_limit() > ORIGINAL_RACE_CARS ? 0 : AI_ROWS_ORIGINAL;
}

s16 ai_schedule_entry(s32 row, s32 col)
{
    /* a race of the original's six cars reads the original's table, rows 7 .. 11 included (a battle's row is one of them) */
    if (race_car_limit() > ORIGINAL_RACE_CARS && row >= AI_ROWS_ORIGINAL && row < AI_ROWS_ORIGINAL + AI_ROWS_SEATS && (u32)col < AI_ROW_COLUMNS)
        return ai_schedule_seats[row - AI_ROWS_ORIGINAL][col];
    return ARRAY_AT(ai_schedule, row * 3 + col);
}


s32 battle_score_side(void)
{
    return race_car_limit() > ORIGINAL_RACE_CARS ? RACE_SEATS : ORIGINAL_PORTS;
}

s8 *battle_score_cell(s32 a, s32 b)
{
    return &ARRAY_AT(score_grid, a * battle_score_side() + b);
}
