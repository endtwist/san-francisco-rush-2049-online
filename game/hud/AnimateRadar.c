/*
 * AnimateRadar — blit callback of the radar.
 *
 * Hidden when its index is beyond the player count, in the debug state, when fewer than two players share the screen, when the option
 * scene_misc_state.radar_on is off or the player's car is finished. When shown it is placed at the per-player anchor radar_anchor[players - 1] (four
 * rows of four x / y pairs); with two or more players it is renamed to the radar texture (an entry of hud_text) with alpha 96. It records the blit's
 * width and height in radar_w and radar_h.
 *
 * ROM: 0x80108DA8 (408 bytes)
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "hud/blit_native.h"
#include "race/race_seats.h"
void pp_RenameBlit(Blit *blit, const u8 *name, s32 preserve);

#define TEXT_RADAR_TEXTURE 0x98 /* offset in hud_text of the radar texture name for two or more players */

s32 pp_AnimateRadar(Blit *node)
{
    s32 index;
    s32 hidden;
    const HudAnchorRow *anchor;

    index = (s32)node->anim_id;
    if (index >= nplayers || (gstate & 8) || track_state_block.nslots < 2) {
        node->anim_func = NULL;
        if (node->hide != 1) {
            node->hide = 1;
            pp_UpdateBlit(node);
        }
        return node->hide;
    }
    hidden = scene_misc_state.radar_on == 0;
    if (hidden == 0)
        hidden = ARRAY_AT(game_car, race_view_car(index)).place_locked == 1;   /* the view's car (race_seats.h view seat) */
    if (hidden != node->hide) {
        node->hide = (s8)hidden;
        pp_UpdateBlit(node);
    }
    if (node->hide != 0)
        return 1;
    anchor = &ARRAY_AT(radar_anchor, nplayers - 1);
    node->x = (s16)ARRAY_AT(anchor->x, index);
    node->y = (s16)anchor->y[index];
    if (nplayers >= 2) {
        pp_RenameBlit(node, &hud_text[TEXT_RADAR_TEXTURE], 0);
        node->alpha = 96;
    }
    pp_UpdateBlit(node);
    radar_w = node->width;
    radar_h = node->height;
    return 1;
}
