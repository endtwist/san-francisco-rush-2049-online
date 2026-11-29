/*
 * target_pickup_collect — handles a car collecting a pickup target.
 *
 * Clears flag bit 4 of the target. If the car's view slot (game_car[slot].view_slot) is non-negative and track_coin_collected accepts the pickup
 * number, it calls track_coin_mark_collected for the player, hides the target's two scene nodes for that car, clears the car's bit in the missing
 * mask and, when the mask becomes 0, flags the target 0x80 (finished). It then plays the pickup sound.
 *
 * NEW (the online version): in an online match (view_pass_isolation) the collector is the car's player (race_player_of_car), the coin's
 * missing mask is by player as coin_object_update makes it, and the nodes are hidden in the views of this machine that watch the car.
 *
 * ROM: 0x8010DF90 (364 bytes)
 * Native: Target and TargetData records (the coin data the target points to); the callees take the node and car numbers.
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "race/race_seats.h"
#include "native/view_pass.h"
void scene_node_hide(s32 node, s32 mode, u32 views);
u32 track_coin_collected_of_player(s32 index, s32 bit);   /* track/track_coin_collected.c */
void pp_track_coin_mark_collected(s32 index, s32 bit);   /* math/track_coin_mark_collected.c */
s32 car_sfx_play_at(s32 sound, s32 slot, const f32 *position, u8 mode);

void pp_target_pickup_collect(Target *t);

void pp_target_pickup_collect(Target *t)
{
    s8 slot = t->slot;
    TargetData *data;

    t->flags = (u8)(t->flags & 0xFB);
    data = t->data;
    /* NEW (online): the collector is the car's player, not its view (an online machine has a view only for the car it watches) */
    s32 player = view_pass_isolation ? race_player_of_car(slot) : game_car[array_idx(slot, RACE_SEATS)].view_slot;

    if (player >= 0 && track_coin_collected_of_player((s32)slot, (s32)data->coin) == 0) {
        s32 bit = 1 << (player & 31);
        u32 views = view_pass_isolation ? race_view_bits_of_car(slot) : (u32)bit;   /* hidden in the views that watch the collector */

        pp_track_coin_mark_collected((s32)t->slot, (s32)data->coin);
        scene_node_hide((u32)t->node, 1, views);
        scene_node_hide((u32)data->handle, 1, views);
        data->mask = (u16)(data->mask & ~bit);
        if (data->mask == 0)
            t->flags = (u8)(t->flags | 128);
        car_sfx_play_at((u32)object_models[array_idx(t->type, 131)].trackA, (s32)t->slot, t->soundPos, 2);
    }
}
