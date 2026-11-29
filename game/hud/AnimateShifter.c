/*
 * AnimateShifter — draws each player's name and gear letter.
 *
 * A draw callback: for each player (cars[i]) it draws the name twice (shadow and face, centred by its width) and a one-letter gear tag: R for
 * gear -1, N for 0, otherwise the gear digit. Text is drawn between depth 0.0 and -1.0; returns 1. The anchors are hud_shifter_pos (flat entry
 * n * 4 + i - 4: the table starts at n = 1), the name a language string of lang_text.strs (native/lang_table.h), the gear letter a local array.
 *
 * ROM: 0x800EF288 (808 bytes)
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "native/lang_table.h"
#include "frontend/text_native.h"
#include "race/race_seats.h"

s32 pp_AnimateShifter(Blit *blit)
{
    u8 letter[8];
    s32 n;
    s32 np;
    s32 i;

    (void)blit;
    memset(letter, 0, sizeof letter);
    pp_text_depth_set(0.0f);
    n = nplayers;
    pp_text_font_set_locked(n == 1 ? 0xA : n == 2 ? 0xB : 0xC);
    np = nplayers;
    for (i = 0; i < np; i++) {
        const Car *car = &ARRAY_AT(cars, race_view_car(i));   /* the view's car (race_seats.h view seat) */
        s32 gear = car->mainin_gear;
        const HudShifterSlot *at;
        s32 x;
        s32 y;
        s32 w;
        const u8 *name;

        if (hud_shifter_wrong_way.shifter_on == 0) continue;
        if (car->autotrans != 0) continue;
        if (ARRAY_AT(game_car, car->slot).place_locked == 1) continue;
        name = lang_table_string(lang_text.strs, 0x330);
        at = &ARRAY_AT(hud_shifter_pos, np * 4 + i - 4);
        x = (s16)(at->x - 4);
        y = at->y;
        pp_text_color_set(0);
        w = pp_text_width(name, -1);
        pp_text_draw((s16)(x + 1 - w), (s16)(y + 1), name);
        pp_text_color_set(1);
        w = pp_text_width(name, -1);
        pp_text_draw((s16)(x - w), (s16)y, name);
        at = &ARRAY_AT(hud_shifter_pos, nplayers * 4 + i - 4);
        x = (s16)(at->x + 4);
        y = at->y;
        letter[0] = (u8)(gear == -1 ? 'R' : gear == 0 ? 'N' : gear + 0x30);
        letter[1] = 0;
        pp_text_color_set(0);
        pp_text_draw((s16)(x + 1), (s16)(y + 1), letter);
        pp_text_color_set(14);
        pp_text_draw((s16)x, (s16)y, letter);
        np = nplayers;
    }
    pp_text_depth_set(-1.0f);
    return 1;
}
