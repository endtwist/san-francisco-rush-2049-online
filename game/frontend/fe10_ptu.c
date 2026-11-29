/*
 * fe10_ptu — three post-race drawers: kills table, unlocks message and ghost save screen.
 *
 * results_kills_table_draw draws the kills table; unlocks_msg_draw draws the new-unlocks message; ghost_save_draw draws the ghost save screen.
 * They share the text helpers of fe10_pt_text.h and a framed text box (text_draw_wrapped with ui_box_move).
 *
 * ROM: 0x80102980 (1456 bytes)  results_kills_table_draw
 * ROM: 0x80103D28 (2516 bytes)  unlocks_msg_draw
 * ROM: 0x80104B14 (2404 bytes)  ghost_save_draw
 *
 * Native: the kills table reads the finishing teams team_table[], the names players[i].profile->slot->name, the kill counts score_grid[] (four per column) and the
 * stunt-less car record game_car[].pl_kills; the unlocks message compares the unlock tables unlock_*[player] with their snapshots old_unlock_*[player] taken before the
 * race (new_flag[] says which player has news), places its text by the player's box results_player_boxes[(nplayers - 1) * 4 + player] and sizes the player's box group
 * results_boxes[player].handle with it; the ghost save screen reads ghost.compressed (the entry being saved), ghost.save_port, the per-port entry slots pak_port_slots[] and states
 * ghost_port_status[], the port names ui_word_table[] and the ghost_save flags. The text buffers are local arrays.
 */
#include "fe10_pt_text.h"
#include "race/race_seats.h"

void pp_ui_box_move_record(const UiBox *box, s32 x1, s32 y1, s32 x2, s32 y2);    /* frontend/ui_box_move.c */

#define NAME_LEN 144
#define NUM_LEN 40

/* the 19 track flags of a player's unlock row: one byte each, in the order of the record's members */
_Static_assert(sizeof(UnlockRec) == 19, "UnlockRec is 19 flag bytes");
static const u8 *track_flags(s32 player) { return (const u8 *)&ARRAY_AT(unlock_tracks, player); }

static s32 line_h(void) { return pp_text_line_height(); }

/* {0,0,0,0xC0}; then for a tinted cell team 0 -> byte 2, 1 -> byte 0, 2 -> bytes 1 and 0, 3 -> byte 1 (value v) */
static void box_colour(u8 c[4])
{
    c[0] = 0;
    c[1] = 0;
    c[2] = 0;
    c[3] = 0xC0;
}
static void tint(u8 c[4], s32 team, u8 v)
{
    if (team == 0)
        c[2] = v;
    else if (team == 1)
        c[0] = v;
    else if (team == 2) {
        c[1] = v;
        c[0] = v;
    } else if (team == 3)
        c[1] = v;
}

static const u8 *player_name(s32 player)
{
    return race_seat_name(player);   /* a remote seat: the name the host handed over (race_seats.h) */
}

