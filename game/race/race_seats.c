/*
 * race_seats.c -- the match's seat counts (NEW, not original behaviour; race_seats.h).
 */
#include "race/race_seats.h"
#include <stdio.h>
#include "native/types.h"
#include "native/profile_types.h"
#include "native/layout.h"
#include "render/car_native.h"
#include "native/array_bounds.h"
#include "native/track_b6.h"   /* route_count, route_list_point: the AI paths */
#include "native/array_idx.h"

SeatMatch seat_match;
SeatSetup seat_setup[RACE_SEATS];

const SeatSetup *race_seat_setup(s32 player)
{
    if ((u32)player < RACE_SEATS && seat_setup[player].set)
        return &seat_setup[player];
    return NULL;
}

const u8 *race_seat_name(s32 player)
{
    const SeatSetup *setup = race_seat_setup(player);

    if (setup != NULL)
        return setup->name;
    return ARRAY_AT(players, player).profile->slot->name;
}

#define CAR_BODIES 13   /* one byte per car body in each per-player part row */

s32 race_seat_wing(s32 slot, s32 type)
{
    const SeatSetup *setup = race_seat_setup(slot);

    if (setup != NULL)
        return setup->wing;
    if (slot >= ORIGINAL_RACE_CARS)
        return ARRAY_AT(car_param_idx.v, type);   /* a seat past six without a setup: the default row */
    return ARRAY_AT(car_param_idx.v, CAR_BODIES + slot * CAR_BODIES + type);
}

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
#define GAME_MODE_STUNT_ARENA 4      /* game_mode values without drones */
#define GAME_MODE_OBSTACLE_ARENA 5
#define GAME_MODE_BATTLE_ARENA 6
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
            /* a race's or circuit's human car only: battle, stunt and obstacle arenas have no AI path for a drone (the host parks those seats) */
            if (game_mode != GAME_MODE_STUNT_ARENA && game_mode != GAME_MODE_OBSTACLE_ARENA && game_mode != GAME_MODE_BATTLE_ARENA &&
                game_car[slot].pl_input != NULL && cars[slot].kind == CAR_OWNER_INPUT && cars[slot].in_game)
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

    if (humans > 0 && humans != num_humans) {
        for (p = num_humans; p < humans; p++) {
            players[p] = players[num_humans > 0 ? num_humans - 1 : 0];
            players[p].port = (u8)p;
            players[p].car_slot = (u8)p;
        }
        num_humans = (s16)humans;
    }
    for (p = 0; p < num_humans; p++) {   /* the remote seats' own car and gearbox (race_seats.h SeatSetup) */
        const SeatSetup *setup = race_seat_setup(p);

        if (setup == NULL)
            continue;
        ARRAY_AT(slots, p).model = (u8)setup->model;
        players[p].active = (s8)setup->transmission;
    }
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

/* this machine's view: the player of the view seat, and the car a spectator watches instead (race_view_car_set); a view region
 * (race_view_seat_region) */
static struct {
    s32 player;
    s32 car;
    u8 sounds_own[RACE_SEATS];   /* race_car_sounds_latch: 0 not latched, 1 a drone's sounds, 2 this machine's own */
} view_seat = { -1, -1, { 0 } };

void race_view_seat_set(s32 player)
{
    view_seat.player = player >= 0 && player < RACE_SEATS ? player : -1;
}

void race_view_car_set(s32 car)
{
    view_seat.car = car >= 0 && car < RACE_SEATS ? car : -1;
}

s32 race_view_watched_car(void)
{
    return view_seat.car;
}

/* a watched car's player, or player 0 for a drone's car (its views have a view seat all the same) */
static s32 watched_player(void)
{
    s32 player = race_player_of_car(view_seat.car);

    return player >= 0 ? player : 0;
}

s32 race_view_seat(void)
{
    if (view_seat.car >= 0)
        return watched_player();
    return view_seat.player;
}

s32 race_view_player(s32 view)
{
    s32 player;

    if (view_seat.car >= 0 && view == 0)
        return watched_player();
    if (view_seat.player < 0)
        return view;
    player = view_seat.player + view;
    return player < num_humans ? player : view;
}

