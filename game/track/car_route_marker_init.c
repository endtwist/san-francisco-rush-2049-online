/*
 * car_route_marker_init — resets a car's route marker to a path point.
 *
 * In the car record game_car[car->slot] (CarData) it stores the point index in the high half of
 * nav_point and -1 in the low half (the model holds the halves as one s32, so the shifts are
 * explicit), race_clock in nav_switch_time, 20.0 in nav_along and 0.0 in nav_across.
 *
 * ROM: 0x800C4C9C (92 bytes)
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "race/race_seats.h"

void car_route_marker_init(const Car *car, s16 point);

void car_route_marker_init(const Car *car, s16 point)
{
    CarData *gc = &game_car[ARRAY_IDX(car->slot, RACE_SEATS)];

    gc->nav_point = (s32)(((u32)(u16)point << 16) | 0xFFFFu);   /* high half = point, low half = -1 */
    gc->nav_switch_time = race_clock;
    gc->nav_along = 2.0e1f;
    gc->nav_across = 0.0f;
}