void pp_results_kills_table_draw(void)
{
    u8 colour[4];
    u8 name[NAME_LEN];
    u8 number[NUM_LEN];
    const u8 *text = NULL;
    s32 n = num_humans;
    s32 scorer0 = results_grid_first(n, 0);   /* a page of scorers and one of victims in a larger match (race_seats.h) */
    s32 victim0 = results_grid_first(n, 1);
    s32 rows = results_grid_count(n, 1) + 2;
    s32 cols = results_grid_count(n, 0) + 1;
    s32 r;
    s32 c;

    memset(colour, 0, sizeof colour);
    memset(name, 0, sizeof name);
    memset(number, 0, sizeof number);
    for (r = 0; r < rows; r++) {
        for (c = 0; c < cols; c++) {
            s32 y;
            s32 x;
            s32 box_y;

            if (r == 0 && c == 0)
                continue;
            y = r * 16 - rows * 16 / 2 + 0x6E;
            x = 0xA0 - cols * 60 / 2 + c * 60;
            box_y = y;
            if (r >= 2) {
                if (r == 2 && c == 0) {
                    box_colour(colour);
                    pp_results_cell_box_draw(x, cols * 60, colour, y, 8);
                }
                box_y = y + 8;
            }
            box_colour(colour);
            if (c != 0 && r != 0)
                tint(colour, ARRAY_AT(team_table, scorer0 + c - 1), scorer0 + c + 1 == victim0 + r ? 0x40 : 0x80);
            pp_results_cell_box_draw(x, 0x3C, colour, box_y, 0x10);
        }
    }
    pp_text_depth_set(0.0f);
    justify = 1;
    justify_v = 1;
    font_locked(0xB);
    for (r = 0; r < rows; r++) {
        for (c = 0; c < cols; c++) {
            s32 y;

            if (r == 0 && c == 0)
                continue;
            y = r * 16 - rows * 16 / 2 + 0x6E;
            if (r >= 2)
                y += 8;
            if (r == 0) {
                s32 x = 0xA0 - cols * 60 / 2;

                pp_text_color_set(race_seat_text_colour(ARRAY_AT(team_table, scorer0 + c - 1)));
                text = player_name(scorer0 + c - 1);
                pp_text_ellipsize_to_width(name, text, 0x3C);
                pp_text_draw((s16)(x + c * 60 + 0x1E), (s16)(y + 8), name);
                continue;
            }
            if (c == 0) {
                if (r == 1) {
                    pp_text_color_set(1);
                    text = lang_string(0x208);
                } else {
                    s32 x = 0xA0 - cols * 60 / 2;

                    pp_text_color_set(race_seat_text_colour(ARRAY_AT(team_table, victim0 + r - 2)));
                    text = player_name(victim0 + r - 2);
                    pp_text_ellipsize_to_width(name, text, 0x3C);
                    pp_text_draw((s16)(x + 0x1E), (s16)(y + 8), name);
                    continue;
                }
            } else if (r == 1) {
                RdlArg args[] = { RDL_I(ARRAY_AT(game_car, player_first_byte(scorer0 + c - 1)).pl_kills), RDL_END };

                text = number;
                pp_text_color_set(1);
                pp_text_sprintf(number, fmt_kills_count, args);
            } else {
                RdlArg args[] = { RDL_I(*battle_score_cell(scorer0 + c - 1, victim0 + r - 2)), RDL_END };

                text = number;
                pp_text_color_set(scorer0 + c + 1 == victim0 + r ? 4 : 1);
                pp_text_sprintf(number, fmt_kills_score, args);
            }
            pp_text_draw((s16)(c * 60 - cols * 60 / 2 + 0xBE), (s16)(y + 8), text);
        }
    }
    pp_text_depth_set(-1.0f);
    justify_v = 3;
    justify = 0;
}

/* the number of items of one group newly earned: its flag is set and was not set in the snapshot */
static s32 unlocks_count(const s8 *now, const s8 *before, s32 count)
{
    s32 earned = 0;
    s32 i;

    for (i = 0; i < count; i++)
        if (now[i] != 0 && before[i] == 0)
            earned++;
    return earned;
}

/* the track flags, which are bytes of a record of their own */
static s32 track_count(const u8 *now, const u8 *before, s32 count)
{
    s32 earned = 0;
    s32 i;

    for (i = 0; i < count; i++)
        if ((s8)now[i] != 0 && (s8)before[i] == 0)
            earned++;
    return earned;
}

/* the five groups with a formatted line each: for every item newly earned a line "(item) (second text)" centred at x; returns y after them */
static s32 unlocks_draw(const s8 *now, const s8 *before, s32 count, const u8 *fmt, u32 item_index, u32 second_offset, s32 x, s32 y, u8 *buf)
{
    s32 i;

    for (i = 0; i < count; i++) {
        const u8 *first;
        const u8 *second;
        RdlArg args[3];

        if (now[i] == 0 || before[i] != 0)
            continue;
        first = lang_label(item_index, (u32)i);
        if (second_offset == 0)
            second = lang_string(0xA8);
        else
            second = lang_table_string(lang_text.strings, (u32)bytes_be16(lang_text.header, 4) * 4u + second_offset);
        args[0].k = 'p';
        args[0].v.p = first;
        args[1].k = 'p';
        args[1].v.p = second;
        args[2].k = 0;
        args[2].v.i = 0;
        pp_text_sprintf(buf, fmt, args);
        text_centred(x, y, buf);
        y += line_h();
    }
    return y;
}

