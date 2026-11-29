/*
 * target_knockdown_start — starts the knock-down of a hit target.
 *
 * Sets the target state to 7 and allocates an effect node using the type's
 * callback with the timer from target_knockdown_time. The target's direction is the car
 * velocity times 0.125, normalised into the target matrix. Clears flag bits 1
 * and 2, links the node into freelist and plays the hit sound.
 *
 * ROM: 0x8010D9CC (300 bytes)
 * Native: Target and EffectNode records; the direction handed to LookInDir is a local with a pseudo address.
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "race/race_seats.h"
EffectNode *effect_node_alloc(void);
void LookInDir(const f32 *dir, f32 (*m)[3]);
s32 car_sfx_play_at(s32 sound, s32 slot, const f32 *position, u8 mode);

void pp_target_knockdown_start(Target *t);

void pp_target_knockdown_start(Target *t)
{
    const ObjectModel *info = &object_models[array_idx(t->type, 131)];
    EffectNode *node;

    t->state = 7;
    node = effect_node_alloc();
    if (node != NULL) {
        const CarData *car;
        f32 dir[3];

        node->count = 0;
        node->callback = info->animation;
        node->link = t;
        node->value = target_knockdown_time;
        car = &game_car[array_idx(t->slot, RACE_SEATS)];
        dir[0] = car->vel[0] * 0.125f;
        dir[1] = car->vel[1] * 0.125f;
        dir[2] = car->vel[2] * 0.125f;
        LookInDir(dir, (f32 (*)[3])t->uv);
        t->flags = (u8)(t->flags & ~6);
        node->next = freelist;
        freelist = node;
        car_sfx_play_at((u32)info->trackA, (s32)t->slot, t->soundPos, 2);
    }
}
