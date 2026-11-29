/*
 * AnimateSpeed — draws each player's three-digit speed readout.
 *
 * For each player whose car is not finished: speed = |(the car's speed word >> 2) * speed_k| (times speed_kph when the units flag metric is set).
 * It draws the hundreds, tens and units digits one by one, each over a dim '8', then the units label string (a language string of lang_text.strs,
 * native/lang_table.h: km/h or mph) below. The players are cars[i] / game_car[i], the anchors speedo_pos (flat entry (n - 1) * 4 + i), the two text
 * buffers locals, and the font header bytes the loader's NlFontMetrics (native/font.h).
 *
 * ROM: 0x800EF8F4 (1460 bytes)
 */
#include "native/types.h"
#include "native/lang_table.h"
#include "native/font.h"
#include "frontend/text_native.h"
#include "race/race_seats.h"
s32 pp_font_char_width(u16 id);

s32 pp_AnimateSpeed(Blit *blit)
{
    u8 buf[4];                                     /* 2-byte string: char, NUL */
    u8 digits[4];                                  /* 3 ASCII digits */
    s32 step, i;

    (void)blit;                                    /* ROM only spills it to its home slot */
    if (speedo_on == 0)
        return 1;
    memset(buf, 0, sizeof buf);
    memset(digits, 0, sizeof digits);
    pp_text_depth_set(0.0f);
    justify_v = 3;
    justify = 1;
    pp_text_font_set_locked(nplayers == 1 ? 4 : 1);
    step = pp_font_char_width(0x38) + 1;

    for (i = 0; i < nplayers; i++) {
        s32 np = nplayers;
        f32 f0, f6;
        s32 x, y, ylab, d;
        s16 y16;
        s32 k;
        const SpeedoSlot *at;
        const u8 *lab;
        NlFontMetrics *bank;
        u8 t1;

        if (ARRAY_AT(game_car, race_view_listed_car(i)).place_locked == 1)   /* the view's car (race_seats.h view seat) */
            continue;
        f0 = (f32)(ARRAY_AT(game_car, race_view_car(i)).mph >> 2) * speed_k;
        if (metric != 0)
            f0 = f0 * speed_kph;
        if (f0 < 0.0f)
            f0 = -f0;
        f6 = f0 / 100.0f;
        at = &ARRAY_AT(speedo_pos, (np - 1) * 4 + i);
        y = at->y;
        x = at->x - step;
        digits[0] = (u8)(pp_rem_s32(pp_f2i_s32(f6), 10) + 0x30);
        digits[1] = (u8)(pp_rem_s32(pp_f2i_s32(f0 / 10.0f), 10) + 0x30);
        digits[2] = (u8)(pp_rem_s32(pp_f2i_s32(f0), 10) + 0x30);
        pp_text_font_set_locked(np == 1 ? 4 : 1);

        y16 = (s16)y;                              /* lh 0x10a(sp): low half of the y word */
        for (k = 0; k != 3; k++, x += step) {
            u8 c;

            buf[1] = 0;
            c = digits[k];
            if (c != 0x3A && c != 0x2E) {          /* not ':' / '.': draw the '8' ghost first */
                buf[0] = 0x38;
                pp_text_color_set(0);
                pp_text_draw((s16)x, y16, buf);
                c = digits[k];
            }
            buf[0] = c;
            pp_text_color_set(14);
            pp_text_draw((s16)x, y16, buf);
        }

        x = ARRAY_AT(speedo_pos, (nplayers - 1) * 4 + i).x;
        /* inlined object_bytes_sum_global(): the font metrics after two text_font_tables_refresh(0) calls */
        text_font_tables_refresh(0);
        bank = font_current();
        t1 = bank->hdr.b2;
        text_font_tables_refresh(0);
        bank = font_current();
        d = (s16)(bank->hdr.b3 + t1);
        ylab = y + d - 4;
        pp_text_font_set_locked(12);
        lab = lang_table_string(lang_text.strs, metric != 0 ? 0x32C : 0x328);
        pp_text_color_set(0);
        pp_text_draw((s32)(s16)(x + 1), (s32)(s16)(ylab + 1), lab);
        lab = lang_table_string(lang_text.strs, metric != 0 ? 0x32C : 0x328);
        pp_text_color_set(1);
        pp_text_draw((s32)(s16)x, (s32)(s16)ylab, lab);
    }
    justify_v = 3;
    justify = 0;
    pp_text_depth_set(-1.0f);
    return 1;
}
