/*
 * player_coin_count — counts a player's coins for the current track and mode. Returns the coin count of player index, read from the player's profile
 * record for the current track (track_index) and mode. lane is the bit mask the count uses (0xFF00 or 0xFF). As in the original, the player
 * record is looked up only for a track (0..5) or stunt (14..17) selector.
 *
 * ROM: 0x800B78F0 (336 bytes)
 */
#include "native/types.h"
#include "native/array_idx.h"
#include "native/profile_types.h"
#include "race/race_seats.h"

u8 player_coin_count(s32 index, s32 lane, const ProfileOwner *owner);
s32 pp_unl_bitcount(u32 x, u8 n);

/* the player's profile selector: byte 1 of the first word of the record (big-endian) */
static u32 player_selector(const PlayerRec *player)
{
    return ((u32)player->car >> 16) & 0xFFu;
}

u8 player_coin_count(s32 index, s32 lane, const ProfileOwner *owner)
{
    s32 mode = track_index;
    u32 bits;
    s32 count;
    PlayerRec *player;

    if (mode >= 0 && mode < 6) {
        const ProfileResource *resource;

        player = &players[ARRAY_IDX(index, RACE_SEATS)];
        if (player->profile == NULL)
            player->profile = &default_car[ARRAY_IDX(player_selector(player), 4)];
        resource = owner->object->resource;
        if (resource == NULL)
            return 16;
        bits = resource->fields->track[mode].coins;
    } else if (mode >= 14 && mode < 18) {
        player = &players[ARRAY_IDX(index, RACE_SEATS)];
        if (player->profile == NULL)
            player->profile = &default_car[ARRAY_IDX(player_selector(player), 4)];
        bits = owner->object->resource->fields->stunt[mode - 14].coins;
    } else {
        bits = 0;
    }
    if (lane != 0) {
        u32 mask;

        if (lane == 1)
            mask = 65280;
        else
            mask = 255;
        bits = bits & mask;
    }
    count = pp_unl_bitcount(bits, 16);
    return (u8)count;
}
