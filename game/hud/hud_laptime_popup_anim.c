/*
 * hud_laptime_popup_anim — draws the lap-time popup of each player.
 *
 * Draws a nine-glyph time for each player who has just finished a lap, fading it over the last 3 seconds with screen_fade_set(t * 255 / 3), and ends
 * each player's glyph loop with screen_fade_set(-1.0), which clears the fade again. The blit argument is not used. The timers are laptime_timer[],
 * the lap times split_time[], the anchors laptime_pos[]. The digits and the one-glyph string are locals. A player count outside 1..4 is a fault
 * (ARRAY_AT).
 *
 * ROM: 0x801084D4 (1500 bytes)
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "frontend/text_native.h"
#include "race/race_seats.h"
s32 pp_font_char_width(u16 id);

s32 pp_hud_laptime_popup_anim(Blit *blit)
{
    u8 digits[9];
    u8 glyph[2] = { 0, 0 };
    s32 i;
    s32 j;
    s32 ms;
    s32 width1;
    s32 width2;
    s32 half_width;
    s32 y;
    s32 px;
    s8 old_spacing;
    f32 t;
    const SpeedoSlot *anchor;

    (void)blit;
    if ((gstate & 8) || clock_on == 0) {
        return 1;
    }
    pp_text_depth_set(0.0f);
    justify_v = 3;
    justify = 1;
    pp_text_font_set_locked(nplayers == 1 ? 1 : 2);
    width1 = (u8)pp_font_char_width(56) + 1;
    old_spacing = (s8)pp_text_spacing_set(0);
    width2 = (u8)pp_font_char_width(58) + 1;
    pp_text_spacing_set(old_spacing);
    for (i = 0; i < nplayers; i++) {
        s32 p = race_view_player(i);   /* the view's player (race_seats.h view seat): its timer and lap time */

        if (!race_view_has_driver(i))   /* a spectator's watched drone: no player's lap time */
            continue;

        if (walk_disable == 0) {
            ARRAY_AT(laptime_timer, p) = ARRAY_AT(laptime_timer, p) - tick_dt;
        }
        t = ARRAY_AT(laptime_timer, p);
        if (t <= 0.0f || ARRAY_AT(game_car, race_view_car(i)).place_locked == 1) {
            ARRAY_AT(laptime_timer, p) = 0.0f;
            continue;
        }
        half_width = (6 * width1 + 2 * width2) / 2;
        ms = pp_f2i_s32(ARRAY_AT(split_time, p) * 1000.0f);
        ms = ms < 0 ? 0 : ms;
        digits[0] = (u8)(ms / 600000 + 48);
        digits[1] = (u8)((ms / 60000) % 10 + 48);
        digits[2] = 58;
        digits[3] = (u8)((ms / 10000) % 6 + 48);
        digits[4] = (u8)((ms / 1000) % 10 + 48);
        digits[5] = 46;
        digits[6] = (u8)((ms / 100) % 10 + 48);
        digits[7] = (u8)((ms / 10) % 10 + 48);
        digits[8] = (u8)(ms % 10 + 48);
        glyph[1] = 0;
        if (t < 3.0f) {
            screen_fade_set((f32)pp_f2i_s32((t * 255.0f) / 3.0f));
        }
        anchor = &ARRAY_AT(laptime_pos, (nplayers - 1) * 4 + i);
        y = (s16)anchor->y;
        px = anchor->x - half_width;
        for (j = 0; j < 9; j++) {
            glyph[0] = digits[j];
            if (digits[j] != 58 && digits[j] != 46) {
                glyph[0] = 56;
                pp_text_color_set(0);
                pp_text_draw((s16)px, (s16)y, glyph);
                glyph[0] = digits[j];
            }
            pp_text_color_set(22);
            pp_text_draw((s16)px, (s16)y, glyph);
            if (j == 1 || j == 2 || j == 4 || j == 5) {
                px = px + (width1 + width2) / 2;
            } else {
                px = px + width1;
            }
        }
        /* after the 9 glyphs, screen_fade_set(-1.0f) */
        screen_fade_set(-1.0f);
    }
    justify_v = 3;
    justify = 0;
    pp_text_depth_set(-1.0f);
    return 1;
}
