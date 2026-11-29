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
#include "pp_rt.h"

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
/* the setup row (pad kind, chosen parts: the original's tables hold the four local players) of player `player`: a remote human past the four
 * takes player 0's until the room hands over its own */
s32 race_seat_setup_player(s32 player);
/* the views on this machine for h humans in the sim: seat_match.local when it is set (at most h), else h */
s32 race_local_views(s32 humans);
/* the humans of the race whose players are on this machine (profiles, unlocks, results panels): race_local_views(num_humans), every human in
 * the original. The local players are the first ones (players 0 .. local - 1). */
s32 race_local_humans(void);

/* Start grid rows (car->camera, the row of grid_ofs respawn.c's first placement adds to the place on the path). The original's 12 rows are the race
 * grid of places 0 .. 5 and the arena rows of slots 0 .. 5 (+6). The seats past 6 get rows of their own past the 12, new content (labelled in
 * race_seats.c): the race grid continues the original's staggered pairs 20 units apart, the arena rows its spacing of 3.4 sideways. */
#define GRID_ROWS_ORIGINAL 12
s32 grid_row_race(s32 place);              /* the row of start place `place` */
s32 grid_row_arena(s32 slot);              /* the arena row of car slot `slot` */
int grid_row_is_race_seat(s32 row);        /* a race grid row of a seat past 6 */
const struct grid_ofs_t *grid_row(s32 row);

/* The AI round-robin (sim_step.c): row = the AI car count, entry k = the AI cars updated in the k-th tick of a cycle, -1 ends the row. The
 * original's ai_schedule has rows 0 .. 6 (at most 3 a tick: 3, 2+2, 3+2, 3+3); rows of 7 .. 16 AI cars, in a match of more than six
 * cars, are new content following that rule (the original's table has more rows; a race of six cars reads them as before). */
s16 ai_schedule_entry(s32 row, s32 col);
/* The rows the original adds to the AI count when two or more humans drive on this machine (rows 7 .. 11: at most two AI cars a tick, for the
 * split screen's frame time): 7. A match of more than six cars keeps the rows of the AI count (0 .. 16) whatever its human count: its humans are
 * remote ones with no view here, and rows 7 .. 16 are the AI counts of the larger match. */
s32 ai_schedule_multi_human_rows(void);

/* the per-car rows the model keeps as six separate roots (car_slots_<k>: 21 scene-node slots, car_particles_<k>: 4 explosion particles): the
 * rows of cars 6 .. 15, host-only seats (registered in the seat word space, layout.h seat_run_add, on first use) */
struct CarSlot *car_slots_seat_row(s32 car);
struct CarParticle *car_particles_seat_row(s32 car);

#endif
