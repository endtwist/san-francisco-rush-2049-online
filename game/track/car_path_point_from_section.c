/*
 * car_path_point_from_section — looks up a car's path point from its section.
 *
 * Sets the low half of the car's nav_point (CarData) from the checkpoint table: the entry is
 * the car's route path (the high half of route) in the nine path-point words of the checkpoint
 * record cars[index].last_cp. The two halves of nav_point and route are s16 values the model holds
 * as the 32-bit words they sit in, so they are read and written with explicit shifts.
 *
 * ROM: 0x800C4078 (112 bytes)
 */
#include <stddef.h>
#include "native/array_idx.h"
#include "native/types.h"
#include "race/race_seats.h"

/* the nine s16 path-point words of a checkpoint record are consecutive */
_Static_assert(offsetof(Checkpoint, first_point_alt) == offsetof(Checkpoint, first_point) + 2 &&
               offsetof(Checkpoint, second_point) == offsetof(Checkpoint, first_point) + 8 &&
               offsetof(Checkpoint, second_point_rest) == offsetof(Checkpoint, first_point) + 10,
               "Checkpoint path points are not nine consecutive s16");

void car_path_point_from_section(s16 index);

void car_path_point_from_section(s16 index)
{
    CarData *gc = &game_car[ARRAY_IDX(index, RACE_SEATS)];
    s16 *points = &checkpoints[ARRAY_IDX(cars[ARRAY_IDX(index, RACE_SEATS)].last_cp, 10)].first_point;
    s16 slot = (s16)(gc->route >> 16);                          /* the high half of route */
    s16 point = points[ARRAY_IDX(slot, 9)];

    gc->nav_point = (s32)(((u32)gc->nav_point & 0xFFFF0000u) | (u16)point);   /* the low half of nav_point */
}
