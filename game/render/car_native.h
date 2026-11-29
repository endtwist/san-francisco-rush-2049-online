/*
 * car_native.h -- the per-car tables of game/render.
 *
 * The 21 scene-node slots of a car (CarSlot) are one root per car (car_slots_0 .. car_slots_5), so a car index picks the table; slots 1 to 5 are
 * the five part slots car_part_slots_init sets up. A car is named by its index.
 */
#ifndef CAR_NATIVE_H
#define CAR_NATIVE_H
#include "native/types.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/layout_callbacks.h"
#include "race/race_seats.h"

#define CAR_SLOT_COUNT 21
#define CAR_COUNT 6

/* The callback of a car slot (CarSlot.cb, NULL: none) is a CarSlotFn called with the slot and the operation (0 hides what the slot shows, 1 updates it).
 * The functions the slot initialisers store (a callback whose own signature differs from CarSlotFn is stored as its NAME_cb of layout_callbacks.h): */
void pp_car_spark_bottom_update(CarSlot *slot, s16 enable);
void pp_car_spark_update_tire0(CarSlot *slot, s16 enable);
void pp_car_spark_update_tire1(CarSlot *slot, s16 enable);
void pp_car_spark_update_tire2(CarSlot *slot, s16 enable);
void pp_car_spark_update_tire3(CarSlot *slot, s16 enable);
void pp_anim_state_update(CarSlot *v, s16 op);
void car_shadow_quad_update(CarSlot *v, s16 op);
void car_anim_slot_update(CarSlot *record, s16 mode);
void pp_car_visuals_update(CarSlot *v, s16 op);
void pp_car_draw_cb(CarSlot *ent, s16 alive);

/* The slots of car `car`. The original's six rows of 21 slots lie one per car record (car_slots_1 - car_slots_0 apart); cars 6 .. 15 are the online
 * version's host-only seat rows (race_seats.h); a car past those names the 21 slots its row address names (overrun_row). */
static inline CarSlot *car_slot_table(s32 car)
{
    switch (car) {
    case 0: return car_slots_0;
    case 1: return car_slots_1;
    case 2: return car_slots_2;
    case 3: return car_slots_3;
    case 4: return car_slots_4;
    case 5: return car_slots_5;
    default:
        if ((u32)car < RACE_SEATS) return car_slots_seat_row(car);   /* a seat of the online version's 16 (race_seats.h) */
        return (CarSlot *)overrun_row(car_slots_0, car_slots_1, CAR_SLOT_COUNT * sizeof(CarSlot), (u32)car, __LINE__);
    }
}

#endif
