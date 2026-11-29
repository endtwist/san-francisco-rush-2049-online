/*
 * controller_missing_ticker — scrolls a message across the screen for the first player whose controller is not connected.
 *
 * Not a countdown. Each frame it scans the local players (one when game_mode is 2,
 * otherwise num_humans) for the first pad whose connected flag is 0 and stores that
 * index at first_missing_pad. If every pad is connected it parks the scroll position
 * (word controller_missing_x) at 320 and returns. Otherwise it builds a line from the
 * pointers at byte offsets 496, 500, 504, 508 and 512 of the lang_strs table, with
 * the player number (index + 1) and the player count, and draws it in font 11,
 * colour 22 at x = the scroll position. The line is at y = 8 when the game state has
 * bit 0x40000000, 4 or 8 set and at y = 205 otherwise, and is not drawn while game
 * state bit 1 or 2 is set. Each frame the position moves 1 pixel left; when the
 * line has scrolled fully off the left edge (text_width measures it) it wraps to 320.
 *
 * ROM: 0x800FBC30 (496 bytes)
 * Native: the pads are pads[] (PadState.connected), the language strings are entries of lang_text.strs (native/lang_table.h, byte offsets 496 .. 512), the scroll
 * position is controller_missing_x and the first pad without a controller first_missing_pad. The two text buffers (the number, 8 bytes; the line, 256 bytes) are local arrays; the two format strings ("%d" and "%s%s%s%s%s%d%s") are string literals; the text functions are the
 * typed pp_text_* ones. The font lock is MUTEX_FONT (platform state).
 *
 */
#include "native/mutex_ids.h"
#include "race/race_seats.h"
#include "frontend/fe10_pt_text.h"

u8 *pp_strcat(u8 *dest, const u8 *src);   /* libc/strcat.c */

void pp_controller_missing_ticker(void);

void pp_controller_missing_ticker(void)
{
    u8 number[8];
    u8 line[256];
    s32 n;
    s32 i;
    u32 state;
    s32 x;
    s32 w;

    n = game_mode == 2 ? 1 : race_local_humans();   /* the controllers on this machine; a remote seat's pad comes from the host (race_seats.h) */
    for (i = 0; i < n; i++) {
        if (ARRAY_AT(pads, i).connected == 0) {
            break;
        }
    }
    first_missing_pad = i;
    if (!(i < n)) {
        controller_missing_x = 320;
        return;
    }
    memset(number, 0, sizeof number);
    memset(line, 0, sizeof line);
    {
        RdlArg number_args[] = { RDL_I(i + 1), RDL_END };
        RdlArg line_args[] = { RDL_S(lang_table_string(lang_text.strs, 496)), RDL_S(number), RDL_S(lang_table_string(lang_text.strs, 500)), RDL_S(number),
                               RDL_S(lang_table_string(lang_text.strs, 504)), RDL_I(n), RDL_S(lang_table_string(lang_text.strs, 508)), RDL_END };

        pp_text_sprintf(number, (const u8 *)"%d", number_args);
        pp_text_sprintf(line, (const u8 *)"%s%s%s%s%s%d%s", line_args);
    }
    pp_strcat(line, lang_table_string(lang_text.strs, 512));
    mutex_take(MUTEX_FONT);
    pp_text_font_set(11);
    mutex_give(MUTEX_FONT);
    pp_text_color_set(22);
    state = gstate;
    if (!(state & 1) && !(state & 2)) {
        if ((state & 1073741824) || (state & 4) || (state & 8)) {
            pp_text_draw((s16)controller_missing_x, 8, line);
        } else {
            pp_text_draw((s16)controller_missing_x, 205, line);
        }
    }
    x = controller_missing_x;
    w = pp_text_width(line, -1);
    controller_missing_x = x - 1;
    if (x - 1 < -w) {
        controller_missing_x = 320;
    }
}
