/*
 * race_slot_configs_assign — assigns the cars to the six race slots (up to 16 in a match the host sets up, race_seats.h).
 *
 * Works out the number of extra cars (extra_cars limited to 6 minus the player count, 0 in modes 4, 5 and 6) and stores the total in
 * track_state_block.nslots. For each of the six slot configs (slots[], a SlotStatus) it sets the car selection (start_place), flags (176 for filled
 * slots) and kind (6 for a human player, 0 for a computer car, 7 for an empty slot) and the track type. In mode 3 with an existing selection list it
 * reuses the order, otherwise computer cars take sequential or random unused selections. rand is the game's linear congruential generator
 * (seed.state) and frand scales it by a range. extra_cars (the extra-car count of the options) is a halfword that lies over two blocks of the
 * model, read as the word they form. Indices are asserted against the real table lengths (slots 14, places 6).
 *
 * ROM: 0x800FAF6C (712 bytes)
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "race/race_seats.h"

static s32 rand_next(void)
{
    seed.state = (s32)((u32)seed.state * 1103515245u + 12345u);
    return (seed.state >> 16) & 32767;
}

static f32 frand(f32 range)
{
    return ((f32)rand_next() * range) / 32768.0f;
}

void race_slot_configs_assign(void)
{
    s32 extra;
    s32 slot;
    s32 prior;
    u8 next = 0;

    s32 limit;

    race_seat_humans_apply();   /* the humans of the host's match, local and remote (race_seats.h) */
    limit = race_car_limit();   /* 6, or the cars of the host's match */
    s32 configs = limit > ORIGINAL_RACE_CARS ? limit : ORIGINAL_RACE_CARS;

    extra = seat_match.cars > 0 ? limit : extra_cars;      /* the extra-cars halfword (the two bytes after the seventh option record) */
    if (limit - num_humans < extra)
        extra = limit - num_humans;
    switch (game_mode) {
    case 4:
    case 5:
    case 6:
        extra = 0;
        break;
    }
    track_state_block.nslots = (s16)(num_humans + extra);

    for (slot = 0; slot < configs; slot++) {
        SlotStatus *config = &slots[ARRAY_IDX(slot, RACE_SEATS)];

        if (game_mode == 3 && slot < track_state_block.nslots && circuit.race_index > 0) {
            config->start_place = gShadowTextureId[ARRAY_IDX(slot == 0 ? (s32)current_player : (slot == 1 ? current_player ^ 1 : slot), RACE_SEATS)].place;
            config->flags_6_ = 176;
            if (slot < num_humans)
                config->kind = 6;
            else
                config->kind = 0;
        } else if (slot < num_humans) {
            config->start_place = (u8)extra++;
            config->kind = race_seat_autopilot(slot) ? 0 : 6;   /* a human seat the AI drives is a drone car (race_seats.h) */
            config->flags_6_ = 176;
        } else if (slot < track_state_block.nslots) {
            if (game_mode == 3) {
                do {
                    config->start_place = pp_f2i_u8(frand((f32)track_state_block.nslots));
                    for (prior = 0; prior < slot; prior++) {
                        if (config->start_place == slots[prior].start_place)
                            break;
                    }
                } while (prior != slot);
            } else {
                config->start_place = next++;
            }
            config->kind = 0;
            config->flags_6_ = 176;
        } else {
            config->kind = 7;
            config->flags_6_ = 0;
        }
        config->track = track_index;
    }
}