s32 race_view_car(s32 view)
{
    if (view_seat.car >= 0 && view == 0)
        return view_seat.car;
    if (view_seat.player < 0)
        return view;
    return players[ARRAY_IDX(race_view_player(view), RACE_SEATS)].car_slot;
}

s32 race_view_listed_car(s32 view)
{
    if (view_seat.car >= 0 && view == 0)
        return view_seat.car;
    if (view_seat.player < 0)
        return cars[ARRAY_IDX(view, RACE_SEATS)].slot;
    return race_view_car(view);
}

s32 race_view_has_driver(s32 view)
{
    return !(view_seat.car >= 0 && view == 0 && race_player_of_car(view_seat.car) < 0);
}

s32 race_player_of_car(s32 car)
{
    s32 p;

    for (p = 0; p < num_humans && p < RACE_SEATS; p++)
        if (players[p].car_slot == car)
            return p;
    return -1;
}

u32 race_view_bits_of_car(s32 car)
{
    u32 bits = 0;
    s32 v;

    for (v = 0; v < nplayers && v < 4; v++)
        if (race_view_car(v) == car)
            bits |= 1u << v;
    return bits;
}

static s8 seat_rumble_request[RACE_SEATS];

void seat_rumble_request_set(s32 port, s32 level)
{
    if (port >= 0 && port < RACE_SEATS)
        seat_rumble_request[port] = (s8)level;
}

s32 race_view_rumble(void)
{
    s32 port;

    if (view_seat.player < 0 || view_seat.car >= 0)   /* a spectator's controller does not rumble with the car it watches */
        return 0;
    port = players[ARRAY_IDX(race_view_player(0), RACE_SEATS)].port;
    return port < RACE_SEATS ? seat_rumble_request[port] : 0;
}

s32 race_view_is_set(void)
{
    return view_seat.player >= 0 || view_seat.car >= 0;
}

/* the car's sounds are this machine's own now: every car in a local game (the original's rule, whatever its kind), the watched car online */
static s32 car_sounds_own_now(s32 car)
{
    return !race_view_is_set() || race_view_bits_of_car(car) != 0;
}

void race_car_sounds_latch(s32 car)
{
    if (car >= 0 && car < RACE_SEATS)
        view_seat.sounds_own[car] = (u8)(car_sounds_own_now(car) ? 2 : 1);
}

s32 race_car_sounds_own(s32 car)
{
    if (car < 0 || car >= RACE_SEATS)
        return !race_view_is_set();
    if (view_seat.sounds_own[car] != 0)
        return view_seat.sounds_own[car] == 2;
    return car_sounds_own_now(car);
}

