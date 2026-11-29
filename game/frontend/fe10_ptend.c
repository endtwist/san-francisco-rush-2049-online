/*
 * fe10_ptend — end-of-race screens.
 *
 * pause_msg_box_update is the message box; highscore_name_entry_draw draws the high-score name entry; results_stunts_table_draw and results_standings_battle_draw draw the stunt and battle
 * results tables. They share the text lock helper (take the display lock, set the font, release it) and the results background box.
 *
 * ROM: 0x800B438C (552 bytes)  pause_msg_box_update
 * ROM: 0x80104704  highscore_name_entry_draw (hs_entry_draw)
 * ROM: 0x80102448 (1336 bytes)  results_stunts_table_draw
 * ROM: 0x80101904 (1152 bytes)  results_standings_battle_draw
 *
 * Native: the state is the model's own: the players' profile chain (players[i].profile->slot->name), the stunt score records, the finish order of the cars (finish_order),
 * the results box rectangles, the name entry cursors and letters. The strings of the language tables are typed pointers (lang_table_string). The text and box callees are called directly; the
 * message box handle stays the id ui_box_create answers. The text is formatted by pp_text_sprintf, called directly with a typed argument list and the format as a C string (FMT_*); the
 * buffers are native local arrays. highscore_entry_anim is not a function of its own: its instructions are the tail of highscore_name_entry_draw, the letter grid and
 * the three keys at the end of hs_entry_draw.
 */
#include "native/host.h"
#include "race/race_seats.h"
#include "native/array_bounds.h"
#include "native/lang_table.h"
#include "render/rdl_text.h"

void pp_ui_box_move_record(const UiBox *box, s32 x1, s32 y1, s32 x2, s32 y2);    /* frontend/ui_box_move.c */
UiBox *pp_ui_box_create(s32 x1, s32 y1, s32 x2, s32 y2, s32 style, s32 anim, s32 anim_id, s32 own);

void pp_text_depth_set(f32 value);
s32 pp_text_font_set(s32 selection);
void pp_text_color_set(s32 mode);
s16 pp_text_line_height(void);
s32 pp_text_width(const u8 *str, s16 maxlen);
s32 pp_text_sprintf(u8 *dst, const u8 *fmt, const RdlArg *args);
void pp_text_draw(s16 x, s16 y, const u8 *object);
void pp_text_ellipsize_to_width(u8 *dst, const u8 *src, s16 maxWidth);
void pp_results_cell_box_draw(s32 x, s32 width, const u8 *color, s32 y, s32 height);

/* one argument of the text printer's argument list */
#define RDL_I(v) { 'i', { .i = (s32)(v) } }
#define RDL_S(str) { 'p', { .p = (str) } }
#define RDL_END { 0, { .i = 0 } }

/* the formats of the text printer */
static const u8 FMT_PAUSE_CONTROLLER[] = "CONTROLLER %d %s";   /* the controller number and the language string */
static const u8 FMT_PAUSE_PLAYER[] = "%s %s";                  /* the player's name and the language string */
static const u8 FMT_NUMBER[] = "%d";
#define FMT_STUNT_KEY FMT_NUMBER
#define FMT_STUNT_BEST FMT_NUMBER
#define FMT_STUNT_TRICK FMT_NUMBER

static const u8 blank_name[] = "DRONE";                        /* the string a computer car's row shows */

/* the text lock: osRecvMesg on the display message queue, set the font, osSendMesg */
static void font_lock_set(s32 font)
{

    text_mutex_take();
    pp_text_font_set(font);
    text_mutex_give();
}

static s32 text_width_of(const u8 *s) { return pp_text_width(s, -1); }
static const u8 *lang_str(u32 off) { return lang_table_string(lang_text.strs, off); }
/* entry k of the menu string list that the header's halfword at byte `header_off` starts */
static const u8 *menu_str(u32 header_off, u32 k)
{
    return lang_table_string(lang_text.strings, (u32)bytes_be16(lang_text.header, header_off) * 4u + k * 4u);
}
static void text_at(s32 x, s32 y, const u8 *s) { pp_text_draw((s16)x, (s16)y, s); }

