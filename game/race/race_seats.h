/*
 * race_seats.h -- the online version's 16 seats (NEW, not original behaviour; plans/online.md "Getting to 16 players", plans/online-seats16.md).
 *
 * The original races at most 6 cars (the human players plus drones) and has 4 controller ports. The native tables of the cars, pads and players
 * hold RACE_SEATS elements (tools/native/heap_types.spec `seats=16`); the elements past the original's counts have no N64 home.
 *
 * A match the host sets up (an online room, the runner's --seats) names how many cars race and how many of them humans drive:
 *   seat_match.cars     cars in the race (0: the original's rule: the humans plus the extra-cars option, at most 6)
 *   seat_match.humans   cars driven by humans, local or remote (0: the menu's player count)
 *   seat_match.local    of those humans, the ones with a view on this machine (0: all of them, as in the original)
 * A remote human is a car without a local view: its pad comes from the host (seat port = the player index, ports past 4 are host pads,
 * boot_spine.c pad read). With no match set every rule is the original's, and the faithful game's memory is unchanged.
 */
#ifndef RACE_SEATS_H
#define RACE_SEATS_H
#include <stddef.h>
#include "pp_rt.h"
#include "race/race_seats.h"

#define RACE_SEATS 16             /* cars, players and pad ports of the online version */
#define ORIGINAL_RACE_CARS 6      /* the original's car count of a race */
#define ORIGINAL_PORTS 4          /* the original's controller ports and player records */

typedef struct SeatMatch {
    s32 cars;
    s32 humans;
    s32 local;
    s32 autopilot;   /* the last `autopilot` humans' cars are driven by the game's AI (a seat taken over: a dropped player, the runner's check) */
    u32 drone_request;   /* the human cars (bit = car slot) the host wants driven by the game's AI from the next sim step (race_seat_drone_request) */
    u32 drone_cars;      /* the human cars the game's AI drives now (race_seat_drones_update) */
} SeatMatch;

extern SeatMatch seat_match;

/* the most cars a race of the current match holds: seat_match.cars, else the original's 6 */
s32 race_car_limit(void);
/* the car slots a race's per-car loops cover: the original's 6, or every seat when the match races more cars (the seats past 6 have no N64
 * home, so a faithful race's memory is unchanged) */
s32 race_car_slots(void);
/* the car of human slot `slot` is driven by the game's AI (seat_match.autopilot): its slot is a drone's (kind 0: the AI round-robin drives
 * it), at a human's start place, and it finishes as a human (race.c: the race ends when every human seat has finished) */
int race_seat_autopilot(s32 slot);
/* Mid-race takeover (NEW, plans/online.md "Drops, reconnects and late joins"): the host asks for the car of a human seat to be driven by the game's
 * own drone AI (on = 1, a dropped player) or given back (on = 0, the player returned). The change is made by the game at the start of its next
 * sim step (race_seat_drones_update, race_sim_step), so it lands at the same point of the frame on every peer, and the state it changes is
 * game state (it rolls back with the rest). A taken-over car stays a human seat's car (Car.kind 2, its slot kind 6, its player record and
 * pl_input: the sounds, views and HUD of a human's car go on as before) and is driven as a drone: s7CA set (the drone flag the path search, the
 * catch-up and the physics read), in rr_list and ai_list with one more AI car in the schedule row (the round robin steps it), its navigation
 * record put on the path at the point nearest to the car, and update_model runs ai_drive for it (race_seat_drone_driven). It finishes as a
 * human (race_seat_autopilot). The return reverses each of those, and the car keeps its place on the road. */
void race_seat_drone_request(s32 car, int on);
void race_seat_drones_update(void);
int race_seat_drone_driven(s32 car);   /* the car is a human seat's car the AI drives now (the sim step skips it in the players' loop) */
/* a match's human count (seat_match.humans) into the sim before the slots are assigned: num_humans = the match's humans, the player records of
 * the remote humans (past the menu's players) copied from the last local one with their own port and car slot (a remote player's pad is
 * its seat port, boot.h) */
void race_seat_humans_apply(void);
/* A remote seat's own choices, which the host hands over with the match (gcb_set_seat_setup, the runner's --seat-setup): its car, gearbox and
 * the parts it picked for that car (the values the original keeps per local player in the 13-per-car rows of car_trans / car_engine / car_tire /
 * car_frame / car_tex_index / car_param_idx / wheel_scale_front / _rear), and its name. Unset: the seat takes the setup row of
 * race_seat_setup_player (player 0's past the four) and its profile's name. */
