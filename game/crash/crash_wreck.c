/*
 * crash_wreck_timer — advances the wreck state of one car each tick.
 *
 * Called for every car the car update processes; index is the car slot (s16). With rec = the car's CarData record and car
 * the car's Car, the state byte rec->clear works as follows. State 0: once the crash byte car->enabled is set and
 * rec->pl_excluded is not positive, it sets rec->respawn_event = -1 (the race frame update starts the explosion from that),
 * places the car on its path (car_place_on_path), moves to state 1 and stamps rec->wreck_time with the car clock. State 1:
 * after the car clock has advanced by more than 2.25 s in game mode 6 (battle), or 3.5 s otherwise, it moves to state 2,
 * which the car update acts on (respawn). Other states do nothing.
 *
 *   (forced variants for car 0: state 0 with the crash byte set and pl_excluded 0; state 1 with the clock exactly 3.5 s, and in battle 2.25 s, after the stamp)
 *
 * ROM: 0x800D138C (360 bytes)
 */
#include "native/types.h"
#include "native/array_idx.h"
#include "race/race_seats.h"

void car_place_on_path(s16 mode, Car *state, s32 callbackFlag);

void crash_wreck_timer(s32 index_w)
{
    s32 i = (s16)index_w;
    CarData *rec;
    Car *car;

    ARRAY_IDX(i, RACE_SEATS);
    rec = &game_car[i];
    car = &cars[i];
    if (rec->clear == 0) {
        if (rec->pl_excluded > 0)
            return;
        if (car->enabled == 0)
            return;
        rec->respawn_event = -1;
        car_place_on_path(2, car, 0);
        rec->clear = 1;
        rec->wreck_time = car->clock;
    } else if (rec->clear == 1) {
        f32 limit = game_mode == 6 ? 2.25f : 3.5f;
        f32 dt = car->clock - rec->wreck_time;
        if (limit < dt)
            rec->clear = 2;
    }
}
