/*
 * race_sim_step — the per-tick simulation step.
 *
 * Runs when the game state has the pre-GO, racing or attract bit set and the sim
 * run flag (running) is set. It advances the tick counter and the race clock, sets
 * each car's speed, reads the controls of every local player, steps each local
 * player's car (through the replay timing in game mode 2), steps the AI cars in a
 * round-robin schedule, and ends with the players' race update. The tick length
 * is the data word tick_len, not compiled in.
 *
 * ROM: 0x800E6AF8 (1336 bytes)
 * Native: the cars, their records and the local players are cars[], game_car[] and players[]; the AI schedule is ai_schedule (rows of three
 * halfwords) with the row and column words, the row after a wrap and the cursor in the car list (ai_list). The replay step's delta time is a local f32 that
 * race_replay_step writes. All callees are direct calls of the converted functions.
 *
 * update_model=cars/update_model.c, players_race_update=race/players_race_update.c, snd_listeners_update=frontend/snd_listeners_update.c
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "race/race_seats.h"


void car_controls(void);
void car_auto_clutch(Car *car);
void car_respawn_start(s16 slot, s32 arg1);
s32 race_replay_step(s32 player, f32 *dt_out);
void phys_phase_a_tail(Car *car);
void pp_stunt_abort(s32 idx);
void pp_update_model(s32 index);

/* The host's guard around a car update (the app's fault guard and its "AI off" switch, Rush2049-Mac gcb.c): when set it runs or skips the update
 * of a slot through `update`; NULL (the default) runs it. */
void (*race_car_update_guard)(s32 slot, void (*update)(s32 slot));

static void car_update(s32 slot)
{
    if (race_car_update_guard != NULL)
        race_car_update_guard(slot, pp_update_model);
    else
        pp_update_model(slot);
}
void pp_players_race_update(void);
void pp_snd_listeners_update(void);

#define GSTATE_RUNNING_BITS 0x00600008u   /* pre-GO, racing, attract */
#define GSTATE_RACING 0x00400000u
#define GAME_MODE_REPLAY 2
#define GAME_MODE_BATTLE 6
#define GAME_MODE_STUNT 4
#define RESET_SPEED_LIMIT 10.0f           /* with the elimination rule a car resets only below this speed */

/* non-replay timebase: delta time from the tick difference, then catch up */
static void car_timebase(Car *car, f32 tick_length)
{
    s32 d = framecount - car->fastin_lasttime;

    car->fastin_modeltime = (f32)d * tick_length;
    car->fastin_lasttime = framecount;
    car->clock = race_clock;
}

void race_sim_step(void);

void race_sim_step(void)
{
    f32 tick_length;
    f32 delta_time;
    s32 ticks;
    s32 n;
    s32 i;
    s32 p;
    s16 col;
    s16 per_tick;
    s32 row;

    if (!(gstate & GSTATE_RUNNING_BITS))
        return;
    if (running == 0)
        return;
    race_seat_drones_update();   /* the host's mid-race takeovers and returns (race_seats.h), before anything of this step reads the cars */

    /* clock */
    ticks = framecount + 1;
    framecount = ticks;
    tick_length = tick_len;
    race_clock = (f32)ticks * tick_length;

    /* speed magnitude */
    for (i = 0; i < race_car_slots(); i++) {
        Car *car;
        f32 x;
        f32 y;
        f32 z;
        f32 xy;
        f32 zz;

        if (game_car[i].pl_input != NULL)
            continue;
        car = &cars[i];
        if (car->s7CA != 0)
            continue;
        x = car->reckon_RWA_x;
        y = car->reckon_RWA_y;
        z = car->reckon_RWA_z;
        xy = x * x + y * y;
        zz = z * z;
        car->magvel = sqrtf(zz + xy);
    }

    car_controls();

    /* local players. n is the result of the replay step: written only in
     * mode 2, read by the "step again" test in every mode, kept across players
     * (0 on entry). */
    n = 0;
    for (p = 0; p < local_player_count; p++) {
        const PlayerRec *player = &ARRAY_AT(players, p);
        Car *car = &ARRAY_AT(cars, player->car_slot);
        s32 again = 0;

        if (race_seat_drone_driven(player->car_slot))
            continue;   /* the AI drives this seat's car now: the round robin below steps it (race_seats.h) */

        for (;;) {
            s32 mode = game_mode;
            s32 ci;

            if (mode == GAME_MODE_REPLAY) {
                s32 f;

                n = race_replay_step(p, &delta_time);
                if (n < 0)
                    break;
                f = car->fastin_lasttime + 1;
                car->fastin_lasttime = f;
                car->fastin_modeltime = delta_time;
                car->clock = (f32)f * delta_time;
            } else {
                car_timebase(car, tick_length);
            }
            car_auto_clutch(car);

            if (car->reset_pressed != 0) {
                mode = game_mode;
                if ((mode != GAME_MODE_BATTLE || car->enabled != 0)
                    && (gstate & GSTATE_RACING)
                    && car->respawn == -1) {
                    const CarData *rec = &ARRAY_AT(game_car, player->car_slot);

                    if (rec->place_locked == 0 && rec->pl_excluded == 0 && race_over.flag == 0) {
                        s32 go = 1;

                        if (elimination_rule != 0)
                            go = car->magvel < RESET_SPEED_LIMIT && rec->clear == 0;
                        if (go) {
                            if (mode == GAME_MODE_STUNT)
                                pp_stunt_abort(p);
                            car->reset_requested = 1;
                            car_respawn_start(player->car_slot, 0);
                        }
                    }
                }
            }

            ci = player->car_slot;
            if (ARRAY_AT(game_car, ci).pl_excluded < 2)
                car_update(ci);
            else
                phys_phase_a_tail(car);

            if (game_mode == GAME_MODE_REPLAY && !again && n > 0) {
                again = 1;
                continue;
            }
            break;
        }
    }

    /* AI schedule */
    col = (s16)(ai_sched_col + 1);
    ai_sched_col = col;
    row = ai_sched_row;
    if (ai_schedule_entry(row, col) == -1) {   /* rows past the original's 7: race_seats.h */
        ai_sched_col = 0;
        ai_sched_row = track_state_block.sched_row;
        row = ai_sched_row;
    }
    per_tick = ai_schedule_entry(row, ai_sched_col);
    if (per_tick > 0) {
        s16 k;

        for (k = 0; k < per_tick; k = (s16)(k + 1)) {
            Car *car = &ARRAY_AT(cars, ARRAY_AT(ai_list, track_state_block.ai_cursor).car_index);

            car_timebase(car, tick_length);
            car_update(car->slot);
            track_state_block.ai_cursor = (s16)(track_state_block.ai_cursor + 1);
            if (!(track_state_block.ai_cursor < ai_count))
                track_state_block.ai_cursor = 0;
        }
    }
    if (track_state_block.ai_cursor == 0)
        pp_players_race_update();
    pp_snd_listeners_update();
}