#define SEAT_NAME_LEN 13
typedef struct SeatSetup {
    s8 set;            /* the host handed this seat's choices over */
    s8 model;          /* car body 0 .. 12 */
    s8 transmission;   /* PlayerRec.active: bit 0 manual */
    s8 tune;           /* car_trans row value: Car.tune_type */
    s8 engine;         /* car_engine: Car.category */
    s8 tires;          /* car_tire: Car.traction_type */
    s8 frame;          /* car_frame: Car.mass_type */
    s8 paint;          /* car_tex_index: Car.body_type */
    s8 wing;           /* car_param_idx: the wing parameter row */
    f32 wheel_front;   /* wheel_scale_front */
    f32 wheel_rear;    /* wheel_scale_rear */
    u8 name[SEAT_NAME_LEN];
} SeatSetup;
extern SeatSetup seat_setup[RACE_SEATS];
/* the host's setup of player `player` when it handed one over, else NULL */
const SeatSetup *race_seat_setup(s32 player);
/* the name of player `player`: the host's seat setup's, else the profile's */
const u8 *race_seat_name(s32 player);
/* the wing parameter row value of car slot `slot` with body `type`: the seat setup's, else the original's per-slot row (13 + slot * 13; a seat
 * past six without a setup: the default row) */
s32 race_seat_wing(s32 slot, s32 type);

/* The colours of a player (or a battle team) past the original's four. The car marker colour (slot_quad_colors: 4 in the original; players 4 .. 15
 * get new colours, labelled in race_seats.c) and the text colour of a player's name (player_text_colors names one of the four player colours of
 * the text palette; a player past four takes player % 4's). Players 0 .. 3: the original's tables. */
const struct SlotQuadColor *race_seat_marker_colour(s32 player);
s32 race_seat_text_colour(s32 player);

/* The results tables (race standings, lap times, stunt and battle standings, kills) keep the original's size, four players: a larger match with
 * more humans shows them a page of four at a time, the next page every RESULTS_PAGE_FRAMES game frames (NEW). results_page_first: the first
 * player (finish order position or player column) of the page shown; results_page_count: how many of `count` it shows. With four or fewer,
 * or in the original: 0 and count. results_page_label: "1-4/16" for the table's corner cell (NULL when there is one page). */
#define RESULTS_PAGE_PLAYERS 4
#define RESULTS_PAGE_FRAMES 90
s32 results_page_first(s32 count);
s32 results_page_count(s32 count);
const u8 *results_page_label(s32 count);
/* the kills table (scorers in columns, victims in rows): every pair of pages in turn, the first player of the page of `axis` (0 the columns,
 * 1 the rows); the count of a page is results_page_count's rule for that first player */
s32 results_grid_first(s32 count, s32 axis);
s32 results_grid_count(s32 count, s32 axis);

/* the setup row (pad kind, chosen parts: the original's tables hold the four local players) of player `player`: a remote human past the four
 * takes player 0's until the room hands over its own */
s32 race_seat_setup_player(s32 player);
/* the views on this machine for h humans in the sim: seat_match.local when it is set (at most h), else h */
s32 race_local_views(s32 humans);
/* The view seat (NEW, online; plans/online.md "Sim and view"): the human player this machine watches. Each peer of an online match watches its
 * own seat while every peer simulates the same match, so the choice is the machine's, not the game's: it lives outside the game state (a view
 * region, race_view_seat_region: the snapshots and the sim hash leave it out, a rollback keeps it), and only the view side reads it (the
 * cameras, the HUD, the radar's own marker, the listener, the rumble). Unset (-1, the original and every local game): view v watches player v.
 * Set: view v watches player view_seat + v. race_view_player(v) is the player of view v; race_view_car(v) that player's car slot. */
void race_view_seat_set(s32 player);
s32 race_view_seat(void);
s32 race_view_player(s32 view);
s32 race_view_car(s32 view);
/* the car of view v where the original takes the v-th car of the race's list (cars[v].slot): that one when the view seat is unset */
s32 race_view_listed_car(s32 view);
/* The watched car (NEW, online: a spectator, race/race_spectate.h): view 0 watches car slot `car`, any car of the race, a drone's too, instead
 * of the view seat's (-1: none, the view seat's own). Part of the view seat's region. race_view_car(0) is then that car, race_view_player(0)
 * its player, or player 0 for a drone's car, whose records the driver-only HUD does not show (race_view_has_driver). */
void race_view_car_set(s32 car);
s32 race_view_watched_car(void);
/* whether view v's car has a human driver whose player records (lap time popup, coin counts) the HUD may show: 0 only for a watched drone's car */
s32 race_view_has_driver(s32 view);
/* the player (0 .. num_humans - 1) whose car is `car`, -1 for none: the simulation's own index, the same on every peer (the original used a car's
 * view slot, which a split screen gives player p, but an online machine gives only the car it watches) */
