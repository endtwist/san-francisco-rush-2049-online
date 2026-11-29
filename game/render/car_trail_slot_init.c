/*
 * car_trail_slot_init — sets up one trail visual slot (index idx) of a car.
 *
 * The slot is slot 16 + idx of the car's scene-node slot table (car_native.h). In game modes 2 and 6, or when the car's s7CA word is nonzero, it
 * only clears the callback. Otherwise it sets the callback (car_visuals_update), the car and the index, creates a scene object with a texture id
 * from the texframes table (base 224), poses it at a height read from the per-car-type table car_trail_offset[].offset_y, hides it and calls
 * car_vis_flag_clear for the slot. The pose vector is a local passed to scene_node_pose_set. A slot above the six cars, or a trail slot index past
 * the 21 slots of the table, is a fault (the original wrote into whatever followed the table).
 *
 * ROM: 0x800B0A88 (448 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "car_native.h"

s32 scene_node_create_owned(s32 id, s16 layer, s16 parent, s32 flags, s16 row, s16 col, s32 dynamic);
void scene_node_pose_set(s16 node, const f32 *pos, const f32 *mat);
void scene_node_hide(s32 node, s32 mode, u32 views);
void car_vis_flag_clear(s16 car, s16 which);

#define TRAIL_FIRST 16   /* the trail slots follow the 16 slots before them in the table */
/* the texture ids of the trail objects are entries 224 + 4 * parameter + idx of the texframes table; the model holds that stretch of the table
 * as texframes[218 ...]; the first trail entry is 224 */
#define TRAIL_TEX_FIRST 6

void pp_car_trail_slot_init(s16 slot, s16 idx)
{
    CarSlot *entry = &car_slot_table(slot)[array_index(TRAIL_FIRST + idx, CAR_SLOT_COUNT, __LINE__)];
    const Car *car = &ARRAY_AT(cars, slot);
    s32 type;
    s32 tex;
    f32 pos[3];

    if (game_mode == 2 || game_mode == 6 || car->s7CA != 0) {
        entry->cb = 0;
        return;
    }
    entry->cb = pp_car_visuals_update;
    entry->index = slot;
    entry->idx = idx;
    type = car->car_type;
    pos[0] = 0.0f;
    pos[2] = 0.0f;
    pos[1] = ARRAY_AT(car_trail_offset, type).offset_y;
    tex = race_seat_wing(slot, type) * 4 + idx;   /* the slot's wing row; a remote seat's own (race_seats.h) */
    entry->handle = (s16)scene_node_create_owned((s32)ARRAY_AT(texframes, 218 + tex + TRAIL_TEX_FIRST).res_id, 15, ARRAY_AT(car_part_slots, slot).model_nodes[0], 0, (s32)slot, -1, 1);
    scene_node_pose_set(entry->handle, pos, NULL);
    scene_node_hide(entry->handle, 1, 15);
    car_vis_flag_clear(slot, idx);
}
