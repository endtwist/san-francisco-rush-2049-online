/*
 * controller_and_player_input_clear — clears the per-player input state.
 *
 * Calls controller_input_state_clear, then for each player (count num_humans) zeroes the edge, current and repeat
 * words and the two stick floats of the player's input record.
 *
 * ROM: 0x800B6138 (112 bytes)
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "race/race_seats.h"
void controller_input_state_clear(void);

void controller_and_player_input_clear(void);

void controller_and_player_input_clear(void)
{
    s32 i;

    controller_input_state_clear();
    for (i = 0; i < num_humans; i++) {
        PlayerRec *p = &players[array_idx(i, RACE_SEATS)];

        p->cur = 0;
        p->edge = 0;
        p->repeat = 0;
        p->sx = 0.0f;
        p->sy = 0.0f;
    }
}
