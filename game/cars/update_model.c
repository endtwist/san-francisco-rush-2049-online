/*
 * update_model -- per-frame update of one car.
 *
 * The car is cars[index] (Car) and its game record game_car[index] (CarData); the record points at a human player's control record through pl_input,
 * null means the car is AI driven. A car whose record state (pl_excluded) is 1 and that has stopped or is flagged inactive is retired: the state
 * becomes 2, its list entries are removed (AI cars are shifted out of the AI list) and the function returns. Otherwise it runs crash_wreck_timer and
 * check_if_finished_resurrecting, resets sound and state through car_sound_reset and race_car_reset, and scales the car's respawn factor. While the car
 * is in a respawn flight (respawn >= 0) it calls update_resurrecting_car; otherwise, when the car is active (selected), it runs sym (preceded by
 * ai_drive for AI cars) and for players derives a level from the motion sums and stores it in the player's pak request byte. Both paths end with
 * race_car_snapshot. It then updates car sounds (except for non-zero net nodes in mode 2), sets the appearance bits, and makes the car collidable
 * again after a grace period (5 seconds, or k_car.collidable_grace_modes_5_6 in modes 5 and 6).
 *
 * In game mode 2 a net player's slot (ghost_binds[slot]) leads through its entry and the entry's image to the ghost header, whose `loaded` byte decides
 * whether the player's level is derived.
 *
 * ROM: 0x800E56F8
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "race/race_seats.h"


void pp_update_model(s32 index);
void crash_wreck_timer(s32 index);
void pp_check_if_finished_resurrecting(Car *car);
void car_sound_reset(s16 arg0);
void race_car_reset(s32 action_w, s32 index_w);
void update_resurrecting_car(Car *m);
void sym(Car *car);
void ai_drive(Car *car);
void race_car_snapshot(s32 car_index, s32 unused);
void car_sound_update(Car *model);

/* the bits of a float */
static s32 f32_bits(f32 f)
{
    s32 w;

    memcpy(&w, &f, sizeof w);
    return w;
}

/* game mode 2: the net player's slot (ghost_binds), when there is one, leads through its entry and the entry's image to the ghost header, whose `loaded`
 * byte is signed; the player's level is only derived when there is no slot or that byte is negative */
static int net_slot_free(s32 slot)
{
    const PakEntrySlot *node = ARRAY_AT(ghost_binds, slot).slot;

    if (node == NULL)
        return 1;
    return node->entry->image->header->loaded < 0;
}

/* the level a human player's car gets from its motion (the pak request byte) */
static void player_level_set(Car *car, CarData *rec, PlayerRec *pl)
{
    s32 var_a0 = pp_f2i_s32((fabsf(car->F_x) + fabsf(car->F_y)) + fabsf(car->F_z));
    s32 level = 0;
    s8 ctrl;

    if (game_mode == 6) {
        var_a0 = pp_div_s32(var_a0, 2);
        if (rec->clear == 1) {
            var_a0 = var_a0 + 100000;
        } else {
            s32 scaled = rec->pl_last_hit * 100000;

            rec->pl_last_hit = 0;
            var_a0 = var_a0 + pp_div_s32(scaled, 800);
        }
    }
    while (level < 36 && var_a0 >= pak_level_thresholds[level])
        level++;
    ctrl = (s8)pl->profile->slot->ctrl[10];   /* the player's profile slot: ctrl byte 10 */
    if (ctrl == 0) {
        level = 0;
    } else if (ctrl == 1) {
        level = level - 4;
        if (level < 0)
            level = 0;
    }
    seat_rumble_request_set(pl->port, level);   /* every seat's request, for the machine that watches it (race_seats.h view seat) */
    if (pl->port >= ORIGINAL_PORTS)   /* a seat pad (race_seats.h): a remote player's controller has no accessory here */
        return;
    ARRAY_AT(paks, pl->port).request = (s8)level;
}

