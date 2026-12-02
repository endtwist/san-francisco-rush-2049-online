/*
 * hud_laptime_box_anim — blit callback of the lap-time box.
 *
 * Its player index is anim_id. Hidden when the index is beyond the player count (also clearing anim_func), when game state bit 8 is set, the clock is
 * off (clock_on), the player's lap timer (laptime_timer[index]) is 0 or the player's car is finished; each change of the hide byte calls UpdateBlit.
 * When shown it sizes and places the box for the player.
 *
 * The blit is a Blit record; the timer is a native f32. The original tests the timer through its first byte (the high byte of the word: sign and
 * exponent bits) read as an unsigned byte, so the box hides when the timer's bits are below 0x01000000 (zero, tiny positive); that byte is the top 8
 * bits of f32_to_bits. The blit's image word holds the address of the player's fade colour record (laptime_color[player]) and the record's alpha is
 * what the blit takes. The anchor is laptime_pos[(players - 1) * 4 + player]. A player index outside the tables is a fault (ARRAY_AT).
 *
 * ROM: 0x80108154 (896 bytes)
 */
#include "native/types.h"
#include "native/bits.h"
#include "native/array_bounds.h"
#include "frontend/text_native.h"
#include "hud/blit_native.h"
#include "race/race_seats.h"
s32 pp_font_char_width(u16 id);

s32 pp_hud_laptime_box_anim(Blit *blit)
{
    s32 player = (s32)blit->anim_id;
    s32 hide;
    s32 digit_width;
    s32 colon_width;
    s8 old_spacing;
    f32 timer;
    s32 alpha;
    s16 text_width;
    const SpeedoSlot *anchor;
    LapColor *color;

    if (player >= nplayers) {
        blit->anim_func = NULL;
        if (blit->hide != 1) {
            blit->hide = 1;
            pp_UpdateBlit(blit);
        }
        return 1;
    }
    hide = (gstate & 8) != 0;
    if (!hide) {
        hide = clock_on == 0;
        if (!hide) {
            /* the view's player's timer; none for a spectator's watched drone (race_seats.h race_view_has_driver) */
            hide = !race_view_has_driver(player) || (f32_to_bits(ARRAY_AT(laptime_timer, race_view_player(player))) >> 24) == 0;
            if (!hide) {
                hide = ARRAY_AT(game_car, race_view_car(player)).place_locked == 1;
            }
        }
    }
    if (hide != blit->hide) {
        blit->hide = (s8)hide;
        pp_UpdateBlit(blit);
    }
    if (blit->hide != 0) {
        return 1;
    }
    pp_text_font_set_locked(nplayers == 1 ? 1 : 2);
    digit_width = pp_font_char_width(56) + 1;
    old_spacing = (s8)pp_text_spacing_set(0);
    colon_width = pp_font_char_width(58) + 1;
    pp_text_spacing_set(old_spacing);
    timer = ARRAY_AT(laptime_timer, race_view_player(player));
    color = &ARRAY_AT(laptime_color, player);
    if (timer < 3.0f) {
        f32 scaled = (timer * 192.0f) / 3.0f;

        alpha = pp_f2i_s32(scaled);
        if (alpha < 0) {
            alpha = -1;
        }
        color->alpha = (u8)alpha;
    } else {
        color->alpha = 192;
    }
    anchor = &ARRAY_AT(laptime_pos, (nplayers - 1) * 4 + player);
    text_width = (s16)(digit_width * 7 + colon_width * 2);
    blit->x = (s16)(anchor->x - text_width / 2);
    blit->width = text_width;
    blit->y = (s16)anchor->y;
    blit->height = (s16)pp_text_line_height();
    blit->state = 100;
    blit->image = color;
    blit->alpha = color->alpha;
    pp_UpdateBlit(blit);
    return 1;
}