void pp_unlocks_msg_draw(void)
{
    u8 line[NAME_LEN];
    s32 p;

    memset(line, 0, sizeof line);
    font_locked(0xB);
    for (p = 0; p < race_local_humans(); p++) {   /* the players on this machine (race_seats.h) */
        const u8 *tracks_now;
        const u8 *tracks_before;
        const ResultsBox *box;
        s32 k;
        s32 x;
        s32 y;
        s32 cx;
        s32 i;

        if (ARRAY_AT(new_flag, p).flag == 0)
            continue;
        tracks_now = track_flags(p);
        tracks_before = ARRAY_AT(old_unlock_tracks, p).track;
        k = 3;
        k += track_count(tracks_now, tracks_before, 19);
        k += unlocks_count(ARRAY_AT(unlock_cars, p).car, ARRAY_AT(old_unlock_cars, p).car, 13);
        k += unlocks_count(ARRAY_AT(unlock_circuits, p).circuit, ARRAY_AT(old_unlock_circuits, p).circuit, 4);
        k += unlocks_count(ARRAY_AT(unlock_trans, p).trans, ARRAY_AT(old_unlock_trans, p).trans, 8);
        k += unlocks_count(ARRAY_AT(unlock_engines, p).engine, ARRAY_AT(old_unlock_engines, p).engine, 9);
        k += unlocks_count(ARRAY_AT(unlock_tires, p).tire, ARRAY_AT(old_unlock_tires, p).tire, 5);
        k += unlocks_count(ARRAY_AT(unlock_frames, p).frame, ARRAY_AT(old_unlock_frames, p).frame, 6);
        box = &ARRAY_AT(results_player_boxes, (nplayers - 1) * 4 + p);
        x = box->centre_x;
        y = box->centre_y - (s32)((u32)line_h() * (u32)k) / 2;
        if (ARRAY_AT(results_boxes, p).handle != NULL) {
            s32 x0 = box->x;
            s32 w = box->w;

            pp_ui_box_move_record(ARRAY_AT(results_boxes, p).handle, x0, y - 4, w + x0, (u32)line_h() * (u32)k + (u32)y + 4);
        }
        pp_text_color_set(1);
        cx = (s16)x;
        text_centred(cx, y, lang_string(0xDC));
        y += line_h();
        text_centred(cx, y, lang_string(0xE0));
        y += 2 * line_h();
        pp_text_color_set(0x16);
        for (i = 0; i < 19; i++) {
            if ((s8)tracks_now[i] == 0 || (s8)tracks_before[i] != 0)
                continue;
            text_centred(cx, y, ARRAY_AT(track_name_strings, i));
            y += line_h();
        }
        for (i = 0; i < 13; i++) {
            if (ARRAY_AT(unlock_cars, p).car[i] == 0 || ARRAY_AT(old_unlock_cars, p).car[i] != 0)
                continue;
            text_centred(cx, y, ARRAY_AT(car_name_strings, i));
            y += line_h();
        }
        y = unlocks_draw(ARRAY_AT(unlock_circuits, p).circuit, ARRAY_AT(old_unlock_circuits, p).circuit, 4, fmt_unlock_circuits, 0x58, 0, cx, y, line);
        y = unlocks_draw(ARRAY_AT(unlock_trans, p).trans, ARRAY_AT(old_unlock_trans, p).trans, 8, fmt_unlock_trans, 8, 4, cx, y, line);
        y = unlocks_draw(ARRAY_AT(unlock_engines, p).engine, ARRAY_AT(old_unlock_engines, p).engine, 9, fmt_unlock_engines, 0xC, 0xC, cx, y, line);
        y = unlocks_draw(ARRAY_AT(unlock_tires, p).tire, ARRAY_AT(old_unlock_tires, p).tire, 5, fmt_unlock_tires, 0xE, 0x10, cx, y, line);
        y = unlocks_draw(ARRAY_AT(unlock_frames, p).frame, ARRAY_AT(old_unlock_frames, p).frame, 6, fmt_unlock_frames, 0x10, 0x14, cx, y, line);
    }
}

/* sprintf (buf, fmt, t / 60, t % 60, (t * 1000) % 1000) of a record time, truncated as the ROM (trunc.w.s) */
static void ghost_time(u8 *buf, const u8 *fmt, f32 t)
{
    s32 seconds = pp_f2i_s32(t);
    f32 millis = t * 1000.0f;
    f32 minutes = t / 60.0f;
    s32 m = pp_f2i_s32(minutes);
    s32 q = pp_f2i_s32(millis);
    RdlArg args[] = { RDL_I(m), RDL_I(seconds % 60), RDL_I(q % 1000), RDL_END };

    pp_text_sprintf(buf, fmt, args);
}

/* the framed message box (justify 1 / 3), `lines` rows high */
static void ghost_box(s32 lines, const u8 *str)
{
    s32 h;

    if (lines == 4) {             /* the line height is read before the two justify stores */
        h = line_h();
        justify = 1;
        justify_v = 3;
    } else {
        justify = 1;
        justify_v = 3;
        h = line_h();
    }
    pp_text_draw_wrapped(0xA0, 0x6E, 0x82, (s16)(h * lines), -1, 0, (u8 *)str);
    justify = 0;
    justify_v = 3;
}

