/*
 * fe10_ptcird — draw callbacks of the CIRCUIT select screen.
 *
 * fe_cir_draw is the blit draw callback: it draws nothing unless the models are built, then draws the circuit list with the text primitives, and
 * below it the name entry, the YES / NO question or one of the message boxes (circuit complete, points needed, circuit kind info); fe_cir_standings draws the
 * circuit standings.
 *
 * ROM: 0x803A5948 (4320 bytes)  fe_cir_draw
 * ROM: 0x803A5658 (736 bytes)  fe_cir_standings
 *
 * Native: the screen's state is the globals of the model (cir_built, dlg, dlg2, kind0, kind1, spin, row, yesno, codebuf, codecur, cir_circuit), the
 * circuit list rows are fe_ovl_cir_models[0..3] (rows 4 to 6 hold the screen anchors of the texts), the progress record prog is the circuit record of the current
 * profile (its circuit and race members), the standings records are gShadowTextureId[0..5]; the strings are the language resource's (lang_table_string), the format
 * strings are literals and the message buffers are locals. The text and box callees are called directly on typed pointers.
 */
#include "native/array_bounds.h"
#include "race/race_seats.h"
#include "native/host.h"
#include "native/lang_table.h"

void pp_text_draw(s16 x, s16 y, const u8 *object);
s16 text_center_x(const u8 *str, s16 x);
s32 pp_text_width(const u8 *str, s16 maxlen);
s16 pp_text_line_height(void);
u8 pp_text_glyph_height(void);
s32 pp_font_size_set(s32 sel);
void pp_text_color_set(s32 mode);
void pp_text_mode_set(u32 first, u32 second);
void pp_text_depth_set(f32 value);
void pp_text_shadow_set(u32 first, u32 second);
void pp_text_draw_wrapped(s16 x, s16 y, s16 width, s16 height, s16 page, s16 skip_lines, u8 *str);
void text_draw_fitted(s16 x, s16 y, s16 max_width, const u8 *src);
u8 *pp_text_strcpy(u8 *destination, const u8 *source);
u8 *pp_text_strcat(u8 *destination, const u8 *source);
void screen_fade_set(f32 amount);
void title_pos_calc(s32 idx, const f32 *node, const f32 *gfx, f32 *cam, s16 *xy);
/* the ui_box_move of game/frontend: a box is five blits */
void pp_ui_box_move_record(const UiBox *box, s32 x1, s32 y1, s32 x2, s32 y2);   /* ui_box_move.c */
/* the message lines of the circuit screen (fe10_ptcir.c): the buffer is filled with one text line for player p */
void fe_cir_points_text(u8 *buf, s32 p);
void fe_cir_standing_text(u8 *buf, s32 p);
void fe_cir_races_left_text(u8 *buf);
void fe_cir_race_number_text(u8 *buf);
void fe_cir_standings(void);

#define ROW_ANCHOR_RACE 4                 /* fe_ovl_cir_models rows whose position is the screen anchor of a text */
#define ROW_ANCHOR_KIND 5
#define ROW_ANCHOR_TITLE 6
#define CIRCUIT_ROWS 4
#define STANDINGS_ROWS 6
#define MSG_BUF 160
#define SCREEN_CENTRE 0xA0                /* the x the message lines are centred on */
#define HIDE_LOW 0.6981317f               /* a circuit row whose highlight angle is between these is not drawn */
#define HIDE_HIGH 2.4434609f
#define SELECT_ANGLE 1.5707964f           /* the highlight angle at which the row text turns to the selected colour */

static const u8 DEL_LABEL[] = "DEL";

static void font(s32 f) { pp_font_size_set(f); }
static void colour(s32 c) { pp_text_color_set(c); }
static void text_at(s32 x, s32 y, const u8 *s) { pp_text_draw((s16)x, (s16)y, s); }
static s32 centre_x(const u8 *s, s32 x) { return text_center_x(s, (s16)x); }
static u32 width(const u8 *s) { return (u32)pp_text_width(s, -1); }
static s32 line_h(void) { return pp_text_line_height(); }
static void mode(u32 a, u32 b) { pp_text_mode_set(a, b); }

/* the language resource's string number off / 4 */
static const u8 *txt(u32 off) { return lang_table_string(lang_text.strs, off); }
/* the string k of the list the header names at +off */
static const u8 *str_tab(u32 off, u32 k)
{
    return lang_table_string(lang_text.strings, 4u * bytes_be16(lang_text.header, off) + 4u * k);
}