/* {0,0,0,0xC0}; then for a tinted cell team 0 -> byte 2, 1 -> byte 0, 2 -> bytes 1+0, 3 -> byte 1 */
static void box_colour_set(u8 *c)
{
    c[0] = 0;
    c[1] = 0;
    c[2] = 0;
    c[3] = 0xC0;
}
static void box_colour_tint(u8 *c, s32 team)
{
    if (team == 0)
        c[2] = 0x80;
    else if (team == 1)
        c[0] = 0x80;
    else if (team == 2) {
        c[1] = 0x80;
        c[0] = 0x80;
    } else if (team == 3)
        c[1] = 0x80;
}

/* ROM: 0x800B438C */
#define MSG_BUF_LEN 0x50

void pause_msg_box_update(void)
{
    u8 buf[MSG_BUF_LEN];
    const u8 *str;
    s32 w;
    s32 x;
    s32 y;

    memset(buf, 0, sizeof buf);
    font_lock_set(0xD);
    if (pause_pad_present != 0) {
        RdlArg args[] = { RDL_I(menu_player + 1), RDL_S(lang_str(0x3A4)), RDL_END };

        pp_text_sprintf(buf, FMT_PAUSE_CONTROLLER, args);
        w = text_width_of(buf);
    } else {
        u32 state = (u32)walk_disable;

        if (state == 7 || state == 8) {
            str = menu_str(0x70, state);
            w = text_width_of(str);
        } else if (state == 6) {
            w = 0;
        } else {
            RdlArg args[] = { RDL_S(ARRAY_AT(players, menu_player).profile->slot->name), RDL_S(menu_str(0x70, 0)), RDL_END };

            pp_text_sprintf(buf, FMT_PAUSE_PLAYER, args);
            w = text_width_of(buf);
        }
    }
    x = pause_panel.anchor_x;
    y = pause_panel.anchor_y;
    if (pause_panel.box == NULL)
        pause_panel.box = pp_ui_box_create(-0x14, 0, -10, 10, 0xB0, 0, 0, 0);
    if (w == 0) {
        pp_ui_box_move_record(pause_panel.box, -0x14, 0, -10, 10);
        return;
    }
    {
        s32 h = pp_text_line_height();
        s32 half = w / 2;

        pp_ui_box_move_record(pause_panel.box, x - half - 8, y - 4, half + x + 8, h + y + 4);
    }
}

/* ROM: 0x80104704 */
/* the screen position of player p's name entry: the box record of the entry group (its y and x) */
static const ResultsBox *entry_box(s32 p) { return &ARRAY_AT(results_player_boxes, 4 * (s32)nplayers + p - 4); }

/* centred text: x - (width >> 1) */
static void centred_text(s32 x, s32 y, const u8 *s)
{
    u32 w = (u32)text_width_of(s);

    text_at((s32)((u32)x - (w >> 1)), y, s);
}

/* one of the three keys: colour 0x16 when the cursor is on it, else 0x10 */
static void key_draw(s32 cursor, s32 key, s32 x, s32 y, const u8 *label)
{
    pp_text_color_set(cursor == key ? 0x16 : 0x10);
    centred_text(x, y, label);
}

void hs_entry_draw(s32 p)
{
    u8 letter[2] = { 0, 0 };
    const s16 *cursor;
    const u8 *charset;
    s32 y;
    s32 x;
    s32 row_y;
    s32 col_x;
    s32 kx;
    s32 i;

    font_lock_set(0xC);
    y = entry_box(p)->y;
    x = entry_box(p)->centre_x;
    pp_text_color_set(1);
    {
        u32 w = (u32)text_width_of(lang_str(0x258));

        text_at((s32)((u32)x - (w >> 1)), y + 4, lang_str(0x258));   /* the ROM re-reads the pointer */
    }
    y = entry_box(p)->y;
    x = entry_box(p)->centre_x;
    pp_text_color_set(0x16);
    centred_text(x, y + 0xF, ARRAY_AT(entry_names, p).chars);
    y = entry_box(p)->y + 0x1E;
    x = entry_box(p)->centre_x;
    row_y = (s16)y;
    cursor = &ARRAY_AT(name_entry, p).cell;
    charset = name_entry_charset.charset;
    col_x = x - 0x30;
    for (i = 0; i != 0x36; i++) {
        letter[0] = charset[i];
        pp_text_color_set(*cursor == i ? 0x16 : 1);
        centred_text(col_x, row_y, letter);
        col_x += 0xC;
        if ((i + 1) % 9 == 0) {
            y += 0xA;
            col_x = entry_box(p)->centre_x;
            row_y = (s16)y;
            col_x -= 0x30;
        }
    }
    kx = entry_box(p)->centre_x - 0x24;
    key_draw(*cursor, -3, kx, row_y, &name_entry_key_labels[8]);
    kx += 0x24;
    key_draw(*cursor, -2, kx, row_y, &name_entry_key_labels[0]);
    kx += 0x24;
    key_draw(*cursor, -1, kx, row_y, &name_entry_key_labels[4]);
}

