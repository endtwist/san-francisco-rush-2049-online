/*
 * car_spark_update -- updates one car-attached flicker effect model (shared by the car spark slot callbacks).
 *
 * Takes the effect slot (state, model node handle, car index), an enable flag, an effect id (index into texframes), a position and a direction. When
 * enabled and bit 8 of gstate is clear: from the hidden state (-1) with the flag set the state becomes 0 and the model is placed at the car record's
 * position (game_car[].V) with the given direction, scaled by speed/100 when the car's speed (magvel) is below 100; while shown with the flag set it is
 * placed again and the state steps up, jumping to a random 2 to 5 when it reaches 3; with the flag clear it counts down (4 or more drops to 3). The
 * state is capped at 5. State 0 or more shows the model and sets its texture from effect_texture_ids[state]; otherwise (or when disabled) the model is
 * hidden and the state is -1.
 *
 * The slot is a CarSlot, the car record a CarData, the node's transform an Xform. The file carries local helpers for showing a node, the random
 * generator and placing a node.
 *
 * ROM: 0x8008B69C
 */
#include "native/array_idx.h"
#include "physics/car_spark.h"
#include "render/car_native.h"
#include "race/race_seats.h"
#include "render/scene_native.h"

void scene_node_show(s32 node, s32 mode, u32 views);
void scene_node_hide(s32 node, s32 mode, u32 views);
void LookInDir(const f32 *dir, f32 (*m)[3]);
void mat3_scale(const f32 (*src)[3], f32 (*dst)[3], f32 scale);
s32 model_part_set(u16 id, s16 part, u16 value);   /* render/model_part_set.c */

/* shows (flag set) or hides the slot's model node; returns the flag */
static s32 spark_show_set(s32 flag, const CarSlot *slot)
{
    if (flag)
        scene_node_show(slot->handle, 0, 15);
    else
        scene_node_hide(slot->handle, 1, 15);
    return flag;
}

/* steps the shared random generator: 15 bits from bit 16 */
static s32 rand_step(void)
{
    seed.state = (s32)((u32)seed.state * 1103515245u + 12345u);
    return (seed.state >> 16) & 32767;
}

/* a random float in [0, max) */
static f32 random_f32(f32 max)
{
    f32 rannum;

    rannum = ((f32)(rand_step() & 32767) * max) / 32768.0f;
    return rannum;
}

/* the transform of a scene node */
static Xform *model_mat(s16 node)
{
    return SCENE_NODE(node).obj;
}

/* orients the node: the position holds (x, y, z) while LookInDir builds the matrix from it, then it takes (nx, ny, nz) */
static void node_orient_place(s32 node, f32 x, f32 y, f32 z, f32 nx, f32 ny, f32 nz)
{
    Xform *v;

    v = model_mat((s16)node);
    v->pos_x = x;
    v->pos_y = y;
    v->pos_z = z;
    LookInDir(&v->pos_x, (f32 (*)[3])v->m);
    v->pos_x = nx;
    v->pos_y = ny;
    v->pos_z = nz;
}

/* places the model at the car's position along (dx, dy, dz) and scales it by speed / 100 below a speed of 100 */
static void spark_place(const CarSlot *slot, f32 dx, f32 dy, f32 dz)
{
    s32 car = (s32)array_idx(slot->index, RACE_SEATS);
    s16 t;
    Xform *m;

    node_orient_place(slot->handle, game_car[car].V[0], game_car[car].V[1], game_car[car].V[2], dx, dy, dz);
    t = (s16)pp_f2i_s32(cars[car].magvel);
    if (t < 100) {
        m = model_mat(slot->handle);
        mat3_scale((const f32 (*)[3])m->m, (f32 (*)[3])m->m, (f32)t / 1.0e2f);
    }
}

void pp_car_spark_update(CarSlot *slot, s32 on, s32 id, f32 dx, f32 dy, f32 dz, s16 update)
{
    if (update != 0 && !(gstate & 8) && !(slot->state < 0 && on == 0)) {
        if (slot->state < 0) {
            slot->state = 0;
            spark_place(slot, dx, dy, dz);
        } else if (on != 0) {
            spark_place(slot, dx, dy, dz);
            slot->state = (s16)(slot->state + 1);
            if (slot->state >= 3)
                slot->state = pp_f2i_s16(random_f32(4.0f) + 2.0f);
        } else if (slot->state >= 4) {
            slot->state = 3;
        } else {
            slot->state = (s16)(slot->state - 1);
        }
        if (slot->state >= 6)
            slot->state = 5;
        if (spark_show_set(slot->state >= 0, slot) != 0) {
            model_part_set((s32)texframes[array_idx(id, 386)].res_id, 0, (s32)effect_texture_ids[array_idx(slot->state, 10)]);
            return;
        }
    }
    scene_node_hide(slot->handle, 1, 15);
    slot->state = -1;
}
