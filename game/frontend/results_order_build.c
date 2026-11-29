/*
 * results_order_build — builds the finishing order of the players for the results screen.
 *
 * First formats the times of the four cars into digits (time_to_digits: the finish time of cars that locked their place, otherwise the race clock).
 * Then it fills results_order_slots (6 entries) with -1 and orders the cars by place: the human players take the entries from the end of the table
 * backwards, then the remaining active cars follow in place order.
 *
 * ROM: 0x80105B74 (564 bytes)
 */
#include "native/types.h"
#include "native/array_idx.h"
#include "race/race_seats.h"
s32 pp_time_to_digits(f32 value, u8 *out, u8 format);

s32 pp_results_order_build(Blit *blit)
{
    s32 k;
    s16 i;
    s16 j;
    s16 idx;
    s16 num;
    s16 by_place[RACE_SEATS];    /* the car slot of each place: the original kept these in its frame (6 there) */

    (void)blit;
    for (k = 0; k < 4; k++) {
        const CarData *gc = &game_car[array_idx(k, RACE_SEATS)];
        /* the digits of car k (time_digits[k]) */
        pp_time_to_digits(gc->place_locked == 1 ? gc->fintime : race_clock, (u8 *)&time_digits[k], 102);
    }
    for (i = 0; i < (race_car_limit() > ORIGINAL_RACE_CARS ? RACE_SEATS : ORIGINAL_RACE_CARS); i++) {   /* 6, or every seat of a larger match */
        results_order_slots[i] = -1;
    }
    num = num_cars;
    for (i = 0; i < num; i++) {
        idx = 0;
        for (j = 0; j < num; j++) {
            idx = cars[array_idx(j, RACE_SEATS)].slot;
            if (i == game_car[array_idx(idx, RACE_SEATS)].place) {
                break;
            }
        }
        by_place[array_idx(i, RACE_SEATS)] = idx;
    }
    i = 0;
    for (j = 0; j < local_player_count; j++) {
        results_order_slots[array_idx(num - j - 1, RACE_SEATS)] = (s8)players[array_idx(j, RACE_SEATS)].car_slot;    /* the car slot of the player */
    }
    for (; i < num; i++) {
        idx = by_place[array_idx(i, RACE_SEATS)];
        if (cars[array_idx(idx, RACE_SEATS)].kind == 1) {
            results_order_slots[array_idx(num - j - 1, RACE_SEATS)] = (s8)idx;
            j++;
        }
        if (j == num) {
            break;
        }
    }
    results_order_built = 1;
    return 1;
}