/* ROM: 0x80102448 */
#define STUNT_NUM_LEN 0x20
#define STUNT_ROWS 0xD

void results_stunts_table_draw(void)
{
    u8 col[4];
    u8 name_buf[0x20];
    u8 num[STUNT_NUM_LEN];
    s32 first = results_page_first(num_humans);   /* a page of four players in a larger match (race_seats.h) */
    s32 cols = results_page_count(num_humans) + 1;
    s32 r;
    s32 c;

    memset(num, 0, sizeof num);
    memset(name_buf, 0, sizeof name_buf);
    for (r = 0; r < STUNT_ROWS; r++) {
        if (cols <= 0)
            continue;
        for (c = 0; c != cols; c++) {
            s32 y;
            s32 x;
            s32 xo;
            s32 ys;

            if (r == 0 && c == 0)
                continue;
            y = r * 14 + 0x13;
            x = 0xA0 - cols * 60 / 2;
            xo = c * 60;
            ys = y;
            if (r >= 3) {
                if (r == 3 && c == 0) {
                    box_colour_set(col);
                    pp_results_cell_box_draw(x + xo, cols * 60, col, y, 7);
                }
                ys = y + 7;
            }
            box_colour_set(col);
            if (c > 0 && r > 0)
                box_colour_tint(col, first + c - 1);
            pp_results_cell_box_draw(x + xo, 0x3C, col, ys, 0xE);
        }
    }
    pp_text_depth_set(0.0f);
    justify = 1;
    justify_v = 1;
    font_lock_set(0xB);
    r = 0;
    do {
        if (cols > 0) {
            c = 0;
            do {
                s32 ys;
                const u8 *cell;

                if (r == 0 && c == 0) {
                    const u8 *page = results_page_label(num_humans);   /* "5-8/16": the page shown (race_seats.h) */

                    if (page != NULL) {
                        pp_text_color_set(1);
                        text_at(0xA0 - cols * 60 / 2 + 0x1E, 0x1A, page);
                    }
                    c++;
                    continue;
                }
                ys = r * 14 + 0x13;
                if (r >= 3)
                    ys += 7;
                cell = NULL;
                if (r == 0) {
                    s32 x = 0xA0 - cols * 60 / 2;

                    pp_text_color_set(race_seat_text_colour(first + c - 1));
                    cell = race_seat_name(first + c - 1);
                    pp_text_ellipsize_to_width(name_buf, cell, 0x3C);
                    text_at(x + c * 60 + 0x1E, ys + 7, name_buf);
                } else {
                    if (c == 0) {
                        font_lock_set(0xC);
                        if (r == 1) {
                            pp_text_color_set(1);
                            cell = lang_str(0x208);
                        } else if (r == 2) {
                            pp_text_color_set(1);
                            cell = lang_str(0x354);
                        } else {
                            cell = num;
                            pp_text_color_set(1);
                            RdlArg none[] = { RDL_END };

                            pp_text_sprintf(num, menu_str(0x4A, (u32)(r - 3)), none);
                        }
                    } else if (r == 1) {
                        RdlArg args[] = { RDL_I(ARRAY_AT(stunt_scores, first + c - 1).key), RDL_END };

                        cell = num;
                        pp_text_color_set(1);
                        pp_text_sprintf(num, FMT_STUNT_KEY, args);
                    } else if (r == 2) {
                        RdlArg args[] = { RDL_I(ARRAY_AT(stunt_scores, first + c - 1).best), RDL_END };

                        cell = num;
                        pp_text_color_set(1);
                        pp_text_sprintf(num, FMT_STUNT_BEST, args);
                    } else {
                        RdlArg args[] = { RDL_I((s32)ARRAY_AT(ARRAY_AT(stunt_scores, first + c - 1).hist, r - 3)), RDL_END };

                        cell = num;
                        pp_text_color_set(1);
                        pp_text_sprintf(num, FMT_STUNT_TRICK, args);
                    }
                    text_at((s32)((u32)c * 60u) - (s32)((u32)cols * 60u) / 2 + 0xBE, ys + 7, cell);
                }
                font_lock_set(0xB);
                c++;
            } while (c != cols);
        }
        r++;
    } while (r != STUNT_ROWS);
    pp_text_depth_set(-1.0f);
    justify_v = 3;
    justify = 0;
}

