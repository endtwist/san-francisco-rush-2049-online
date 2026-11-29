/*
 * target_hit_turn_start — starts the turn reaction of a hit target.
 *
 * Sets the target state to 7 and allocates an effect node that runs the
 * type's visual callback (the object_models entry of its type) with a
 * frame time of 1/30. If the hitting car's velocity points along the target's
 * direction the target matrix is turned half a circle about y. Clears flag
 * bits 2 and 4, links the node into the active list freelist and plays the
 * type's hit sound.
 *
 * ROM: 0x8010DBB8 (324 bytes)
 * Native: Target and EffectNode records; the car is game_car[slot] (a slot outside the six cars is a fault).
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "race/race_seats.h"
EffectNode *effect_node_alloc(void);
void mat3_rotate_y(f32 angle, f32 (*uv)[3]);
s32 car_sfx_play_at(s32 sound, s32 slot, const f32 *position, u8 mode);

void pp_target_hit_turn_start(Target *t);

void pp_target_hit_turn_start(Target *t)
{
    const ObjectModel *info = &object_models[array_idx(t->type, 131)];
    const CarData *car;
    EffectNode *v;
    f32 dot;

    t->state = 7;
    v = effect_node_alloc();
    if (v == NULL)
        return;
    v->count = 0;
    v->callback = info->animation;
    v->link = t;
    v->value = 0.0333333f;
    car = &game_car[array_idx(t->slot, RACE_SEATS)];
    dot = (car->vel[0] * t->uv[6] + car->vel[1] * t->uv[7]) + car->vel[2] * t->uv[8];
    if (dot > 0.0f)
        mat3_rotate_y(3.1415927f, (f32 (*)[3])t->uv);
    t->flags = (u8)(t->flags & ~6);
    v->next = freelist;
    freelist = v;
    car_sfx_play_at((u32)object_models[array_idx(t->type, 131)].trackA, (s32)t->slot, t->soundPos, 2);
}
