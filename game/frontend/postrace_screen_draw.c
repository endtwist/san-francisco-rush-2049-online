/*
 * postrace_screen_draw — draws the high-score and name-entry screens.
 *
 * Task handler (returns 1). Switches on the screen state results_screen_mode: 1 the unlocks message (unlocks_msg_draw); 2 the entered name
 * (entry_name, at most 22 characters) laid out centred in two rows, one glyph at a time; 3 for each player whose new_aux flag is 1 the high-score name
 * entry; 4 ghost_save_draw; 5 the top-5 table of the record kind results.record_kind (rank with "%d", team colour from places and player_text_colors,
 * name column ellipsized to its width, score right-aligned at x 304).
 *
 * ROM: 0x80105480 (1780 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/host.h"
#include "native/lang_table.h"
#include "native/mutexes.h"
#include "frontend/text_native.h"
void pp_unlocks_msg_draw(void);
s32 pp_text_char_count(const u8 *string);
void pp_text_ellipsize_to_width(u8 *dst, const u8 *src, s16 maxWidth);
void hs_entry_draw(s32 p);    /* frontend/fe10_ptend.c: the high-score name entry of a player */
void pp_ghost_save_draw(void);
int records_online_postrace_active(void);   /* records_online.c (NEW) */
void records_online_postrace_draw(void);

#define COLOR(c) pp_text_color_set(c)
#define DRAW(x, y, s) pp_text_draw((s16)(x), (s16)(y), s)

static u32 string_width_px(const u8 *s) { return (u32)pp_text_width(s, -1); }

/* the team colour of a row of the table of the current record kind (1 when the slot is empty) */
static void team_color(s32 row)
{
    s32 v = ARRAY_AT(ARRAY_AT(places, results.record_kind).slot, row);

    COLOR(v == -1 ? 1u : (u32)race_seat_text_colour(v));
}

s32 pp_postrace_screen_draw(Blit *blit)
{
    u8 glyph[2];
    u8 rank[104];
    u8 name[256];

    (void)blit;
    pp_text_depth_set(0.0f);
    switch ((u32)results_screen_mode) {
    case 1:
        pp_unlocks_msg_draw();
        break;
    case 2: {
        u32 len;
        s32 n, per, x0, x, y;

        font_set_guarded(11);
        COLOR(1);
        DRAW(0xA0 - (string_width_px(lang_table_string(lang_text.strs, 0x100)) >> 1), 0x50, lang_table_string(lang_text.strs, 0x100));
        DRAW(0xA0 - (string_width_px(lang_table_string(lang_text.strs, 0x104)) >> 1), 0x78, lang_table_string(lang_text.strs, 0x104));
        len = (u32)pp_text_char_count(entry_name);
        n = len < 23 ? pp_text_char_count(entry_name) : 22;
        per = (n + 1) / 2;
        glyph[1] = 0;
        x0 = 0xA0 - per * 10 / 2;
        x = x0;
        y = 0x5F;
        if (n > 0) {
            s32 k = 0;
            s32 p = 0;

            do {
                u32 w;

                glyph[0] = entry_name[array_index(p, sizeof entry_name, __LINE__)];
                w = string_width_px(glyph);
                DRAW((u32)(x + 5) - (w >> 1), y, glyph);
                k++;
                x += 10;
                if (k % per == 0) { x = x0; y += 10; }
                p++;
            } while (k != n);
        }
        break;
    }
    case 3: {
        s32 np = race_local_humans();   /* the players on this machine (race_seats.h) */
        s32 i;

        for (i = 0; i < np; i++) {
            if (ARRAY_AT(new_aux, i).flag == 1) {
                hs_entry_draw(i);
                np = race_local_humans();
            }
        }
        break;
    }
    case 4:
        pp_ghost_save_draw();
        break;
    case 5: {
        u32 w;

        if (records_online_postrace_active()) {   /* NEW: a run of the online boards (records_online.c) */
            records_online_postrace_draw();
            break;
        }
        s32 y = 0x4C;
        s32 r;
        const u8 *title;

        font_set_guarded(13);
        COLOR(1);
        title = lang_table_string(lang_text.strings, (u32)bytes_be16(lang_text.header, 0x36) * 4u + (u32)(results.record_kind * 4));
        w = string_width_px(title);
        DRAW(0xA0 - (w >> 1), 10, title);
        for (r = 0; r < 5; r++, y += 0x18) {
            u32 wr;

            lib_sprintf((char *)rank, (const char *)fmt_place, r + 1);
            font_set_guarded(5);
            team_color(r);
            wr = string_width_px(rank);
            DRAW(0x10, y, rank);
            font_set_guarded(11);
            DRAW(wr + 0x10, y + 2, lang_table_string(lang_text.strings, (u32)bytes_be16(lang_text.header, 0x6E) * 4u + (u32)r * 4u));
        }
        for (r = 0; r < 5; r++) {
            font_set_guarded(10);
            team_color(r);
            pp_text_ellipsize_to_width(name, ARRAY_AT(standings_names, r).name, 0xA0);
            DRAW(0x45, 0x50 + r * 0x18, name);
        }
        for (r = 0; r < 5; r++) {
            const u8 *nm = ARRAY_AT(standings_text, r).text;

            font_set_guarded(2);
            team_color(r);
            DRAW(0x130 - string_width_px(nm), 0x50 + r * 0x18, nm);
        }
        break;
    }
    default:
        break;
    }
    pp_text_depth_set(-1.0f);
    return 1;
}