void race_view_seat_region(const void **p, size_t *n)
{
    *p = &view_seat;
    *n = sizeof view_seat;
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

/* NEW content (not in the original): the AI round-robin rows of 7 .. 16 AI cars. Every row of the original's one-human table runs its AI cars in
 * at most two ticks (4: 2 2, 5: 3 2, 6: 3 3), so each AI car steps every other tick, with a time step (car_timebase: the ticks since its last step)
 * of two ticks. These keep that cycle of two ticks, with more cars a tick (the N64's limit of three a tick was its CPU's, not the game's):
 * a cycle of three to six ticks (the rows' first version, at most three a tick) gave every AI car of a full field a time step of three to six
 * ticks, so it moved that much further between its steps and met the player's car deep inside it (a light touch hit hard: a wreck). */
#define AI_ROWS_ORIGINAL 7
#define AI_ROW_COLUMNS 3
#define AI_ROWS_SEATS (RACE_SEATS + 1 - AI_ROWS_ORIGINAL)   /* rows 7 .. 16: every car of a 16-car match may be an AI car */
static const s16 ai_schedule_seats[AI_ROWS_SEATS][AI_ROW_COLUMNS] = {
    { 4, 3, -1 },   /*  7 */
    { 4, 4, -1 },   /*  8 */
    { 5, 4, -1 },   /*  9 */
    { 5, 5, -1 },   /* 10 */
    { 6, 5, -1 },   /* 11 */
    { 6, 6, -1 },   /* 12 */
    { 7, 6, -1 },   /* 13 */
    { 7, 7, -1 },   /* 14 */
    { 8, 7, -1 },   /* 15 */
    { 8, 8, -1 },   /* 16 */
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


s32 battle_score_side(void)
{
    return race_car_limit() > ORIGINAL_RACE_CARS ? RACE_SEATS : ORIGINAL_PORTS;
}

s8 *battle_score_cell(s32 a, s32 b)
{
    return &ARRAY_AT(score_grid, a * battle_score_side() + b);
}

/* NEW content (not in the original): the car marker colours of players 4 .. 15, after the original's red, blue, yellow and green of players
 * 0 .. 3: twelve more hues, the alpha of the original's rows. */
static const SlotQuadColor marker_colours_seats[RACE_SEATS - ORIGINAL_PORTS] = {
    { 0xFF, 0x80, 0x00, 0xFF }, { 0xA0, 0x00, 0xFF, 0xFF }, { 0x00, 0xE0, 0xE0, 0xFF }, { 0xFF, 0x40, 0xC0, 0xFF },
    { 0xFF, 0xFF, 0xFF, 0xFF }, { 0x80, 0xFF, 0x00, 0xFF }, { 0x80, 0x40, 0x00, 0xFF }, { 0x40, 0x80, 0xFF, 0xFF },
    { 0xC0, 0xC0, 0x60, 0xFF }, { 0xFF, 0xA0, 0xA0, 0xFF }, { 0x00, 0x80, 0x60, 0xFF }, { 0x80, 0x80, 0x80, 0xFF },
};

const SlotQuadColor *race_seat_marker_colour(s32 player)
{
    if (player >= ORIGINAL_PORTS && player < RACE_SEATS)
        return &marker_colours_seats[player - ORIGINAL_PORTS];
    return &ARRAY_AT(slot_quad_colors, player);
}

s32 race_seat_text_colour(s32 player)
{
    if (player >= ORIGINAL_PORTS && player < RACE_SEATS)
        return (s32)ARRAY_AT(player_text_colors, player % ORIGINAL_PORTS);
    return (s32)ARRAY_AT(player_text_colors, player);
}

static int results_paged(s32 count)
{
    return race_car_limit() > ORIGINAL_RACE_CARS && count > RESULTS_PAGE_PLAYERS;
}

s32 results_page_first(s32 count)
{
    s32 pages;

    if (!results_paged(count))
        return 0;
    pages = (count + RESULTS_PAGE_PLAYERS - 1) / RESULTS_PAGE_PLAYERS;
    return (s32)((game_frames / RESULTS_PAGE_FRAMES) % (u32)pages) * RESULTS_PAGE_PLAYERS;
}

s32 results_page_count(s32 count)
{
    s32 first = results_page_first(count);

    if (!results_paged(count))
        return count;
    return count - first < RESULTS_PAGE_PLAYERS ? count - first : RESULTS_PAGE_PLAYERS;
}

const u8 *results_page_label(s32 count)
{
    static char label[16];
    s32 first = results_page_first(count);

    if (!results_paged(count))
        return NULL;
    snprintf(label, sizeof label, "%d-%d/%d", (int)first + 1, (int)(first + results_page_count(count)), (int)count);
    return (const u8 *)label;
}

s32 results_grid_first(s32 count, s32 axis)
{
    s32 pages;
    s32 pair;

    if (!results_paged(count))
        return 0;
    pages = (count + RESULTS_PAGE_PLAYERS - 1) / RESULTS_PAGE_PLAYERS;
    pair = (s32)((game_frames / RESULTS_PAGE_FRAMES) % (u32)(pages * pages));
    return (axis == 0 ? pair % pages : pair / pages) * RESULTS_PAGE_PLAYERS;
}

s32 results_grid_count(s32 count, s32 axis)
{
    s32 first = results_grid_first(count, axis);

    if (!results_paged(count))
        return count;
    return count - first < RESULTS_PAGE_PLAYERS ? count - first : RESULTS_PAGE_PLAYERS;
}

/* NEW content (not in the original): the arena starts of seats 4 .. 15, beside the original's four start records: the three seats sharing a
 * record stand 12, -12 and 24 units to its side (a car is about 8 wide). */
static const f32 arena_side_offsets[RACE_SEATS / ORIGINAL_PORTS] = { 0.0f, 12.0f, -12.0f, 24.0f };

f32 arena_seat_side_offset(s32 slot)
{
    return arena_side_offsets[array_idx(slot / ORIGINAL_PORTS, RACE_SEATS / ORIGINAL_PORTS)];
}