s32 race_player_of_car(s32 car);
/* the views of this machine that watch `car` (bit v: view v): the per-view hidden bits of a scene node (scene_node_hide) for that car */
u32 race_view_bits_of_car(s32 car);
void race_view_seat_region(const void **p, size_t *n);
/* NEW (online): this machine has a view seat or a watched car (an online racer or spectator); 0 in every local game */
s32 race_view_is_set(void);
/* NEW (online): whose sounds a car makes on this machine. Every peer simulates every human's car, but only the car this machine watches is its
 * player's own: its engine (the two-dimensional layers of a human's car), crashes, horn, surface and impact layers, and the announcer's lap,
 * finish and place calls. Another human's car sounds as a drone's does (positioned engine voices, its crash voice) and its own calls are not
 * played here. In every local game (no view seat) every car's sounds are its own, as in the original (the callers keep the original's kind
 * tests). Which kind a car's sounds have is latched when they start (car_sounds_start: race_car_sounds_latch), so a spectator who switches cars
 * never treats a positioned voice as a two-dimensional sound or the reverse; it lives in the view seat's region. */
void race_car_sounds_latch(s32 car);
s32 race_car_sounds_own(s32 car);
/* The rumble of every seat (NEW, online): the level the game asks of a player's Rumble Pak (update_model.c), kept for every controller port, the
 * seat pads past the four too, which have no accessory. An online match has no accessories (every peer alike), so the machine that watches a
 * seat drives its own controller from that seat's request (race_view_rumble, gcb_view_rumble). Simulation state, the same on every peer. */
void seat_rumble_request_set(s32 port, s32 level);
s32 race_view_rumble(void);   /* the request of the view seat's controller port (0 when the view seat is unset) */
/* the humans of the race whose players are on this machine (profiles, unlocks, results panels): once the match's humans are in the sim,
 * race_local_views(num_humans); else (the original, the menus before a match) every human. The local players are the first ones. */
s32 race_local_humans(void);

/* Start grid rows (car->camera, the row of grid_ofs respawn.c's first placement adds to the place on the path). The original's 12 rows are the race
 * grid of places 0 .. 5 and the arena rows of slots 0 .. 5 (+6). The seats past 6 get rows of their own past the 12, new content (labelled in
 * race_seats.c): the race grid continues the original's staggered pairs 20 units apart, the arena rows its spacing of 3.4 sideways. */
#define GRID_ROWS_ORIGINAL 12
s32 grid_row_race(s32 place);              /* the row of start place `place` */
s32 grid_row_arena(s32 slot);              /* the arena row of car slot `slot` */
int grid_row_is_race_seat(s32 row);        /* a race grid row of a seat past 6 */
const struct grid_ofs_t *grid_row(s32 row);

/* The battle and stunt start of a seat past four (car_place_on_path): the original has four start records (checkpoints 0 .. 3, one per player);
 * seat s takes the record of s % 4 and stands beside it, this many units along the record's right axis (NEW content, race_seats.c). */
f32 arena_seat_side_offset(s32 slot);

/* The AI round-robin (sim_step.c): row = the AI car count, entry k = the AI cars updated in the k-th tick of a cycle, -1 ends the row. The
 * original's ai_schedule has rows 0 .. 6 (3, 2+2, 3+2, 3+3: every AI car steps every other tick); rows of 7 .. 16 AI cars, in a match of more
 * than six cars, are new content with the same cycle of two ticks (the original's table has more rows; a race of six cars reads them as before). */
s16 ai_schedule_entry(s32 row, s32 col);
/* The rows the original adds to the AI count when two or more humans drive on this machine (rows 7 .. 11: at most two AI cars a tick, for the
 * split screen's frame time): 7. A match of more than six cars keeps the rows of the AI count (0 .. 16) whatever its human count: its humans are
 * remote ones with no view here, and rows 7 .. 16 are the AI counts of the larger match. */
s32 ai_schedule_multi_human_rows(void);

/* the per-car rows the model keeps as six separate roots (car_slots_<k>: 21 scene-node slots, car_particles_<k>: 4 explosion particles): the
 * rows of cars 6 .. 15, host-only seats (registered in the seat word space, layout.h seat_run_add, on first use) */
struct CarSlot *car_slots_seat_row(s32 car);
struct CarParticle *car_particles_seat_row(s32 car);

/* The battle's score matrix (score_grid, s8 [scorer][victim]): 4 x 4 in the original, 16 x 16 in a larger match (the table holds 256, the
 * original's 16 keep their N64 home). The cell of scorer a and victim b. */
s8 *battle_score_cell(s32 a, s32 b);
/* the side of the score matrix: 4, or 16 in a larger match */
s32 battle_score_side(void);
/* The line of sight of the battle markers (los: los[4 * car + view], car any human seat, view a local view; 4 x 4 in the original, 16 x 4 in the
 * table of 64) */
#define LOS_VIEWS 4

#endif
