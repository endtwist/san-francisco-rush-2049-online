/*
 * match_start.h -- the online match's direct start (NEW, not original behaviour; plans/online.md "Match start").
 *
 * Every peer of an online match builds the same start from the match request. The host fills match_start before the boot (power-on, no
 * Controller Pak) and the game makes the start at its first title frame (fe_pak_check_screen calls match_start_take): no menu is shown and no
 * press is read. It leaves the race state the menus leave when the car select requests the race load (state 0x40000):
 *   main menu   num_humans (the local players, at most the original's 4; the others are remote seats, race_seats.h);
 *   PLAYERS     each player's default profile (the PLAYERS screen's choice without a Controller Pak), port, team, profile load and options
 *               sync, player record activation, unlocks recompute;
 *   SELECT MODE game_mode;  CIRCUIT  the session record (its seed: the match's) and circuit_session_rebuild;
 *   SELECT TRACK track_index and the race option bytes (laps, drones' difficulty, catch-up, backward / mirror, the battle and stunt rules);
 *   car select  the parts and gearbox of every car from the profile (fe_car_parts_from_profile / fe_car_gearbox_from_profile), then each
 *               seat's car and paint into its slot (the slot rows of the remote seats too), the pad kinds, the control maps.
 * Everything after the request is the game's own race load. The match's seed (and a quick start's laps) are written at the start of that load
 * (match_race_load, race_state_update's state 0x40000), the same point for the direct start and the menu-driven one: the screens draw from the
 * generator while they animate (the car select's models), so a seed written before them would come out differently.
 * Without a match start (valid 0) nothing changes: the game is the original's.
 */
#ifndef MATCH_START_H
#define MATCH_START_H
#include "pp_rt.h"
#include "race/race_seats.h"

enum { MATCH_GAME_RACE = 0, MATCH_GAME_PRACTICE = 1, MATCH_GAME_CIRCUIT = 3, MATCH_GAME_STUNT = 4, MATCH_GAME_OBSTACLE = 5, MATCH_GAME_BATTLE = 6 };   /* game_mode values */

typedef struct MatchSeat {
    s32 car;          /* 0-12, the game's car list order */
    s32 paint;        /* the paint index of the car's three paint slots (-1: the profile's paints of that car) */
    s32 team;         /* battle: 0-3 */
    u8 name[SEAT_NAME_LEN];   /* the seat's name (empty: the profile's) */
} MatchSeat;

typedef struct MatchStart {
    s32 valid;
    s32 game_mode;    /* MATCH_GAME_* */
    s32 venue;        /* track_index: race 0-5, battle 6-13, stunt 14-17, obstacle 18; a circuit's is its schedule's */
    s32 circuit;      /* circuit 0-3 */
    s32 cars;         /* cars in a race (humans + drones, at most 16) */
    s32 humans;       /* human seats, local and remote (1-16) */
    s32 local_views;  /* the humans with a view (seat_match.local; 0: all of them) */
    s32 laps;         /* race laps 1-8 (0: the option's default) */
    s32 ai_level;     /* the drones' difficulty option 0-3 (-1: default) */
    s32 catch_up;     /* the catch-up option 0-2 (-1: default) */
    s32 backward;     /* the track's alternate direction (option track_variant) */
    s32 mirror;       /* the mirrored track (option mirror_mode) */
    s32 battle_win;   /* 0 points, 1 time */
    s32 points;       /* battle points to win 1-50 (0: default) */
    s32 minutes;      /* battle / stunt time limit (0: default) */
    u32 seed;         /* the game's generator (seed.state) */
    MatchSeat seat[RACE_SEATS];
    /* a circuit series: one match per race. circuit_race is the race of the schedule (circuit.race_index, 0: the first; the schedule comes
     * from the seed, the same for every race of the series), circuit_points the series' points so far of each car (the humans in seat order,
     * then the drones), which rank the standings (the next race's grid) */
    s32 circuit_race;
    s32 circuit_points[RACE_SEATS];
} MatchStart;

extern MatchStart match_start;

/* what the race load writes first (match_race_load_apply): pending once set by a start, cleared when applied */
typedef struct MatchRaceLoad {
    s32 pending;
    u32 seed;         /* seed.state */
    s32 laps;         /* options.track_value (0: unchanged) */
} MatchRaceLoad;
extern MatchRaceLoad match_race_load;
void match_race_load_apply(void);   /* race_state_update, state 0x40000, before the race reads its options */

/* the title screen's first frame: 1 when the match start was made (the race load is requested) */
int match_start_take(void);

/* a circuit race's points for car `car`: its place's (place_points, the six places the circuit scores; a place after them scores nothing) */
s32 match_circuit_points(s32 car);
s32 match_circuit_races(void);   /* the races of the circuit (circuit_race_count) */

#endif
