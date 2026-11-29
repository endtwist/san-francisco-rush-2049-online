/*
 * race_lap_state_reset — resets the lap state for a new race.
 *
 * For each player, clears the lap index (lap_index) and sets the split base
 * (best_lap) to 6000.0. Clears the 3 x 5 high-score place table
 * (places) to -1.
 *
 * Native: lap_index and best_lap are the per-player arrays of native/types.h, the place table is places[3].slot[5] (PlaceRow, spec); the human count is num_humans.
 *
 * ROM: 0x800F7EB0 (140 bytes)
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "race/race_seats.h"

void race_lap_state_reset(void);

void race_lap_state_reset(void)
{
    s32 i;
    s32 j;

    for (i = 0; i < num_humans; i++) {
        lap_index[ARRAY_IDX(i, RACE_SEATS)] = 0;
        best_lap[ARRAY_IDX(i, 1013)] = 5999.999f;
    }
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 5; j++)
            places[ARRAY_IDX(i, 3)].slot[ARRAY_IDX(j, 5)] = -1;
    }
}
