/*
 * track_coin_mark_collected — sets a bit in the player's saved track record and saves the profile.
 *
 * Despite its name it does no interpolation. It does nothing while game state bit 3 (value 8) is
 * set. Otherwise, with `index` the slot in the player table and `bit` the coin number, it ORs
 * (1 << bit) into the coin mask of track rows track_index and track_index + 6 of the profile's
 * prog_a table (96-byte rows) when track_index is 0..5, or into the coin mask of row
 * track_index - 14 of prog_b (64-byte rows) when track_index is 14..17. The profile is the note
 * block of the default car of the player's port when the player has no profile handle, and the
 * handle's own block otherwise; in the handle case it also calls
 * profile_coins_commit(handle, track_index). The note holds the masks big-endian.
 *
 * ROM: 0x800F7C20 (528 bytes)
 */
#include "native/types.h"
#include "native/array_idx.h"
#include "native/loaders/nl_core.h"
#include "race/race_seats.h"

void pp_profile_coins_commit(ProfileRef *handle, u8 mode);

#define TRACK_ROW_BYTES 96u
#define TRACK_COINS 92u        /* the coin mask of a track row */
#define STUNT_ROW_BYTES 64u
#define STUNT_COINS 60u        /* the coin mask of a stunt row */

static void coins_or(u8 *coins, u32 mask)
{
    nl_put16(coins, (u16)(nl_be16(coins) | mask));
}

void pp_track_coin_mark_collected(s32 index, s32 bit)
{
    const PlayerRec *player = &players[ARRAY_IDX(index, RACE_SEATS)];
    s32 mode = track_index;
    u32 mask;
    ProfileBlock *profile;
    if (gstate & 8)
        return;
    if (mode >= 0 && mode < 6) {
        mask = 1u << (bit & 31);
        if (player->profile == NULL) {
            profile = default_car[ARRAY_IDX(player->port, 4)].slot->next->data;
            coins_or(&profile->prog_a[TRACK_ROW_BYTES * (u32)mode + TRACK_COINS], mask);
            coins_or(&profile->prog_a[TRACK_ROW_BYTES * (u32)(mode + 6) + TRACK_COINS], mask);
        } else if (player->profile->slot->next != NULL) {
            profile = player->profile->slot->next->data;
            coins_or(&profile->prog_a[TRACK_ROW_BYTES * (u32)mode + TRACK_COINS], mask);
            coins_or(&profile->prog_a[TRACK_ROW_BYTES * (u32)(mode + 6) + TRACK_COINS], mask);
            pp_profile_coins_commit((ProfileRef *)player->profile, (u8)mode);
        }
    } else if (mode >= 14 && mode < 18) {
        mask = 1u << (bit & 31);
        if (player->profile == NULL) {
            profile = default_car[ARRAY_IDX(player->port, 4)].slot->next->data;
            coins_or(&profile->prog_b[STUNT_ROW_BYTES * (u32)(mode - 14) + STUNT_COINS], mask);
        } else {
            profile = player->profile->slot->next->data;
            coins_or(&profile->prog_b[STUNT_ROW_BYTES * (u32)(mode - 14) + STUNT_COINS], mask);
            pp_profile_coins_commit((ProfileRef *)player->profile, (u8)mode);
        }
    }
}
