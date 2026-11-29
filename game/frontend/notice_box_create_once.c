/*
 * notice_box_create_once — creates the notice boxes once.
 *
 * Guarded by notice_box_created (cleared by the video options exit). Outside the attract states it measures the notice text with the current font,
 * sets video_options.controller_flag from the connection of the menu player's pad and creates the title box from video_options.name_box_*. Then it
 * creates the box of the notice text.
 *
 * ROM: 0x8010E8B4 (340 bytes)
 */
#include "native/types.h"
#include "native/array_idx.h"
#include "native/mutexes.h"
#include "frontend/text_native.h"
#include "race/race_seats.h"
void video_options_title_box_set(void);

s32 pp_notice_box_create_once(Blit *blit)
{
    s16 line_y;

    (void)blit;
    if (notice_box_created == 0) {
        if (!(gstate & 2080636926)) {
            font_set_guarded(13);
            /* the controller flag is set when the menu player's pad is not connected */
            video_options.controller_flag = (s8)(pads[array_idx(menu_player, RACE_SEATS)].connected == 0);
            video_options_title_box_set();
            line_y = (s16)(pp_text_line_height() * 2 + 10);
            pp_ui_box_create(video_options.name_box_x - 8, line_y - 4, video_options.name_box_x + (s32)video_options.name_box_width + 8, line_y + (s32)video_options.name_box_height + 4, 176, 0, 0, 0);
        }
        pp_ui_box_create(20, 136, 300, 204, 176, 0, 0, 0);
        notice_box_created = 1;
    }
    return 1;
}