/* the rumble request of a player's controller goes off; a seat pad (a remote player's, race_seats.h) has no accessory here */
static void rumble_request_clear(const PlayerRec *pl)
{
    seat_rumble_request_set(pl->port, 0);
    if (pl->port < ORIGINAL_PORTS)
        ARRAY_AT(paks, pl->port).request = 0;
}

void pp_update_model(s32 index)
{
    s32 i = (s32)(index);
    CarData *rec = &ARRAY_AT(game_car, i);
    PlayerRec *pl = rec->pl_input;
    Car *car = &ARRAY_AT(cars, i);

    if (rec->pl_excluded == 1 && (car->magvel < 5.0f || car->selected == 0)) {
        rec->pl_excluded = 2;
        rec->clear = 0;
        car->enabled = 0;
        car->selected = 0;
        car->magvel = 0.0f;
        if (pl != NULL) {
            s32 multi = ai_schedule_multi_human_rows();   /* 7, or 0 in a larger match (race_seats.h) */

            if (multi > 0 && track_state_block.sched_row >= multi)
                track_state_block.sched_row = (s16)(track_state_block.sched_row - multi);
            rumble_request_clear(pl);
            return;
        }
        {
            s32 idx = track_state_block.ai_cursor;
            s32 last = ai_count - 1;

            for (; idx < last; idx++)
                ARRAY_AT(ai_list, idx).car_index = ARRAY_AT(ai_list, idx + 1).car_index;
            ai_count = (s16)last;
            track_state_block.ai_cursor = (s16)(track_state_block.ai_cursor - 1);
            track_state_block.sched_row = (s16)(track_state_block.sched_row - 1);
        }
        return;
    }
    crash_wreck_timer((s16)i);
    pp_check_if_finished_resurrecting(car);
    if (rec->clear == 2 && rec->pl_excluded <= 0) {
        car_sound_reset((s16)i);
        race_car_reset(2, (s16)i);
    } else if (car->enabled != 0 && rec->pl_excluded >= 2) {
        car->enabled = 0;
    }
    {
        f32 factor = (car->scale * car->time_boost) * ((f32)car->roadboost * k_car.roadboost_scale + 1.0f);

        car->time_fudge = factor;
        car->fastin_modeltime = car->fastin_modeltime * factor;
    }
    if (car->respawn >= 0) {
        update_resurrecting_car(car);
        if (pl != NULL && (gstate & 4194304))
            rumble_request_clear(pl);
        race_car_snapshot(i, f32_bits(car->clock));
    } else if (car->selected != 0) {
        if (pl != NULL && !race_seat_drone_driven(i)) {   /* a human seat the AI drives now runs the drone's step (race_seats.h) */
            sym(car);
            if ((gstate & 4194304) && (game_mode != 2 || net_slot_free(car->slot)))
                player_level_set(car, rec, pl);
        } else {
            ai_drive(car);
            sym(car);
        }
        race_car_snapshot(i, f32_bits(car->clock));
    }
    if (game_mode != 2 || car->slot == 0)
        car_sound_update(car);
    if (car->enabled != 0) {
        car->flags = car->flags | 112;
    } else {
        u32 v = car->flags;

        if (!(v & 16))
            car->flags = v & ~96u;
    }
    if (car->done_b == 0) {
        f32 var_f0;
        u8 kind;

        if (car->respawn >= 0) {
            var_f0 = 0.0f;
            rec->collide_time = car->clock;
        } else {
            var_f0 = car->clock - rec->collide_time;
        }
        /* (game_mode != 6 || game_mode != 5) is always true */
        if ((race_over.flag != 0 || var_f0 >= 5.0f || ((game_mode == 6 || game_mode == 5) && k_car.collidable_grace_modes_5_6 < var_f0)) &&
            ((kind = ARRAY_AT(slots, car->slot).kind) == 0 || kind == 6)) {
            car->done_a = 1;
            car->done_b = 1;
            rec->collide_time = 0.0f;
        }
    }
}