/* ROM: 0x80101904 */
#define BATTLE_NUM_LEN 0x20
#define BATTLE_COLS 3

void results_standings_battle_draw(void)
{
    u8 col[4];
    u8 name_buf[0x20];
    u8 num[BATTLE_NUM_LEN];
    s32 first = results_page_first(num_cars);   /* a page of four in a larger match (race_seats.h) */
    s32 rows = results_page_count(num_cars) + 1;
    const u8 *cell = NULL;
    s32 r;
    s32 c;

    memset(num, 0, sizeof num);
    memset(name_buf, 0, sizeof name_buf);
    if (rows > 0) {
        for (r = 0; r != rows; r++)
            for (c = 0; c != BATTLE_COLS; c++) {
                if (r == 0 && c == 0)
                    continue;
                box_colour_set(col);
                if (c > 0 && r > 0)
                    box_colour_tint(col, ARRAY_AT(team_table, ARRAY_AT(finish_order, first + r - 1).player));
                pp_results_cell_box_draw(c * 60 + 0x46, 0x3C, col, r * 14 + 0x24, 0xE);
            }
    }
    pp_text_depth_set(0.0f);
    justify = 1;
    justify_v = 1;
    font_lock_set(0xB);
    if (rows <= 0) {
        pp_text_depth_set(-1.0f);
        justify_v = 3;
        justify = 0;
        return;
    }
    for (r = 0; r != rows; r++)
        for (c = 0; c != BATTLE_COLS; c++) {
            if (r == 0 && c == 0) {
                const u8 *page = results_page_label(num_cars);   /* "5-8/16": the page shown (race_seats.h) */

                if (page != NULL) {
                    pp_text_color_set(1);
                    text_at(0x64, 0x2B, page);
                }
                continue;
            }
            if (c == 0) {
                s32 y = (s16)(r * 14 + 0x2B);
                s32 v;

                font_lock_set(0xB);
                v = ARRAY_AT(finish_order, first + r - 1).player;
                if (v < num_humans) {
                    pp_text_color_set(race_seat_text_colour(ARRAY_AT(team_table, v)));
                    cell = race_seat_name(v);
                } else {
                    cell = blank_name;
                    pp_text_color_set(4);
                }
                pp_text_ellipsize_to_width(name_buf, cell, 0x3C);
                text_at(0x64, y, name_buf);
                continue;
            }
            if (r == 0) {
                if (c == 1) {
                    pp_text_color_set(1);
                    cell = lang_str(0x208);
                } else if (c == 2) {
                    pp_text_color_set(1);
                    cell = lang_str(0x30);
                }
            } else {
                s32 n = 0;

                cell = num;
                if (c == 1) {
                    s32 v = ARRAY_AT(finish_order, first + r - 1).player;

                    n = game_car[ARRAY_AT(players, v).car_slot].pl_kills;
                } else if (c == 2) {
                    if (num_humans > 0) {
                        s32 k;
                        s32 v = ARRAY_AT(finish_order, first + r - 1).player;

                        for (k = 0; k < num_humans; k++) {
                            s32 e = *battle_score_cell(k, v);

                            n += e < 0 ? -e : e;
                        }
                    }
                }
                RdlArg args[] = { RDL_I(n), RDL_END };

                pp_text_color_set(1);
                pp_text_sprintf(num, FMT_NUMBER, args);
            }
            text_at(c * 60 + 0x64, r * 14 + 0x2B, cell);
        }
    pp_text_depth_set(-1.0f);
    justify_v = 3;
    justify = 0;
}