/* the entry a save port holds */
static const PakEntry *port_entry(s32 port)
{
    return ARRAY_AT(pak_port_slots, port).slot->entry;
}

/* the name of a save port */
static const u8 *port_name(s32 port)
{
    return ARRAY_AT(ui_word_table, port);
}

void pp_ghost_save_draw(void)
{
    u8 time_text[16];
    u8 message[NAME_LEN];
    const u8 *text;
    const PakEntry *saved = ghost.compressed->entry;
    s32 y;
    s32 i;

    memset(time_text, 0, sizeof time_text);
    memset(message, 0, sizeof message);
    font_locked(0xD);
    pp_text_color_set(1);
    text = lang_string(0x36C);
    text_centred(0xA0, 0xA, text);
    font_locked(0xB);
    text = lang_string(0x370);
    text_centred(0xA0, 0x37, text);
    font_locked(0xA);
    y = line_h() + 0x37;
    text = saved->name;
    text_centred(0xA0, y, text);
    y += line_h();
    font_locked(2);
    ghost_time(time_text, fmt_ghost_saved_time, saved->score);
    text_centred(0xA0, y, time_text);
    if (ghost_save.notice_name_open == 1) {
        RdlArg args[] = { RDL_S(port_entry(ghost.save_port)->name), RDL_END };

        font_locked(0xA);
        pp_text_sprintf(message, lang_string(0x37C), args);
        ghost_box(6, message);
    } else if (ghost_save.confirm_open == 1) {
        s32 row;

        font_locked(0xA);
        ghost_box(4, lang_string(0x374));
        y = 2 * line_h() + 0x6E;
        pp_text_color_set(ghost_save.confirm_yes != 0 ? 0x16 : 1);
        text = lang_label(0x30, 0);
        row = (s16)y;
        text_centred(0x91, row, text);
        pp_text_color_set(ghost_save.confirm_yes != 0 ? 1 : 0x16);
        text = lang_label(0x30, 1);
        text_centred(0xAF, row, text);
    } else if (ghost_save.notice_port_open == 1) {
        RdlArg args[] = { RDL_S(port_name(ghost.save_port)), RDL_END };

        font_locked(0xA);
        pp_text_sprintf(message, lang_string(0x378), args);
        ghost_box(6, message);
    } else {
        font_locked(0xA);
        y = 0x6E;
        for (i = 0; i != 4; i++) {
            pp_text_color_set(i == ghost_save_row ? 0x16 : 1);
            time_text[0] = 0;
            if (i == 1) {
                s32 state = ARRAY_AT(ghost_port_status, ghost.save_port);

                switch (state) {
                case -5: text = lang_string(0x280); break;
                case -4: text = lang_string(0x294); break;
                case -3: text = lang_string(0x2A4); break;
                case -2: text = lang_string(0x298); break;
                case -1: text = lang_string(0x2A0); break;
                case 0: text = lang_label(0x5C, (u32)i); break;
                case 1: case 2: {
                    const PakEntry *entry = port_entry(ghost.save_port);

                    text = entry->name;
                    ghost_time(time_text, fmt_ghost_entry_time, entry->score);
                    state = ARRAY_AT(ghost_port_status, ghost.save_port);
                    break;
                }
                default: break;
                }
                if (state == 2)
                    pp_text_color_set(5);
            } else {
                text = lang_label(0x5C, (u32)i);
            }
            if (i == 2) {
                s32 state = ARRAY_AT(ghost_port_status, ghost.save_port);

                if (state != 0 && state != 1)
                    pp_text_color_set(4);
            }
            if (i == 1) {
                text_centred(0xA0, y, text);
                y += line_h();
                if (time_text[0] != 0) {
                    font_locked(2);
                    text_centred(0xA0, y, time_text);
                    font_locked(0xA);
                }
            } else {
                s32 row = (s16)y;

                pp_text_draw(0x5F, (s16)row, text);
                if (i == 0) {
                    const u8 *port = port_name(ghost.save_port);
                    u32 w = (u32)pp_text_width(port, -1);

                    pp_text_draw((s16)(0xE1u - w), (s16)row, port_name(ghost.save_port));
                }
            }
            pp_text_color_set(1);
            y += line_h();
        }
    }
}
