/*
 * match_start.c -- the online match's direct start (NEW, not original behaviour; match_start.h).
 */
#include "race/match_start.h"
#include "native/types.h"
#include "native/array_bounds.h"
#include "modes/modes.h"
#include "native/profile_blk.h"   /* pb_data, pb_put32: the profile's session record */

MatchStart match_start;
MatchRaceLoad match_race_load;

void match_race_load_apply(void)
{
    if (!match_race_load.pending)
        return;
    match_race_load.pending = 0;
    seed.state = (s32)match_race_load.seed;
    if (match_race_load.laps > 0)
        options.track_value = (s8)(match_race_load.laps < 8 ? match_race_load.laps : 8);
}

void pp_set_next_game_state(s32 state);
void pp_player_mode_set(s32 player, s32 value);
void pp_player_record_activate(u32 player, s32 force);
s32 pp_profile_load(ProfileRef *h);
void pp_profile_options_sync(ProfileRef *handle);
void pp_pak_file_active_set(PakNoteHandle *handle, s32 active);
void pp_controls_map_apply(s32 mode);
void pp_car_slots_shuffle_load(s32 force);
void pp_race_record_begin(s32 circuit);
void unl_recompute(void);
void car_model_tables_init(s32 mode);
void fe_car_parts_from_profile(s32 p);     /* frontend/fe10_carsetup.c */
void fe_car_gearbox_from_profile(s32 p);

#define CARS 13                    /* a car-select option table: 13 defaults, then 13 entries a player */
#define OPTION_CURRENT 13
#define OPTION_MODEL_ROW 136       /* the first paint's table inside car_tex_index */
#define SLOT_CONFIRMED 0xA0        /* SlotStatus.flags_6_ of a confirmed car (fe10_car.c) */
#define PLAYER_MODE_FROM 2         /* the PLAYERS screen sets the player mode of players 2 and up (boot_players.c player_modes) */
#define STATE_RACE_LOAD 0x40000
#define SESSION_SEED_MASK 0xFFFFFu /* the bits of the circuit session's seed (race_record_begin) */
#define SESSION_RACE_BYTE 9        /* the session record's race of the circuit (NlProfSession.b9) */

static s32 clamp(s32 v, s32 lo, s32 hi) { return v < lo ? lo : v > hi ? hi : v; }

/* the PLAYERS screen's commit for local player p: the port's default profile (no Controller Pak), loaded and its options synced */
static void player_commit(s32 p)
{
    PlayerRec *rec = &players[p];

    rec->profile = &default_car[p];
    rec->port = (u8)p;
    team_table[p] = (s8)clamp(match_start.seat[p].team, 0, 3);
    pp_profile_load(rec->profile);
    pp_profile_options_sync(rec->profile);
    pp_pak_file_active_set(rec->profile->slot->note, 1);
    if (p >= PLAYER_MODE_FROM)
        pp_player_mode_set(p, 1);
    pp_player_record_activate((u32)p, 1);
}

/* SELECT TRACK's option bytes of the race (init_state_begin turns them into the race's rules at the race load) */
static void race_options(s32 drones)
{
    const MatchStart *m = &match_start;

    if (m->laps > 0)
        options.track_value = (s8)clamp(m->laps, 1, 8);
    options.extra_cars = (s8)clamp(drones, 0, ORIGINAL_RACE_CARS - 1);   /* DRONES (a seat match of more than six cars: seat_match.cars) */
    if (m->ai_level >= 0)
        options.ai_difficulty = (s8)clamp(m->ai_level, 0, 3);
    if (m->catch_up >= 0)
        options.catchup = (s8)clamp(m->catch_up, 0, 2);
    options.track_variant = (s8)(m->backward != 0);
    options.mirror_mode = (s8)(m->mirror != 0);
    if (m->game_mode == MATCH_GAME_BATTLE) {
        options.battle_win_type = (s8)(m->battle_win != 0);
        if (m->points > 0)
            options.battle_kill_limit = (s8)clamp(m->points, 1, 50);
        if (m->minutes > 0)
            options.battle_time_limit_minutes = (s8)clamp(m->minutes, 1, 20);
    }
    if (m->game_mode == MATCH_GAME_STUNT && m->minutes > 0)
        options.stunt_time_limit_minutes = (s8)clamp(m->minutes, 1, 15);
}