/* the message box width: the larger of the running width w and the line's width, calling the width function a second time when the line is not narrower
 * (compared unsigned, kept as s16) */
static s32 max_w(s32 w, const u8 *s)
{
    if (width(s) < (u32)w)
        return (s16)w;
    return (s16)width(s);
}

/* the screen position (x, y) of a row's anchor point, projected through the first camera */
static void project(const f32 *anchor, s16 xy[2])
{
    title_pos_calc(0, anchor, views[0].orientation, NULL, xy);
}

/* x = trunc ((f32) px - 35.0f * the list scale) */
static s32 list_x(const s16 xy[2])
{
    f32 offset = 35.0f * cir_scale;
    f32 x = (f32)xy[0] - offset;

    return pp_f2i_s32(x);
}

/* one centred message line at y, then y += line height */
static s32 msg_line(const u8 *buf, s32 y)
{
    text_at(centre_x(buf, SCREEN_CENTRE), y, buf);
    return y + line_h();
}

static void box_at(s32 x0, s32 y0, s32 x1, s32 y1)
{
    pp_ui_box_move_record(cir_box, x0, y0, x1, y1);
}

/* the message box sized by w (s16), rows y0 .. y + 4 */
static void msg_box(s32 w, s32 y0, s32 y)
{
    s32 h = w / 2;

    box_at(0x9C - h, y0, h + 0xA4, y + 4);
}

/* the name of a circuit in the language resource, by the circuit number of the progress record */
static const u8 *circuit_name(const s8 *progress)
{
    return str_tab(0x58, (u32)(s32)progress[8]);
}

