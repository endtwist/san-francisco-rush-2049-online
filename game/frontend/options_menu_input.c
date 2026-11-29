/*
 * options_menu_input — one input step of the options menu.
 *
 * Picks the pressed and held masks (the attract-mode words in demo states, otherwise the menu player's pad), moves the cursor up and down over the 14
 * rows, skipping rows that are disabled, and keeps the scroll offset of the visible window in range. On left or right it changes the row's option: row
 * 0 cycles the language (0..5) and applies it, the other rows flip a switch of the options. Then it runs the per-frame row animation and, on exit,
 * options_menu_leave and pp_pause_panel_setup(1).
 *
 * ROM: 0x800DB1E0 (1400 bytes)
 */
#include "native/types.h"
#include "native/language.h"
#include "native/array_idx.h"
#include "modes/modes.h"
#include "race/race_seats.h"
void pp_lang_update(void);
void pp_options_menu_leave(void);
void pp_options_menu_anim(void);
void pp_options_menu_setup(void);
void menu_input_sound_updown(s32 arg0);
void pp_menu_input_sound_play(s32 arg0);
void pp_pause_panel_setup(s32 kind);

#define MODE_ATTRACT_MASK 0x7C03FFFEu   /* the game states that run the options menu from the attract demo */

void menu_input_sound_leftright(s32 input);   /* audio/menu_input_sound_leftright.c */
void pp_options_title_box_place(void);           /* options_title_box_place.c */

/* the option byte that row `row` (2..13) flips on left or right */
static s8 *option_flag_of_row(u32 row)
{
    switch (row) {
    case 2: return &options.value;
    case 3: return &options.radar_on;
    case 4: return &options.clock_on;
    case 5: return &options.countdown_clock_on;
    case 6: return &options.tach_on;
    case 7: return &options.speedo_on;
    case 8: return &options.odometer_on;
    case 9: return &options.counters_on;
    case 10: return &options.shifter_on;
    case 11: return &options.metric;
    case 12: return &options.wrong_way_on;
    default: return &options.coin_display;    /* row 13 */
    }
}

void pp_options_menu_input(void)
{
    u32 pressed, held;
    s32 v;
    s32 rows;
    s32 want;

    if (gstate & MODE_ATTRACT_MASK) {
        held = any_edge;
        pressed = any_repeat;
    } else {
        s32 p = menu_player;
        held = pad_edge_latched[array_idx(p, 4)];
        pressed = repeat[array_idx(p, 4)].buttons;
    }
    if (options_menu.built == 0) {
        pp_options_menu_setup();
    }
    if (held & 5) {
        pp_menu_input_sound_play(held);
        options_exit_request = 2;
    } else if (pressed & 0x400) {
        menu_input_sound_updown(pressed);
        v = options_cursor;
        do {
            v = (s16)(v - 1);
            if (v < 0) {
                v = 13;
            }
        } while (options_menu_rows[array_idx(v, 14)].enabled == 0);
        options_cursor = (s16)v;
    } else if (pressed & 0x800) {
        menu_input_sound_updown(pressed);
        v = options_cursor;
        do {
            v = (s16)(v + 1);
            if (v >= 14) {
                v = 0;
            }
        } while (options_menu_rows[array_idx(v, 14)].enabled == 0);
        options_cursor = (s16)v;
    }
    /* scroll offset: centre the cursor in a window of `rows`, clamp to [0, 14-rows] */
    rows = options_list.visible_rows;
    want = options_cursor - rows / 2;
    v = options_list.scroll;
    if (v < want) {
        options_list.scroll = (s16)want;
        v = options_list.scroll;
    }
    if (want < v) {
        options_list.scroll = (s16)want;
        v = options_list.scroll;
    }
    if (14 - rows < v) {
        options_list.scroll = (s16)(14 - rows);
        v = options_list.scroll;
    }
    if (v < 0) {
        options_list.scroll = 0;
    }
    if (held & 0x3000) {
        s32 dir = (held & 0x1000) ? -1 : 1;
        u32 row;

        menu_input_sound_leftright((s32)held);
        row = (u16)options_cursor;
        if (row == 0) {
            s32 x;

            language_set((s16)(language_get() + dir));
            x = language_get();
            if (x < 0) {
                language_set(5);
                x = language_get();
            } else if (x >= 6) {
                language_set(0);
                x = language_get();
            }
            options.language = (s8)x;
            language_chosen = 1;
            pp_lang_update();
        } else if (row == 1) {
            options.player_arrows = (s8)(options.player_arrows == 0);
        } else if (row < 14) {
            s8 *flag = option_flag_of_row(row);

            *flag = (s8)(*flag ^ 1);
        }
        if ((gstate & MODE_ATTRACT_MASK) == 0) {
            init_state_begin();
        }
    }
    pp_options_menu_anim();
    if (gstate & 0x7C0000u) {
        s32 none = pads[array_idx(menu_player, RACE_SEATS)].connected == 0;

        if (none != options_menu.controller_removed) {
            options_menu.controller_removed = (s8)(pads[array_idx(menu_player, RACE_SEATS)].connected == 0);
            pp_options_title_box_place();
        }
    }
    if (abort_flag != 0) {
        pp_options_menu_leave();
        if (gstate & MODE_ATTRACT_MASK) {
            gstate_next = 4;
        } else {
            pp_pause_panel_setup(1);
        }
    } else if (options_exit_request != 0) {
        pp_options_menu_leave();
        if (gstate & MODE_ATTRACT_MASK) {
            gstate_next = 16;
        } else {
            pp_pause_panel_setup(1);
        }
    }
}