/* the series' standings into the circuit's rows (gShadowTextureId: a car's row, the humans then the drones): each car's points so far, no
 * result of a past race (those races were matches of their own), the places ranked by points (the earlier row first on a tie). The first race
 * of a series keeps the rebuild's rows. */
static void circuit_standings_apply(void)
{
    s32 rows = clamp(match_start.cars, ORIGINAL_RACE_CARS, RACE_SEATS);
    s32 order[RACE_SEATS];
    s32 i, j, k, any = 0;

    for (i = 0; i < rows; i++)
        any |= match_start.circuit_points[i];
    if (circuit.race_index == 0 && any == 0)
        return;
    for (i = 0; i < rows; i++) {
        gShadowTextureId_t *racer = &ARRAY_AT(gShadowTextureId, i);

        racer->h2 = (u16)clamp(match_start.circuit_points[i], 0, 0xFFFF);
        for (j = 0; j < circuit.race_index; j++) {
            ARRAY_AT(racer->races, j) = 6;   /* no place recorded */
            ARRAY_AT(racer->points, j) = 0;
        }
        for (k = i; k > 0 && gShadowTextureId[ARRAY_AT(order, k - 1)].h2 < racer->h2; k--)
            ARRAY_AT(order, k) = ARRAY_AT(order, k - 1);
        ARRAY_AT(order, k) = i;
    }
    for (i = 0; i < rows; i++)
        gShadowTextureId[ARRAY_AT(order, i)].place = (u8)i;
}

s32 match_circuit_points(s32 car)
{
    s32 place = ARRAY_AT(game_car, clamp(car, 0, RACE_SEATS - 1)).place;

    return place >= 0 && place < ORIGINAL_RACE_CARS ? ARRAY_AT(place_points, place) : 0;
}

s32 match_circuit_races(void) { return circuit_race_count; }

/* the circuit's session record (race_record_begin, the CIRCUIT screen's new circuit) with the match's seed in place of the wall timer's, then
 * the session rebuild, which the car select's confirm runs again; the venue is the schedule's first race */
static void circuit_commit(void)
{
    ProfileBlock *block;

    cir_circuit = clamp(match_start.circuit, 0, 3);
    pp_race_record_begin(cir_circuit);
    block = pb_data(players[current_player].profile->slot);
    pb_put32(block->rec + 12, match_start.seed & SESSION_SEED_MASK);   /* the session's seed: the match's, not the wall timer's */
    block->rec[SESSION_RACE_BYTE] = (u8)clamp(match_start.circuit_race, 0, 23);   /* the series' race (the rebuild clamps it to the circuit) */
    circuit_session_rebuild();
    circuit_standings_apply();
    track_index = (s8)circuit_schedule[clamp(circuit.race_index, 0, 23)].track;
}

/* the car select's confirm of seat s: its car and paint into its slot (the slot rows of the remote seats too: their cars load as a human's,
 * car_slots_shuffle_load) */
static void seat_commit(s32 s)
{
    SlotStatus *slot = &slots[s];
    s32 row = s < ORIGINAL_PORTS ? s : 0;   /* a remote seat past the four reads player 0's option rows (race_seat_setup_player) */
    s32 car = clamp(match_start.seat[s].car, 0, CARS - 1);
    s32 o = CARS * row + car;

    if (s < ORIGINAL_PORTS)
        car_choice[s] = (s8)car;
    slot->flags_6_ = SLOT_CONFIRMED;
    slot->model = (u8)car;
    if (game_mode == MATCH_GAME_BATTLE && cheats.battle_paint_shop_value == 0) {
        u8 c = rgb_four[clamp(match_start.seat[s].team, 0, 3)];

        slot->car_type = c;
        slot->tune_3_ = c;
        slot->variant_4_ = c;
    } else if (match_start.seat[s].paint >= 0) {
        u8 c = (u8)match_start.seat[s].paint;

        slot->car_type = c;
        slot->tune_3_ = c;
        slot->variant_4_ = c;
    } else {
        slot->car_type = (u8)ARRAY_AT(car_tex_index, OPTION_MODEL_ROW + OPTION_CURRENT + o);
        slot->tune_3_ = (u8)ARRAY_AT(car_tune_idx, OPTION_CURRENT + o);
        slot->variant_4_ = (u8)ARRAY_AT(car_variant_idx, OPTION_CURRENT + o);
    }
}

