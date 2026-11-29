/*
 * unlocks_msg_update — waits for each player to dismiss the new-unlocks message, then moves the results flow on.
 *
 * For each player with the new-unlock flag set (new_flag[i] == 1) it waits for START or A (pressed word &3 in the player
 * record) or the deadline passing, then consumes the press and clears the flag; players without the flag get their sound
 * handle array (results_boxes[i]) cleared. When no flag is left it calls results_screen_mode_set with 2 (when circuit_code is set),
 * 3 (race kind 0, 2 or 3) or 0.
 *
 * ROM: 0x800F2718 (368 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/array_bounds.h"
void pp_menu_input_sound_play(s32 arg0);
void ui_box_release(UiBox *box);
void pp_results_screen_mode_set(s32 mode);

void pp_unlocks_msg_update(void);
s32 viDeadlinePassed(void);   /* boot/boot_vi.c */

void pp_unlocks_msg_update(void)
{
    s32 i;
    s32 done = 1;

    for (i = 0; i < race_local_humans(); i++) {   /* the panels of the players on this machine (race_seats.h) */
        if (ARRAY_AT(new_flag, i).flag == 1) {
            u32 edge = ARRAY_AT(players, i).edge;
            if ((edge & 3) || viDeadlinePassed()) {
                pp_menu_input_sound_play(ARRAY_AT(players, i).edge);
                ARRAY_AT(new_flag, i).flag = 0;
            }
        } else if (ARRAY_AT(results_boxes, i).handle != NULL) {
            ui_box_release(ARRAY_AT(results_boxes, i).handle);
            ARRAY_AT(results_boxes, i).handle = NULL;
        }
    }
    for (i = 0; i < race_local_humans(); i++) {
        if (ARRAY_AT(new_flag, i).flag == 1)
            done = 0;
    }
    if (done == 1) {
        if (circuit_code.circuit_code_ready)
            pp_results_screen_mode_set(2);
        else if (game_mode == 0 || game_mode == 3 || game_mode == 2)
            pp_results_screen_mode_set(3);
        else
            pp_results_screen_mode_set(0);
    }
}
