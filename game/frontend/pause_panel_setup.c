/*
 * pause_panel_setup — builds the pause or attract panel for a kind.
 *
 * Stores the kind in walk_disable and calls pause_panel_clear. For kind 1 (the pause menu list), 6 (the controllers-present box with one box per human
 * player) and 7 or 8 (a two-line box) it lays out the panel boxes (ui_box_create, sized from the text widths and line heights of the panel strings)
 * and starts the panel blits (NewMultiBlit with the descriptors of pause_blits). The box callback of kind 6 is blit_controllers_present_update.
 *
 * ROM: 0x800B4FB0 (1472 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/lang_table.h"
#include "native/mutexes.h"
#include "frontend/text_native.h"
void pp_pause_panel_clear(void);
UiBox * ui_box_create(s32 x1, s32 y1, s32 x2, s32 y2, s32 style, BlitFn anim, s32 anim_id, s32 own);
s32 blit_controllers_present_update(Blit *spr);   /* audio/blit_controllers_present_update.c */

Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDescriptor *mblit, s16 nblits);
void pause_msg_box_update(void);    /* frontend/fe10_ptend.c: the pause message box */

static s32 str_width(const u8 *str)
{
    return pp_text_width(str, -1);
}

static void panel_box(s32 x0, s32 y0, s32 x1, s32 y1, BlitFn cb)
{
    ui_box_create(x0, y0, x1, y1, 0xB0u, cb, 0, 0);
}

/* the blit of descriptor `index` of the pause panel's table */
static Blit *sound(s32 index)
{
    return pp_NewMultiBlit(0, 0, &ARRAY_AT(pause_blits, index), 1);
}

static const u8 *lang_str(u32 off)
{
    return lang_table_string(lang_text.strs, off);
}

void pp_pause_panel_setup(s32 kind)
{
    s32 v;

    walk_disable = kind;
    pp_pause_panel_clear();
    v = walk_disable;
    if (v == 1) {
        s32 cx, h, y, wmax, lh, half;
        u32 off;

        if (pause_panel.blit_kind_1 == NULL) pause_panel.blit_kind_1 = sound(0);
        pause_msg_box_update();
        font_set_guarded(0xD);
        cx = pause_panel.anchor_x;
        h = pp_text_line_height();
        y = h * 2 + pause_panel.anchor_y;
        font_set_guarded(0xA);
        wmax = 0;
        for (off = 0; off != 0x20; off += 4) {
            u32 tab = (u32)bytes_be16(lang_text.header, 0x70) * 4u;
            s32 w = str_width(lang_table_string(lang_text.strings, tab + off + 4));

            if (wmax < w) wmax = w;
        }
        lh = pp_text_line_height();
        half = wmax / 2;
        panel_box(cx - half - 8, y - 4, half + cx + 8, lh * 8 + y + 4, NULL);
        pause_panel.blit_shared = sound(1);
        pause_panel.blit_kind_6 = sound(2);
    } else if (v == 6) {
        s32 cx, h, y, w, lh, half, wa, wb, n;

        pause_menu_flip = 0;
        pause_msg_box_update();
        font_set_guarded(0xA);
        cx = pause_pos[1].x;
        h = pp_text_line_height();
        y = pause_pos[1].y - h / 2;
        w = str_width(lang_str(0x388));
        lh = pp_text_line_height();
        half = w / 2;
        panel_box(cx - half - 8, y - 4, half + cx + 8, lh + y + 4, blit_controllers_present_update);
        font_set_guarded(0xB);
        wa = str_width(lang_str(0x2AC));
        wb = str_width(lang_str(0x2A8));
        if (!((u32)wb < (u32)wa)) wa = str_width(lang_str(0x2A8));
        n = race_local_humans();   /* a panel per view on this machine (race_seats.h) */
        if (n > 0) {
            s32 i;

            half = wa / 2;
            for (i = 0; i < n; i++) {
                s32 px = ARRAY_AT(pause_pos, (n - 1) * 4 + i).x;
                s32 h1 = pp_text_line_height();
                s32 py = ARRAY_AT(pause_pos, (race_local_humans() - 1) * 4 + i).y - h1;
                s32 h2 = pp_text_line_height();

                panel_box(px - half - 8, py - 4, half + px + 8, h2 * 2 + py + 4, NULL);
                n = race_local_humans();
            }
        }
        pause_panel.blit_shared = sound(1);
        pause_panel.blit_kind_7 = sound(4);
    } else if (v == 7 || v == 8) {
        s32 cx, h, y, w, lh, half;

        pause_menu_flip = 0;
        pause_msg_box_update();
        font_set_guarded(0xD);
        cx = pause_panel.anchor_x;
        h = pp_text_line_height();
        y = h * 2 + pause_panel.anchor_y;
        font_set_guarded(0xA);
        w = str_width(lang_str(0x360));
        lh = pp_text_line_height();
        half = w / 2;
        panel_box(cx - half - 8, y - 4, half + cx + 8, lh * 2 + y + 4, NULL);
        pause_panel.blit_shared = sound(1);
        pause_panel.blit_kind_8 = sound(3);
    }
}
