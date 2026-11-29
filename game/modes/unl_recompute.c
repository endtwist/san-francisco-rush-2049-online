/*
 * unl_recompute — recomputes every local player's unlock tables from their loaded profile.
 *
 * Despite its name it validates no network state. For each local player it rebuilds the
 * tables of unlocked cars (13 per player), tracks (19), circuits (4), transmissions (8),
 * engines (9), tires (5) and frames (6) from the profile's saved data: collected-coin bit
 * counts per track and cup, the sum of per-track totals, cup scores and stunt scores
 * against thresholds. The ALL CARS, ALL TRACKS and ALL PARTS
 * (cheat_allparts) cheat values, when 1, set the whole table. A player whose profile is not
 * loaded is skipped. The same function exists in game/unlocks as unl_recompute.
 *
 * ROM: 0x800F2A28 (2728 bytes)
 * Native: the profiles are the ProfileOwner chains of native/profile_types.h (one per player, built by profile_owner_build from players[i].profile), ending in the loader's NlProfile:
 * track[k].coins and .mileage, stunt[k].coins and .points, battle[k].points, and
 * circuit[k].first / second / third ; the unlock tables are the unlock_* rows,
 * the 19 track flags unlock_tracks[i] reached by index through unlock_track(); bit counts are the callee unl_bitcount.
 */
#include "pp_rt.h"
#include "native/types.h"
#include "race/race_seats.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/array_idx.h"
#include "native/profile_types.h"
#include "native/profile_view.h"
#include "modes/modes.h"

s32 pp_unl_bitcount(u32 x, u8 n);
void pp_unl_recompute(const ProfileOwner *const owners[4]);

/* flag j (0 .. 18) of player i's track unlock row */
static u8 *unlock_track(s32 i, s32 j)
{
    UnlockRec *r = &ARRAY_AT(unlock_tracks, i);

    switch (j) {
    case 0: return &r->track1_0_;
    case 1: return &r->track2;
    case 2: return &r->track3;
    case 3: return &r->track4;
    case 4: return &r->track5;
    case 5: return &r->track6;
    case 6: return &r->dm1;
    case 7: return &r->dm2;
    case 8: return &r->dm3;
    case 9: return &r->dm4;
    case 10: return &r->dm5;
    case 11: return &r->dm6;
    case 12: return &r->dm7;
    case 13: return &r->dm8;
    case 14: return &r->stunt1;
    case 15: return &r->stunt2;
    case 16: return &r->stunt3;
    case 17: return &r->stunt4;
    case 18: return &r->obstacle;
    default: pp_fault("unlock_track: flag outside the 19 track flags", (u32)j); return NULL;
    }
}

/* the profile of owner `o`, NULL when the player's profile is not loaded */
static const NlProfile *loaded_profile(const ProfileOwner *o)
{
    if (o == NULL || o->object == NULL || o->object->resource == NULL)
        return NULL;
    if (o->object->resource->fields == NULL)
        pp_fault("unl_recompute: the profile resource has no data", 0);
    return o->object->resource->fields;
}

static s32 bitcount(u32 bits)
{
    s32 count;

    count = pp_unl_bitcount(bits, 16);
    return count;
}

