/*
 * blink_resurrecting_cars -- per-frame blink of cars that have just respawned.
 *
 * For each of the six cars that is in the game and whose game record has data_valid set: while the record's collidable flag is 0, counts down
 * collide_state. When it goes below 0, steps the blink phase (collide_count): on an odd phase it resets the countdown and clears bit 3 (value 8)
 * of the car's flags; otherwise it reloads the countdown from the integer part of the time since collide_time (car clock minus collide_time): 0 or 1
 * gives 2, 2 or 3 gives 1, anything else 0. Bit 3 is set again only while the record's pl_excluded is not positive. If collidable is set, bit 3 is
 * cleared.
 *
 * ROM: 0x800CFCA8
 */
#include "native/types.h"
#include "race/race_seats.h"

void blink_resurrecting_cars(void);

void blink_resurrecting_cars(void)
{
    s16 i;
    for (i = 0; i < race_car_slots(); i++) {
        Car *car = &cars[i];
        CarData *gc = &game_car[i];
        f32 elapsed;
        if (car->in_game == 0)
            continue;
        if (gc->data_valid == 0)
            continue;
        if (gc->collidable != 0) {
            car->flags &= ~8;
            continue;
        }
        gc->collide_state = (s8)(gc->collide_state - 1);
        elapsed = car->clock - gc->collide_time;
        if (gc->collide_state >= 0)
            continue;
        gc->collide_count = (s8)(gc->collide_count + 1);
        if (gc->collide_count & 1) {
            gc->collide_state = 0;
            car->flags &= ~8;
        } else {
            switch ((u32)pp_f2i_s32(elapsed)) {
            default:
                gc->collide_state = 0;
                break;
            case 0:
            case 1:
                gc->collide_state = 2;
                break;
            case 2:
            case 3:
                gc->collide_state = 1;
                break;
            }
            if (gc->pl_excluded <= 0)
                car->flags |= 8;
        }
    }
}
