/*
 * results_boxes_free — releases the results screen's boxes and sound handles.
 *
 * Releases the sound-handle box, the boxes of the human players (results_boxes), the title boxes and the menu boxes of the results screen, clears
 * results.started and sets the next game state.
 *
 * ROM: 0x800F1114 (252 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/array_idx.h"
#include "frontend/text_native.h"

void pp_results_boxes_free(void)
{
    s32 i;

    if (results_sound_box.sound_handles != NULL) {
        ui_box_release(results_sound_box.sound_handles);
        results_sound_box.sound_handles = NULL;
    }
    /* one box per human player; the table has room for 4 */
    for (i = 0; i < race_local_humans(); i++) {   /* the panels of the players on this machine (race_seats.h) */
        UiBox **box = &results_boxes[array_idx(i, 4)].handle;
        if (*box != NULL) {
            ui_box_release(*box);
            *box = NULL;
        }
    }
    for (i = 0; i < 2; i++) {
        UiBox **box = &results_title_boxes[array_idx(i, 2)].handle;
        if (*box != NULL) {
            ui_box_release(*box);
            *box = NULL;
        }
    }
    for (i = 0; i < 3; i++) {
        UiBox **box = &results_menu_boxes[array_idx(i, 3)].handle;
        if (*box != NULL) {
            ui_box_release(*box);
            *box = NULL;
        }
    }
    results.started = 0;
    gstate_next = 8388608;
}
