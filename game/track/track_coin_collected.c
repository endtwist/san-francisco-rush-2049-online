/*
 * track_coin_collected — tests the saved collected flag of a coin for a player.
 *
 * Returns 1 when HUD flag 8 of gstate is set. For the track selector in 0 to 5 it returns bit "bit" of the
 * coins word of that track in the player's save data; for 14 to 17 the coins word of stunt block (selector -
 * 14). Other selectors return 1. The data comes from the player's reference record (its car's profile object)
 * or, without one, from the profile slot of the car the player drives.
 *
 * The profile is the typed chain of the model: the player's handle (players[i].profile, a default_car entry;
 * without one the entry of the player's port) -> its ProfileSlot -> the slot's data link (ProfileSlot.next) ->
 * the ProfileBlock (ProfileData.data), the note image of the profile. The coins words are big-endian halfwords
 * of the block's byte regions (the PROFILE_* constants give the first track and stunt block, their size and the
 * coins offset in a block). A slot that has no object or no block (the original read through address 0) is a
 * fault; a reference record without a data link returns 1 on the track branch. As in the original, the player record is looked up only after the
 * gstate test and only for a track or stunt selector (attract mode returns 1 for any car slot: a viewed demo car can be slot 4 or 5).
 *
 * ROM: 0x800F7A98 (392 bytes)  track_coin_collected_of_player
 */
#include "native/types.h"
#include "native/array_idx.h"
#include "native/profile_blk.h"
#include "race/race_seats.h"

#define PROFILE_TRACK_BASE 0x8Cu        /* first track block of the profile image */
#define PROFILE_TRACK_SIZE 96u
#define PROFILE_TRACK_COINS 0x5Cu
#define PROFILE_STUNT_BASE 0x50Cu       /* first stunt block */
#define PROFILE_STUNT_SIZE 64u
#define PROFILE_STUNT_COINS 0x3Cu

u32 track_coin_collected_of_player(s32 index, s32 bit);

/* the coins halfword at byte `off` of the slot's profile block */
static u32 coins_at(const ProfileSlot *slot, u32 off)
{
    return pb_get16(pb_at(pb_data(slot), off, 2));
}

u32 track_coin_collected_of_player(s32 index, s32 bit)
{
    u32 mask = 1u << (bit & 31);
    const PlayerRec *player;
    s32 selector;

    if (gstate & 8)
        return 1;
    selector = track_index;
    if (selector >= 0 && selector < 6) {
        const ProfileSlot *slot;

        player = &players[array_idx(index, RACE_SEATS)];
        if (player->profile == NULL) {
            slot = default_car[array_idx(player->port, 4)].slot;
        } else {
            slot = player->profile->slot;
            if (slot->next == NULL)
                return 1;
        }
        return coins_at(slot, PROFILE_TRACK_BASE + (u32)selector * PROFILE_TRACK_SIZE + PROFILE_TRACK_COINS) & mask;
    }
    if (selector >= 14 && selector < 18) {
        const ProfileSlot *slot;

        player = &players[array_idx(index, RACE_SEATS)];
        slot = player->profile == NULL ? default_car[array_idx(player->port, 4)].slot : player->profile->slot;
        return coins_at(slot, PROFILE_STUNT_BASE + (u32)(selector - 14) * PROFILE_STUNT_SIZE + PROFILE_STUNT_COINS) & mask;
    }
    return 1;
}