void pp_unl_recompute(const ProfileOwner *const owners[4])
{
    s16 i;
    s16 j;
    s32 k;
    s32 n0;
    s32 n1;
    s32 n2;
    s32 n3;
    s32 sum;
    s32 total;
    s32 total2;
    s32 q;
    const NlProfile *profile;
    /* the players whose profiles are on this machine: every human in the original; in a host's match the local views' players (race_seats.h),
     * a remote player's unlocks are its own machine's */
    const s16 humans = (s16)race_local_humans();

    if (cheat_allcars == 1) {
        for (i = 0; i < humans; i++)
            for (j = 0; j < 13; j++)
                ARRAY_AT(ARRAY_AT(unlock_cars, i).car, j) = 1;
    } else {
        for (i = 0; i < humans; i++) {
            n0 = 0;
            n1 = 0;
            n2 = 0;
            n3 = 0;
            profile = loaded_profile(owners[array_idx(i, 4)]);
            if (profile == NULL)
                continue;
            for (j = 0; j < 13; j++) {
                if (j < 6)
                    ARRAY_AT(ARRAY_AT(unlock_cars, i).car, j) = 1;
                else
                    ARRAY_AT(ARRAY_AT(unlock_cars, i).car, j) = 0;
            }
            for (k = 0; k != 6; k++) {
                n0 = n0 + bitcount(profile->track[k].coins & 255);
                n1 = n1 + bitcount(profile->track[k].coins & 65280);
            }
            for (k = 0; k != 4; k++) {
                n2 = n2 + bitcount(profile->stunt[k].coins & 255);
                n3 = n3 + bitcount(profile->stunt[k].coins & 65280);
            }
            if (n0 >= 48)
                ARRAY_AT(unlock_cars, i).car[6] = 1;
            if (n1 >= 24)
                ARRAY_AT(unlock_cars, i).car[7] = 1;
            if (n1 >= 36)
                ARRAY_AT(unlock_cars, i).car[8] = 1;
            if (n2 >= 32)
                ARRAY_AT(unlock_cars, i).car[9] = 1;
            if (n3 >= 16)
                ARRAY_AT(unlock_cars, i).car[10] = 1;
            if (n3 >= 24)
                ARRAY_AT(unlock_cars, i).car[11] = 1;
            if (n0 >= 48 && n1 >= 48 && n2 >= 32 && n3 >= 32)
                ARRAY_AT(unlock_cars, i).car[12] = 1;
        }
    }
    if (cheat_allparts == 1) {
        for (i = 0; i < humans; i++) {
            if (loaded_profile(owners[array_idx(i, 4)]) == NULL)
                continue;
            for (j = 0; j < 8; j++) {
                if (j == 6 || j == 7)
                    ARRAY_AT(ARRAY_AT(unlock_trans, i).trans, j) = 0;
                else
                    ARRAY_AT(ARRAY_AT(unlock_trans, i).trans, j) = 1;
            }
            for (j = 0; j < 9; j++)
                ARRAY_AT(ARRAY_AT(unlock_engines, i).engine, j) = 1;
            for (j = 0; j < 5; j++)
                ARRAY_AT(ARRAY_AT(unlock_tires, i).tire, j) = 1;
            for (j = 0; j < 6; j++)
                ARRAY_AT(ARRAY_AT(unlock_frames, i).frame, j) = 1;
        }
    } else {
        for (i = 0; i < humans; i++) {
            sum = 0;
            profile = loaded_profile(owners[array_idx(i, 4)]);
            if (profile == NULL)
                continue;
            for (k = 0; k < 12; k++)
                sum = sum + profile->track[k].mileage;
            sum = pp_div_s32(sum, 10);
            ARRAY_AT(unlock_trans, i).trans[0] = 1;
            ARRAY_AT(unlock_trans, i).trans[1] = 1;
            ARRAY_AT(unlock_trans, i).trans[2] = (s8)(sum >= 200);
            ARRAY_AT(unlock_trans, i).trans[3] = (s8)(sum >= 200);
            ARRAY_AT(unlock_trans, i).trans[4] = (s8)(sum >= 500);
            ARRAY_AT(unlock_trans, i).trans[5] = (s8)(sum >= 500);
            ARRAY_AT(unlock_trans, i).trans[6] = 0;
            ARRAY_AT(unlock_trans, i).trans[7] = 0;
            ARRAY_AT(unlock_engines, i).engine[0] = 1;
            ARRAY_AT(unlock_engines, i).engine[1] = 1;
            ARRAY_AT(unlock_engines, i).engine[2] = 1;
            ARRAY_AT(unlock_engines, i).engine[3] = (s8)(sum >= 250);
            ARRAY_AT(unlock_engines, i).engine[4] = (s8)(sum >= 500);
            ARRAY_AT(unlock_engines, i).engine[5] = (s8)(sum >= 800);
            ARRAY_AT(unlock_engines, i).engine[6] = (s8)(sum >= 1200);
            ARRAY_AT(unlock_engines, i).engine[7] = (s8)(sum >= 1600);
            ARRAY_AT(unlock_engines, i).engine[8] = (s8)(sum >= 2000);
            ARRAY_AT(unlock_tires, i).tire[0] = 1;
            ARRAY_AT(unlock_tires, i).tire[1] = (s8)(sum >= 300);
            ARRAY_AT(unlock_tires, i).tire[2] = (s8)(sum >= 1200);
            ARRAY_AT(unlock_tires, i).tire[3] = (s8)(sum >= 100);
            ARRAY_AT(unlock_tires, i).tire[4] = (s8)(sum >= 600);
            ARRAY_AT(unlock_frames, i).frame[0] = 1;
            ARRAY_AT(unlock_frames, i).frame[1] = 1;
            ARRAY_AT(unlock_frames, i).frame[2] = 1;
            ARRAY_AT(unlock_frames, i).frame[3] = (s8)(sum >= 150);
            ARRAY_AT(unlock_frames, i).frame[4] = (s8)(sum >= 400);
            ARRAY_AT(unlock_frames, i).frame[5] = (s8)(sum >= 700);
        }
    }
    if (cheat_alltracks == 1) {
        for (i = 0; i < humans; i++)
            for (j = 0; j < 19; j++)
                *unlock_track(i, j) = 1;
    } else {
        for (i = 0; i < humans; i++) {
            total2 = 0;
            total = 0;
            for (j = 0; j < 19; j++)
                *unlock_track(i, j) = 0;
            *unlock_track(i, 0) = 1;
            *unlock_track(i, 1) = 1;
            *unlock_track(i, 2) = 1;
            *unlock_track(i, 3) = 1;
            *unlock_track(i, 14) = 1;
            *unlock_track(i, 6) = 1;
            *unlock_track(i, 7) = 1;
            *unlock_track(i, 8) = 1;
            *unlock_track(i, 9) = 1;
            profile = loaded_profile(owners[array_idx(i, 4)]);
            if (profile == NULL)
                continue;
            for (k = 0; k < 4; k++)
                total = total + profile->stunt[k].points;
            for (q = 0; q < 8; q++)
                total2 = total2 + profile->battle[q].points;
            *unlock_track(i, 15) = (u8)(total >= 100000);
            *unlock_track(i, 16) = (u8)(total >= 250000);
            *unlock_track(i, 17) = (u8)(total >= 500000);
            *unlock_track(i, 18) = (u8)(total >= 1000000);
            *unlock_track(i, 10) = (u8)(total2 >= 100);
            *unlock_track(i, 11) = (u8)(total2 >= 250);
            *unlock_track(i, 12) = (u8)(total2 >= 500);
            *unlock_track(i, 13) = (u8)(total2 >= 1000);
        }
    }
    if (cheat_alltracks == 1) {
        for (i = 0; i < humans; i++) {
            for (j = 0; j < 4; j++)
                ARRAY_AT(ARRAY_AT(unlock_circuits, i).circuit, j) = 1;
        }
        if (expansion_pak == 0)
            ARRAY_AT(unlock_circuits, i).circuit[2] = 0;      /* once, after the loop, with i == humans (the original's brace): a fifth player's row is past the table */
    } else {
        i = 0;
        if (i < humans) {
            do {
                profile = loaded_profile(owners[array_idx(i, 4)]);
                if (profile == NULL)
                    continue;
                for (j = 0; j < 4; j++)
                    ARRAY_AT(ARRAY_AT(unlock_circuits, i).circuit, j) = 0;
                ARRAY_AT(unlock_circuits, i).circuit[0] = 1;
                if (profile->circuit[0].first != 0 || profile->circuit[0].second != 0 || profile->circuit[0].third != 0 || circuit_placed.item1 != 0) {
                    ARRAY_AT(unlock_circuits, i).circuit[1] = 1;
                    *unlock_track(i, 4) = 1;
                }
                if (expansion_pak == 0) {
                    if (profile->circuit[1].first != 0 || profile->circuit[1].second != 0 || profile->circuit[1].third != 0 || circuit_placed.item3 != 0)
                        ARRAY_AT(unlock_circuits, i).circuit[3] = 1;
                } else {
                    if (profile->circuit[1].first != 0 || profile->circuit[1].second != 0 || profile->circuit[1].third != 0 || circuit_placed.item2 != 0) {
                        ARRAY_AT(unlock_circuits, i).circuit[2] = 1;
                        *unlock_track(i, 5) = 1;
                    }
                    if (profile->circuit[2].first != 0 || profile->circuit[2].second != 0 || profile->circuit[2].third != 0 || circuit_placed.item3 != 0)
                        ARRAY_AT(unlock_circuits, i).circuit[3] = 1;
                }
            } while (++i < humans);
        }
    }
}

/* the profiles of the four player slots */
void unl_recompute(void)
{
    const ProfileOwner *owners[4];
    s32 i;

    for (i = 0; i < 4; i++)
        owners[i] = profile_owner_build(players[i].profile);
    pp_unl_recompute(owners);
    for (i = 0; i < 4; i++)
        profile_owner_release(owners[i]);
}
