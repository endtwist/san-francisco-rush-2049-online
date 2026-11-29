/*
 * pause_panel_clear — removes the pause panel's blits.
 *
 * Switches on the panel kind (walk_disable). Kind 0 removes the panel's first blit (blit_kind_1) and runs profile_options_sync for each human player
 * with a loaded profile; kinds 0 to 8 then remove the shared blit and the blits of kinds 6, 8 and 7. Finally the UI boxes are released
 * (ui_boxes_release_all) and pause_panel.box is cleared.
 *
 * ROM: 0x800B4E68 (328 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/array_bounds.h"
void RemoveBlit(Blit *blit);
void pp_profile_options_sync(ProfileRef *handle);
void ui_boxes_release_all(s32 arg0);

void pp_pause_panel_clear(void)
{
    s32 i;

    switch ((u32)walk_disable) {
    case 0u:
        if (pause_panel.blit_kind_1 != NULL) {
            RemoveBlit(pause_panel.blit_kind_1);
            pause_panel.blit_kind_1 = NULL;
        }
        for (i = 0; i < race_local_humans(); i++) {   /* the profiles on this machine (race_seats.h) */
            ProfileRef *handle = ARRAY_AT(players, i).profile;

            if (handle != NULL && handle->slot->next != NULL) {
                pp_profile_options_sync((ProfileRef *)handle);
            }
        }
        /* fall through */
    case 1u:
    case 2u:
    case 3u:
    case 4u:
    case 5u:
    case 6u:
    case 7u:
    case 8u:
        if (pause_panel.blit_shared != NULL) {
            RemoveBlit(pause_panel.blit_shared);
            pause_panel.blit_shared = NULL;
        }
        if (pause_panel.blit_kind_6 != NULL) {
            RemoveBlit(pause_panel.blit_kind_6);
            pause_panel.blit_kind_6 = NULL;
        }
        if (pause_panel.blit_kind_8 != NULL) {
            RemoveBlit(pause_panel.blit_kind_8);
            pause_panel.blit_kind_8 = NULL;
        }
        if (pause_panel.blit_kind_7 != NULL) {
            RemoveBlit(pause_panel.blit_kind_7);
            pause_panel.blit_kind_7 = NULL;
        }
        break;
    }
    ui_boxes_release_all(0);
    pause_panel.box = NULL;
}
