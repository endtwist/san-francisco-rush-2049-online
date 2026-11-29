/*
 * munge_gLink_data — builds the active car lists from the slot table.
 *
 * Reads the slot table at slots and builds the active car list from each
 * slot's control, drone type, in-game flag, model slot and place, then the human,
 * drone and own-drone lists. The field order matches the arcade munge_gLink_data.
 *
 * ROM: 0x800EC914 (596 bytes)
 */
#include "native/types.h"
#include "race/native_bound.h"
#include "race/race_seats.h"

void pp_munge_gLink_data(void);

/* rr_count is a s16 count in the game, the model keeps the word as s32: the s16 is its upper half (big-endian word). */
static s16 hi16_get(s32 word)
{
    return (s16)((u32)word >> 16);
}

static void hi16_set(s32 *word, s16 v)
{
    *word = (s32)(((u32)*word & 0xFFFFu) | ((u32)(u16)v << 16));
}

void pp_munge_gLink_data(void)
{
    s32 i;
    s32 index;
    s32 j;
    num_cars = 0;
    for (i = 0; i < track_state_block.nslots; i++) {
        Car *m = &cars[nb_idx(i, RACE_SEATS)];
        CarData *gc = &game_car[i];
        m->s7CA = (s16)(slots[nb_idx(i, RACE_SEATS)].kind == 0);
        m->kind = 0;
        m->in_game = (s16)((slots[i].flags_6_ & 128) != 0);
        if (m->in_game) {
            s8 old = num_cars;
            num_cars = (s8)(old + 1);
            cars[nb_idx(old, RACE_SEATS)].slot = (s16)i;
            gc->pl_car = (s8)i;
            gc->place = slots[i].start_place;
            m->kind = (s8)(slots[i].kind < 6 ? 1 : 2);
        }
    }
    for (i = track_state_block.nslots; i < RACE_SEATS; i++) {   /* the seats past the original's 6 have no N64 home */
        Car *m = &cars[nb_idx(i, RACE_SEATS)];
        m->s7CA = (s16)(slots[nb_idx(i, RACE_SEATS)].kind == 0);
        m->kind = 0;
        m->in_game = 0;
    }
    ai_count = 0;
    j = ai_count;
    hi16_set(&rr_count, (s16)j);
    local_player_count = (s16)j;
    for (i = 0; i < num_cars; i++) {
        index = cars[nb_idx(i, RACE_SEATS)].slot;
        if (cars[nb_idx(index, RACE_SEATS)].kind == 2) {
            j = local_player_count;
            local_player_list[nb_idx(j, RACE_SEATS)] = (s16)index;
            local_player_count = (s16)(j + 1);
        } else {
            j = hi16_get(rr_count);
            rr_list[nb_idx(j, RACE_SEATS)] = (s16)index;
            hi16_set(&rr_count, (s16)(j + 1));
            if (cars[index].s7CA) {
                s16 old = ai_count;
                ai_count = (s16)(old + 1);
                ai_list[nb_idx(old, RACE_SEATS)].car_index = (s16)index;
            }
        }
    }
    framecount = 0;
}
