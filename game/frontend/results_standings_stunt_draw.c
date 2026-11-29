/*
 * results_standings_stunt_draw — draws the stunt-mode results table.
 *
 * One row per car plus a header row, three columns: the player's name, the stunt score and the best stunt score. Cells are boxed in the player's
 * colour (blue, red, yellow, green) and the numbers are printed with fmt_stunt_score and fmt_stunt_best. Each font change is taken under the text
 * lock. Called for game mode 4 by results_menu_draw.
 *
 * ROM: 0x80101D84 (1176 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/host.h"
#include "native/array_bounds.h"
#include "native/lang_table.h"
#include "native/n64_stage.h"
#include "render/rdl_text.h"
#include "frontend/text_native.h"

s32 pp_text_sprintf(u8 *dst, const u8 *fmt, const RdlArg *args);
void pp_results_cell_box_draw(s32 x, s32 width, const u8 *color, s32 y, s32 height);   /* frontend/results_cell_box_draw.c */
void pp_text_ellipsize_to_width(u8 *dst, const u8 *src, s16 maxWidth);                  /* race/text_ellipsize_to_width.c */

static void slot_locked(s32 sel)
{
    text_mutex_take();
    pp_text_font_set(sel);
    text_mutex_give();
}

void pp_results_standings_stunt_draw(void)
{
    u8 col[4];
    u8 name[0xCC];
    u8 num[0x28];
    s32 first = results_page_first(num_cars);   /* a page of four in a larger match (race_seats.h) */
    s32 nrows = results_page_count(num_cars) + 1, ncols = 3, r, c;
    const u8 *text = NULL;

    memset(col, 0, sizeof col);
    memset(name, 0, sizeof name);
    memset(num, 0, sizeof num);
    for (r = 0; r < nrows; r++)
        for (c = 0; c < ncols; c++) {
            if (r == 0 && c == 0)
                continue;
            col[0] = 0;
            col[1] = 0;
            col[2] = 0;
            col[3] = 0xC0;
            if (c > 0 && r > 0) {
                switch (ARRAY_AT(finish_order, first + r - 1).player) {
                case 0: col[2] = 0x80; break;
                case 1: col[0] = 0x80; break;
                case 2: col[1] = 0x80; col[0] = 0x80; break;
                case 3: col[1] = 0x80; break;
                default: break;
                }
            }
            pp_results_cell_box_draw(c * 60 + 70, 60, col, r * 14 + 36, 14);
        }
    pp_text_depth_set(0.0f);
    justify = 1;
    justify_v = 1;
    slot_locked(11);
    for (r = 0; r < nrows; r++) {
        for (c = 0; c < ncols; c++) {
            if (r == 0 && c == 0) {
                const u8 *page = results_page_label(num_cars);   /* "5-8/16": the page shown (race_seats.h) */

                if (page != NULL) {
                    pp_text_color_set(1);
                    pp_text_draw(100, 43, page);
                }
                continue;
            }
            if (c == 0) {
                s32 y = (s16)(r * 14 + 43), x = (s16)(c * 60 + 100);
                s32 slot;

                slot_locked(11);
                slot = ARRAY_AT(finish_order, first + r - 1).player;
                if (slot < num_humans) {
                    pp_text_color_set(race_seat_text_colour(slot));
                    slot = ARRAY_AT(finish_order, first + r - 1).player;
                    text = race_seat_name(slot);   /* a remote seat: the name the host handed over (race_seats.h) */
                } else {
                    text = stunt_drone_name;
                    pp_text_color_set(4);
                }
                pp_text_ellipsize_to_width(name, text, 60);
                pp_text_draw((s16)x, (s16)y, name);
                slot_locked(11);
                continue;
            }
            if (r == 0) {
                slot_locked(12);
                if (c == 1) {
                    pp_text_color_set(1);
                    text = lang_table_string(lang_text.strs, 0x208);
                } else if (c == 2) {
                    pp_text_color_set(1);
                    text = lang_table_string(lang_text.strs, 0x354);
                }
            } else if (c == 1) {
                pp_text_color_set(1);
                text = num;
                {
                    const RdlArg args[] = { { 'i', { .i = (s32)ARRAY_AT(stunt_scores, ARRAY_AT(finish_order, first + r - 1).player).key } }, { 0, { 0 } } };

                    pp_text_sprintf(num, fmt_stunt_score, args);
                }
            } else if (c == 2) {
                pp_text_color_set(1);
                text = num;
                {
                    const RdlArg args[] = { { 'i', { .i = (s32)ARRAY_AT(stunt_scores, ARRAY_AT(finish_order, first + r - 1).player).best } }, { 0, { 0 } } };

                    pp_text_sprintf(num, fmt_stunt_best, args);
                }
            }
            if (c != 0)
                pp_text_draw((s16)(c * 60 + 100), (s16)(r * 14 + 43), text);
            slot_locked(11);
        }
    }
    pp_text_depth_set(-1.0f);
    justify_v = 3;
    justify = 0;
}
