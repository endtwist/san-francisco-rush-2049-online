/*
 * hud_lap_counter_anim — draws each player's lap counter.
 *
 * Skipped in the debug state, outside a running race (0x400000), in race kinds 1 and 5 and when hud_options is zero. Otherwise it draws, for every
 * player other than the team player (total_laps) and those finished, a language string (lang_text, via the text print call) twice, shadow in
 * colour 0 then colour 1, at the anchor from lap_xy, with font 11 (one player) or 12. The anchors are a compiled-in table (per player count a row
 * of four {x, y} pairs; dc-const holds its words).
 *
 * ROM: 0x80107EDC (632 bytes)
 *
 */
#include "native/types.h"
#include "native/lang_table.h"
#include "frontend/text_native.h"
#include "render/rdl_text.h"
#include "race/race_seats.h"

void pp_text_printf(s32 x, s32 y, const u8 *fmt, const RdlArg *args);

/* the anchor of each player's lap counter, by the number of players (row players - 1, pair `player`) */
static const s32 lap_xy[4][4][2] = {
    { { 280, 34 }, { 0, 0 }, { 0, 0 }, { 0, 0 } },
    { { 210, 24 }, { 210, 134 }, { 0, 0 }, { 0, 0 } },
    { { 132, 24 }, { 188, 24 }, { 132, 134 }, { 0, 0 } },
    { { 132, 24 }, { 188, 24 }, { 132, 186 }, { 188, 186 } },
};

s32 pp_hud_lap_counter_anim(Blit *blit)
{
    s32 i;

    (void)blit;
    if ((gstate & 8) || !(gstate & 4194304) || game_mode == 1 || game_mode == 5 || hud_options.show_lap_place_counters == 0)
        return 1;
    pp_text_depth_set(0.0f);
    justify_v = 3;
    justify = 1;
    if (nplayers == 1) {
        pp_text_font_set_locked(11);
    } else {
        pp_text_font_set_locked(12);
    }
    for (i = 0; i < nplayers; i++) {
        s32 x, y;
        const RdlArg lap_args[] = { { 'i', { .i = cars[race_view_car(i)].laps + 1 } }, { 'i', { .i = total_laps } }, { 0, { .i = 0 } } };

        if (total_laps == cars[race_view_car(i)].laps)
            continue;
        if (game_car[race_view_car(i)].place_locked == 1)
            continue;
        x = lap_xy[nplayers - 1][i][0];
        y = lap_xy[nplayers - 1][i][1];
        pp_text_color_set(0);
        pp_text_printf((s32)(s16)(x + 1), (s32)(s16)(y + 1), lang_table_string(lang_text.strs, 824), lap_args);
        pp_text_color_set(1);
        pp_text_printf((s32)(s16)x, (s32)(s16)y, lang_table_string(lang_text.strs, 824), lap_args);
    }
    justify_v = 3;
    justify = 0;
    pp_text_depth_set(-1.0f);
    return 1;
}