/* seat s's setup (race_seats.h): what the car select's rows of its player hold for its car, its name */
static void seat_setup_commit(s32 s)
{
    SeatSetup *setup = &seat_setup[s];
    s32 row = s < ORIGINAL_PORTS ? s : 0;
    s32 car = clamp(match_start.seat[s].car, 0, CARS - 1);
    s32 o = CARS * row + car;

    memset(setup, 0, sizeof *setup);
    setup->model = (s8)car;
    setup->transmission = (s8)players[row].active;
    setup->tune = ARRAY_AT(car_trans.current, o);
    setup->engine = ARRAY_AT(car_engine.current, o);
    setup->tires = ARRAY_AT(car_tire.current, o);
    setup->frame = ARRAY_AT(car_frame.current, o);
    setup->paint = ARRAY_AT(car_tex_index, OPTION_CURRENT + o);
    setup->wing = ARRAY_AT(car_param_idx.v, OPTION_CURRENT + o);
    setup->wheel_front = ARRAY_AT(wheel_scale_front, OPTION_CURRENT + o);
    setup->wheel_rear = ARRAY_AT(wheel_scale_rear, OPTION_CURRENT + o);
    if (match_start.seat[s].name[0] != 0)
        memcpy(setup->name, match_start.seat[s].name, SEAT_NAME_LEN - 1);
    else
        memcpy(setup->name, players[row].profile->slot->name, SEAT_NAME_LEN - 1);
    setup->set = 1;
}

int match_start_take(void)
{
    const MatchStart *m = &match_start;
    s32 humans, local, cars, p;

    if (!m->valid)
        return 0;
    match_start.valid = 0;
    humans = clamp(m->humans, 1, RACE_SEATS);
    local = humans < ORIGINAL_PORTS ? humans : ORIGINAL_PORTS;
    /* the cars of a race (drones included): up to the original's six by its own DRONES option (race_options), more as a seat match;
     * battle, stunt and obstacle have the humans only, by the original's rule */
    cars = m->game_mode == MATCH_GAME_RACE || m->game_mode == MATCH_GAME_CIRCUIT ? clamp(m->cars, humans, RACE_SEATS) : humans;
    seat_match.cars = 0;   /* the menus' commit below runs by the original's rules: the seat match is set after it */
    seat_match.humans = 0;
    seat_match.local = 0;
    match_race_load.seed = m->seed;   /* the game's generator: the match's seed, at the race load */
    match_race_load.laps = 0;
    match_race_load.pending = 1;
    /* main menu */
    num_humans = (s16)local;
    /* PLAYERS */
    for (p = 0; p < local; p++)
        player_commit(p);
    for (; p < ORIGINAL_PORTS; p++)
        if (p >= PLAYER_MODE_FROM)
            pp_player_mode_set(p, 0);
    unl_recompute();
    /* SELECT MODE, CIRCUIT, SELECT TRACK */
    game_mode = m->game_mode;
    track_index = (s8)m->venue;
    if (game_mode == MATCH_GAME_CIRCUIT)
        circuit_commit();
    race_options(cars - humans);
    /* car select */
    padkind[0] = 0;
    padkind_1 = 0;
    padkind_2 = 0;
    padkind_3 = 0;
    pp_car_slots_shuffle_load(1);
    car_model_tables_init(1);
    for (p = 0; p < local; p++) {
        fe_car_parts_from_profile(p);
        fe_car_gearbox_from_profile(p);
    }
    for (p = 0; p < humans; p++) {
        seat_commit(p);
        seat_setup_commit(p);
    }
    pp_controls_map_apply(0);
    seat_match.cars = cars > ORIGINAL_RACE_CARS ? cars : 0;   /* the race load's seats (race_seats.h) */
    seat_match.humans = humans;
    seat_match.local = m->local_views;
    pp_set_next_game_state(STATE_RACE_LOAD);
    return 1;
}
