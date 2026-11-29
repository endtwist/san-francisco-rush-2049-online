/*
 * race_car_reset — resets one car.
 *
 * Action 0 resets the car in place, with the camera back to the slot's setting (the slot's selection byte, 0 in game mode 2).
 * Any other action respawns it with the replay or attract camera (6 in game mode 2, else the index + 6). Action 2 takes the car
 * out of the race when the elimination rule byte is set and the record's pl_excluded byte is clear: the byte becomes 1, the
 * car's enabled byte 0, race_finish_place gets the index and the record's time word, selected becomes 1 and the function ends.
 * Otherwise a negative pl_excluded byte is cleared, selected is cleared, the camera is set, the car is placed (on its path for
 * action 0, then race_respawn_place), the record's clear byte is cleared and the car's force and wheel words are zeroed in the
 * order of the original. The car sounds restart unless it is game mode 2 with a non-zero slot field. For a slot of kind 6
 * (battle arena) a respawn sets the gear byte to 2 when the speed is at least 44 and to 1 otherwise, and the record's angle is
 * cleared. Last, the running word is set to 1. The action and the index are s16.
 *
 * ROM: 0x800E543C (700 bytes)
 *
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "race/race_seats.h"
void car_place_on_path(s16 mode, Car *state, s32 callbackFlag);   /* cars/car_place_on_path.c */
void car_sounds_start(Car *vehicle);
void race_finish_place(s32 slot, f32 t);   /* race/race.c */
void race_respawn_place(Car *car);         /* race/respawn.c */

void race_car_reset(s32 action_w, s32 index_w);

void race_car_reset(s32 action_w, s32 index_w)
{
    s32 action = (s16)action_w;
    s32 index = (s16)index_w;
    CarData *rec;
    Car *car;
    SlotStatus *slot;

    rec = &ARRAY_AT(game_car, index);
    car = &ARRAY_AT(cars, index);
    slot = &ARRAY_AT(slots, index);

    if (elimination_rule != 0 && rec->pl_excluded == 0 && action == 2) {
        rec->pl_excluded = 1;
        car->enabled = 0;
        race_finish_place(index, rec->time);
        car->selected = 1;
        return;
    }
    if (rec->pl_excluded < 0)
        rec->pl_excluded = 0;
    car->selected = 0;
    if (action == 0) {
        car->camera = game_mode == 2 ? 0 : (s16)grid_row_race(slot->start_place);   /* the place's grid row (race_seats.h) */
        car_place_on_path(0, car, 0);
    } else {
        car->camera = (s16)(game_mode == 2 ? 6 : grid_row_arena(index));
    }
    race_respawn_place(car);
    rec->clear = 0;
    car->tire3_traction = 0.0f;
    car->tire3_sideforce = 0.0f;
    car->wheel_d = 0.0f;
    car->tire2_traction = 0.0f;
    car->tire2_sideforce = 0.0f;
    car->wheel_c = 0.0f;
    car->tire1_traction = 0.0f;
    car->tire1_sideforce = 0.0f;
    car->wheel_b = 0.0f;
    car->level_vj_level = 0.0f;
    car->tire0_sideforce = 0.0f;
    car->tire0_traction = 0.0f;
    if (game_mode != 2 || car->slot == 0)
        car_sounds_start(car);
    if (slot->kind == 6) {
        if (action != 0)
            car->mainin_gear = (f32)car->speed >= 44.0f ? 2 : 1;
        rec->angle = 0.0f;
    }
    running = 1;
}