s32 fe_cir_draw(Blit *blit)
{
    const s8 *progress = (const s8 *)circuit_progress;
    u8 buf[MSG_BUF];
    s16 xy[2];
    const u8 *title;
    s32 x, y, cx;

    (void)blit;
    if (cir_built != 1)
        return 1;
    pp_text_depth_set(0.0f);
    mode(0, 1);
    project(cir_models[ROW_ANCHOR_TITLE].pos, xy);
    x = xy[0];
    y = xy[1];
    font(0xD);
    colour(1);
    title = txt(0xA8);
    cx = centre_x(title, x);
    text_at(cx, y, title);
    buf[1] = 0;
    if (cir_code_dialog != 0) {
        /* name entry */
        s32 col_x, line_y, draw_y, i;

        mode(0, 3);
        font(0xB);
        col_x = 0x73;
        colour(1);
        text_at(centre_x(txt(0xB0), 0xA0), 0x3B, txt(0xB0));
        line_y = 0x4B;
        if ((s8)cir_code_wrong != 0 || (s8)cir_code_invalid != 0) {
            colour(5);
            text_at(centre_x(txt(0x218), 0xA0), line_y, txt(0x218));
        }
        line_y += 0x10;
        colour(0xC);
        buf[1] = 0;
        i = 0;
        do {
            buf[0] = ARRAY_AT(cir_code_buffer, i);
            draw_y = (s16)line_y;
            text_at(centre_x(buf, col_x + 4), draw_y, buf);
            i++;
            if (i % 10 == 0) {
                col_x = 0x73;
                line_y += 9;
            } else {
                col_x += 9;
            }
        } while (i < 0x14);
        colour(1);
        col_x = 0x5E;
        line_y = 0x7E;
        draw_y = 0x7E;
        i = 0;
        do {
            buf[0] = code_symbols.chars[i];
            colour(i == cir_code_cursor ? 0x16 : 1);
            text_at(centre_x(buf, col_x + 5), draw_y, buf);
            i++;
            col_x += 0xB;
            if (i % 12 == 0) {
                line_y += 0xB;
                draw_y = (s16)line_y;
                col_x = 0x5E;
            }
        } while (i != 0x20);
        col_x += 0xC;
        colour(cir_code_cursor == -2 ? 0x16 : 1);
        text_at(centre_x(DEL_LABEL, col_x + 5), draw_y, DEL_LABEL);
        if (cir_box != NULL)
            box_at(0x50, 0x37, 0xF0, 0xA5);
    } else if (cir_confirm_dialog != 0) {
        /* YES / NO */
        s32 h, line_y, draw_y;

        mode(1, 3);
        font(0xB);
        colour(1);
        pp_text_draw_wrapped(0xA0, 0x3B, 0x8C, 0x4E, -1, 0, (u8 *)txt(0x180));
        h = line_h();
        line_y = h * 5 + 0x3B;
        colour((s8)cir_confirm_yes != 0 ? 0x16 : 1);
        draw_y = (s16)line_y;
        text_at(0x91, draw_y, str_tab(0x30, 0));
        colour((s8)cir_confirm_yes != 0 ? 1 : 0x16);
        text_at(0xAF, draw_y, str_tab(0x30, 1));
        mode(0, 3);
        if (cir_box != NULL)
            box_at(0x3C, 0x37, 0x104, 0x82);
    } else {
        /* the circuit list */
        s32 k;

        font(0xB);
        for (k = 0; k != CIRCUIT_ROWS; k++) {
            const CirModel *rec = &cir_models[k];
            u32 alpha;
            s32 lx, ly;
            f32 hl = rec->tilt;

            if (HIDE_LOW < hl && hl < HIDE_HIGH)
                continue;
            alpha = rec->alpha;
            if (alpha == 0)
                continue;
            screen_fade_set((f32)(s32)alpha);
            project(cir_models[k].pos, xy);
            lx = list_x(xy);
            ly = xy[1];
            if (rec->tilt < SELECT_ANGLE) {
                pp_text_shadow_set(text_defaults.menu_shadow_a, text_defaults.menu_shadow_b);
                colour(1);
            } else {
                pp_text_shadow_set(text_defaults.menu_shadow_a, text_defaults.menu_shadow_b);
                colour(0x16);
            }
            text_at(lx, ly, str_tab(0x56, (u32)k));
            if (k == 1) {
                const u8 *s;
                s32 race;

                project(cir_models[ROW_ANCHOR_RACE].pos, xy);
                lx = list_x(xy);
                race = cir_race_pick;
                ly = xy[1];
                if (progress[9] == race) {
                    s = txt(0x2C0);
                } else {
                    lib_sprintf((char *)buf, "%s%d", (const char *)txt(0x148), (int)(race + 1));
                    s = buf;
                }
                text_at(lx, ly, s);
            }
            if (k == 2) {
                project(cir_models[ROW_ANCHOR_KIND].pos, xy);
                ly = xy[1];
                lx = list_x(xy);
                text_at(lx, ly, str_tab(0x58, cir_circuit));
            }
        }
        screen_fade_set(-1.0f);
        if (cir_spin != 0) {
            /* circuit complete */
            s32 w, msg_y;

            mode(0, 3);
            font(0xB);
            colour(1);
            lib_sprintf((char *)buf, "%s %s", (const char *)circuit_name(progress), (const char *)txt(0x130));
            w = width(buf) < 0x14 ? 0x14 : (s16)width(buf);
            text_at(centre_x(buf, SCREEN_CENTRE), 0x99, buf);
            msg_y = line_h() + 0x99;
            msg_y += line_h();
            pp_text_strcpy(buf, txt(0x138));
            pp_text_strcat(buf, lang_table_string(lang_text.strings, 4u * (u32)gShadowTextureId[0].place + 4u * bytes_be16(lang_text.header, 0x6C)));
            pp_text_strcat(buf, (const u8 *)" ");
            pp_text_strcat(buf, txt(0x204));
            w = max_w(w, buf);
            msg_y = msg_line(buf, msg_y);
            w = (s16)w;
            fe_cir_points_text(buf, 0);
            w = max_w(w, buf);
            msg_y = msg_line(buf, msg_y);
            msg_box(w, 0x95, msg_y);
        } else if (cir_row == 2) {
            /* points needed */
            s32 w, h, msg_y, tracks;
            u32 kind, per_track;

            mode(0, 3);
            font(0xB);
            colour(1);
            lib_sprintf((char *)buf, "%s %s", (const char *)str_tab(0x58, cir_circuit), (const char *)txt(0xA8));
            w = width(buf) < 0x14 ? 0x14 : (s16)width(buf);
            text_at(centre_x(buf, SCREEN_CENTRE), 0x81, buf);
            h = line_h();
            kind = cir_circuit;
            tracks = ARRAY_AT(circuit_mode, kind).track_count;
            msg_y = h + 0x81;
            if (expansion_pak == 0 && !(tracks < 5))
                tracks = 5;
            per_track = kind == 3 ? 4 : 2;
            lib_sprintf((char *)buf, "%d %s", (int)(per_track * (u32)tracks), (const char *)txt(0x11C));
            w = max_w(w, buf);
            msg_y = msg_line(buf, msg_y);
            msg_box(w, 0x7D, msg_y);
        } else if (cir_started == 0) {
            box_at(-0x14, 0x64, -0xA, 0x78);
        } else {
            /* circuit kind info */
            mode(0, 3);
            font(0xB);
            colour(1);
            if (cir_row == 1) {
                mode(0, 3);
                fe_cir_standings();
                if (cir_box != NULL)
                    box_at(0xC, 0x7D, 0x134, 0xCD);
            } else {
                s32 w, msg_y;

                if (cir_continue_offered != 0) {
                    lib_sprintf((char *)buf, "%s %s", (const char *)circuit_name(progress), (const char *)txt(0x10C));
                    w = width(buf) < 0x14 ? 0x14 : (s16)width(buf);
                    text_at(centre_x(buf, SCREEN_CENTRE), 0x81, buf);
                    msg_y = line_h() + 0x81;
                    w = (s16)w;
                    fe_cir_race_number_text(buf);
                    w = max_w(w, buf);
                    msg_y = msg_line(buf, msg_y);
                    w = (s16)w;
                    fe_cir_races_left_text(buf);
                    w = max_w(w, buf);
                    msg_y = msg_line(buf, msg_y);
                } else {
                    lib_sprintf((char *)buf, "%s %s", (const char *)circuit_name(progress), (const char *)txt(0x130));
                    w = width(buf) < 0x14 ? 0x14 : (s16)width(buf);
                    text_at(centre_x(buf, SCREEN_CENTRE), 0x81, buf);
                    msg_y = line_h() + 0x81;
                }
                msg_y += line_h();
                fe_cir_standing_text(buf, 0);
                w = max_w(w, buf);
                msg_y = msg_line(buf, msg_y);
                w = (s16)w;
                fe_cir_points_text(buf, 0);
                w = max_w(w, buf);
                msg_y = msg_line(buf, msg_y);
                msg_box(w, 0x7D, msg_y);
            }
        }
    }
    mode(0, 3);
    pp_text_depth_set(-1.0f);
    return 1;
}

/*
 * fe_cir_standings: the circuit standings (fe_cir_draw while row == 1). Font 10, colour 1, the glyph height; then the six circuit records gShadowTextureId[k]:
 * place p = the record's place when the progress record's race equals the race of the screen, else the per-race place of that race (p >= 6: the "no result"
 * text centred at y 0xA5 in font 10 / colour 1, and the function ends). Column x0 = p < 3 ? 0x10 : 0xA0, row y = (p % 3) 24 + 0x81; colour 0x11 for a human
 * player (k < num_humans) else 1, font 5, "p + 1" at (centred on x0 + 6, y + 1); font 11, the name (the profile's name for a human, else the driver's name from
 * the table of names) clipped to 0x78 at (x0 + 15, y + 2); the points (the record's total, or the points of that race) with the points text at (x0 + 15, y + 11).
 */
void fe_cir_standings(void)
{
    const s8 *progress = (const s8 *)circuit_progress;
    u8 name[32];
    u8 number[64];
    s32 k;

    font(0xA);
    colour(1);
    pp_text_glyph_height();
    for (k = 0; k < STANDINGS_ROWS; k++) {
        const gShadowTextureId_t *rec = &ARRAY_AT(gShadowTextureId, k);
        s32 race = cir_race_pick;
        s32 p, x0, x, y, x1;
        u32 pts;

        if (progress[9] == race) {
            p = rec->place;
        } else {
            p = ARRAY_AT(rec->races, race);
            if (!(p < 6)) {
                font(0xA);
                colour(1);
                x = centre_x(txt(0x144), 0xA0);
                text_at(x, 0xA5, txt(0x144));
                return;
            }
        }
        x0 = p < 3 ? 0x10 : 0xA0;
        colour(k < num_humans ? 0x11 : 1);
        font(5);
        lib_sprintf((char *)number, "%d", (int)(p + 1));
        x = centre_x(number, x0 + 6);
        y = p % 3 * 24 + 0x81;
        text_at(x, y + 1, number);
        font(0xB);
        if (k < num_humans)
            pp_text_strcpy(name, race_seat_name(k));
        else
            pp_text_strcpy(name, ARRAY_AT(random_names, rec->id_vj_id).name);
        x1 = (s16)(x0 + 0xF);
        text_draw_fitted((s16)x1, (s16)(y + 2), 0x78, name);
        race = cir_race_pick;
        pts = progress[9] == race ? rec->h2 : ARRAY_AT(rec->points, race);
        lib_sprintf((char *)number, "%d ", (int)pts);
        pp_text_strcat(number, txt(0x208));
        text_at(x1, y + 0xB, number);
    }
}
