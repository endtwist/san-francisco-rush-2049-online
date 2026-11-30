/*
 * fe10_ptpg — page drawers of the RECORDS and TOTALS screen.
 *
 * fe_records_page is the page draw callback; it dispatches to the page drawers: fe_records_list, fe_records_time, fe_records_laps, fe_records_counts, fe_records_stats, fe_records_totals and the
 * numbered pages fe_records_p7 to fe_records_p12. The pages draw their rows through the language tables (lang_text) and framed text (a box group moved with ui_box_move).
 *
 * ROM: 0x803AD57C (2092 bytes)  fe_records_page
 * ROM: 0x803AA3D8 (2868 bytes)  fe_records_list
 * ROM: 0x803AC330 (540 bytes)  fe_records_time
 * ROM: 0x803ACF5C (376 bytes)  fe_records_laps
 * ROM: 0x803ACD5C (512 bytes)  fe_records_counts
 * ROM: 0x803ACA94 (712 bytes)  fe_records_stats
 * ROM: 0x803AD0D4 (1184 bytes)  fe_records_totals
 * ROM: 0x803AC7F4 (664 bytes)  fe_records_p7
 * ROM: 0x803AC54C (680 bytes)  fe_records_p8
 * ROM: 0x803AB5FC (588 bytes)  fe_records_p11
 * ROM: 0x803ABEC8 (1128 bytes)  fe_records_p9
 * ROM: 0x803AB848 (1664 bytes)  fe_records_p10
 * ROM: 0x803AAF0C (1776 bytes)  fe_records_p12
 *
 * Native: the pages show the record set of the selected note (the global `note`, the profile slot of the pak file; no note: the session's own records) in three shapes: the track
 * records (twelve, 96 bytes: RankWeights in the session, the bytes of the note image ProfileBlock.prog_a in a note), the stunt records (StuntStat, prog_b), the battle records (BattleStat,
 * prog_c), the obstacle record (ObstacleStat, prog_d) and the circuit records (CircuitStat, prog_e); a note's records are read from its big-endian image (native/profile_blk.h) into
 * the same structs. The rows of the screen overlay are records_rows[] (kind, phase, projected position, fade byte); the list rows are the profile slots of the pak (ProfileSlot, a tree
 * through link / left). The unlock pages recompute the unlock tables for the note (pp_unl_recompute with the note as player 0's profile). The ROM strings the overlay formats with are
 * written out as constants. The selected track is `track`, the page of a kind fe_ovl_pak_screen[kind].port_status.
 */
#include "fe10_pt_text.h"
#include "native/profile_view.h"

void pp_ui_box_move_record(const UiBox *box, s32 x1, s32 y1, s32 x2, s32 y2);   /* frontend/ui_box_move.c */
void pp_fe_records_p7(void);
void pp_fe_records_p8(void);
void pp_fe_records_p9(void);
void pp_fe_records_p10(void);
void pp_fe_records_p11(void);
void pp_fe_records_p12(void);
u8 *pp_text_strcpy(u8 *destination, const u8 *source);
void title_pos_calc(s32 idx, const f32 *node, const f32 *gfx, f32 *cam, s16 *xy);
void screen_dim_curve_set(f32 value);
void screen_fade_set(f32 amount);
s16 text_wrap_line_count(s16 width, const u8 *string);
void pp_unl_recompute(const ProfileOwner *const owners[4]);
/* records_online.c (NEW): the online boards on the record pages while a host is installed */
int records_online_active(void);
const u8 *records_online_board_label(void);
void records_online_page_draw(void);
void records_online_hint_draw(void);

/* readable names of overlay words the model still carries under their address names */
#define records_page records_page         /* 0: the list of notes, 1: the record pages */
#define frame_group records_box         /* handle of the box group that frames the page text */
#define circuit_page records_arena        /* the selected circuit record */
#define depth_scale_divisor records_view_depth /* the divisor of the slide shift (the depth range of the screen) */

/* the formats the record pages print with (strings of the overlay's data, written out) */
static const u8 FMT_NUMBER[] = "%d";
static const u8 FMT_TWO_STRINGS[] = "%s %s";
static const u8 FMT_LABEL[] = "%s:";
static const u8 FMT_TENTHS[] = "%01d.%01d";
static const u8 FMT_OF_EIGHT[] = "%d/8";
static const u8 FMT_FRACTION[] = "%d/%d";
static const u8 FMT_TIME[] = "%.2d:%.2d.%.3d";
static const u8 TEXT_NO_TIME[] = "--:--.---";

#define ROW_TIME_SMALL 2                 /* font of a formatted time */
#define NAME_ROWS 11

static s32 line_h(void) { return pp_text_line_height(); }
static void draw(s32 x, s32 y, const u8 *s) { pp_text_draw((s16)x, (s16)y, s); }
static void colour(s32 c) { pp_text_color_set(c); }
static void font(s32 sel) { pp_font_size_set(sel); }
static void mode(u32 a, u32 b) { pp_text_mode_set(a, b); }
static const u8 *label(u32 off, u32 k) { return lang_label(off, k); }

/* the shadow pair of the menus (two words by value) */
static void shadow(void)
{
    pp_text_shadow_set(text_defaults.menu_shadow_a, text_defaults.menu_shadow_b);
}

/* title_pos_calc (0, node, the screen's matrix, 0, out): the position of a node projected on the screen */
static void proj(const f32 *node, s16 out[2])
{
    title_pos_calc(0, node, ARRAY_AT(views, 0).orientation, NULL, out);
}

/* IDO u32 -> f32: cvt.s.w, + 2^32 when negative */
static f32 u2f(u32 v)
{
    f32 f = (f32)(s32)v;

    if ((s32)v < 0)
        f = f + 4294967296.0f;
    return f;
}

static void frame_box(s32 x1, s32 y1, s32 x2, u32 y2)
{
    pp_ui_box_move_record(frame_group, x1, y1, x2, (s32)y2);
}

/* the projected x shifted left by c * scale * 300 / divisor (the ROM's single-precision order) */
static s32 pg_scale(f32 c, s32 x)
{
    f32 m = c * records_scale;

    m = m * 300.0f;
    m = m / depth_scale_divisor;
    return pp_f2i_s32((f32)x - m);
}

/* ---- the record sources ---------------------------------------------------------------------------------- */

/* the profile slot of the selected note */
static const ProfileSlot *note_slot(void) { return ((const ProfileRef *)note)->slot; }

/* [off, off + len) of the selected note's image */
static const u8 *pak_range(u32 off, u32 len) { return pb_at(pb_data(note_slot()), off, len); }

/* the track record of the selected track: forward track t / 2, its mirror t / 2 + 6; coins is 0 outside a note (the session keeps none) */
static void track_record(RankWeights *w, u16 *coins)
{
    s32 v = track;
    s32 t = v / 2;
    s32 i;

    if (v & 1)
        t += 6;
    if (note == NULL) {
        *w = ARRAY_AT(rank_weights, t);
        *coins = 0;
        return;
    } else {
        const u8 *b = pak_range(0x8Cu + (u32)t * 0x60u, 0x60);

        w->checksum = pb_get32(b);
        for (i = 0; i < 15; i++)
            w->weight[i] = pb_getf(b + 4 + 4 * i);
        w->sum = pb_getf(b + 0x40);
        w->flagged = pb_get16(b + 0x44);
        w->count = pb_get16(b + 0x46);
        w->first_count = pb_get16(b + 0x48);
        w->second_count = pb_get16(b + 0x4A);
        w->third_count = pb_get16(b + 0x4C);
        w->samples = pb_get16(b + 0x4E);
        w->flag_count = pb_get16(b + 0x50);
        w->flag_all_samples_count = pb_get16(b + 0x52);
        w->updates = pb_get16(b + 0x54);
        w->distance = pb_get32(b + 0x58);
        *coins = pb_get16(b + 0x5C);
    }
}

/* the stunt record of the selected track (tracks 20 .. 23) */
static void stunt_record(StuntStat *s)
{
    s32 v = track;
    s32 i;

    if (note == NULL) {
        *s = ARRAY_AT(stunt_stats, v - 20);
    } else {
        const u8 *b = pak_range((u32)v * 64u + 0xCu, 64);

        s->checksum = pb_get32(b);
        s->maximum = pb_get32(b + 4);
        s->rate = pb_get32(b + 8);
        s->total = pb_get32(b + 0xC);
        s->frames = pb_get16(b + 0x10);
        s->extra = pb_get16(b + 0x12);
        for (i = 0; i < 10; i++)
            s->counters[i] = pb_get32(b + 0x14 + 4 * i);
    }
}

/* ---- ROM: 0x803AC330 ---------------------------------------------------------------------------------------- */
/* fe_records_time: the time f as minutes:seconds.hundredths into buf, or the "no time" text for 0 */
void pp_fe_records_time(u8 *buf, f32 f)
{
    u32 minutes;
    u32 seconds;
    u32 millis;
    RdlArg args[4];

    if (f == 0.0f) {
        pp_text_strcpy(buf, TEXT_NO_TIME);
        return;
    }
    records_last_time = f;
    minutes = float_to_u32(f / 60.0f) % 100u;
    seconds = float_to_u32(f) % 60u;
    millis = float_to_u32(f * 1000.0f) % 1000u;
    args[0].k = 'i';
    args[0].v.i = (s32)minutes;
    args[1].k = 'i';
    args[1].v.i = (s32)seconds;
    args[2].k = 'i';
    args[2].v.i = (s32)millis;
    args[3].k = 0;
    args[3].v.i = 0;
    pp_text_sprintf(buf, FMT_TIME, args);
}

/* ---- ROM: 0x803ACF5C ---------------------------------------------------------------------------------------- */
/* fe_records_laps: the five best times of one lap group (0 .. 2) of the selected track */
void pp_fe_records_laps(u32 group)
{
    u8 text[48];
    RankWeights record;
    u16 coins;
    s32 y;
    u32 j;

    memset(text, 0, sizeof text);
    mode(1, 3);
    track_record(&record, &coins);
    font(0xB);
    colour(1);
    draw(0xA0, 0x5A, label(0x36, group));
    y = line_h() + 0x5A;
    font(2);
    for (j = 0; j != 5; j++) {
        pp_fe_records_time(text, record.weight[5 * group + j]);
        draw(0xA0, y, text);
        y += line_h();
    }
    frame_box(0x64, 0x56, 0xDC, (u32)line_h() * 6u + 0x5Eu);
}

/* ---- ROM: 0x803ACD5C ---------------------------------------------------------------------------------------- */
/* fe_records_counts: the battle record of the selected track (races, wins, others) */
void pp_fe_records_counts(void)
{
    u8 text[48];
    BattleStat record;
    s32 v = track;
    s32 x = 0;
    s32 y = 0;
    u32 row;

    memset(text, 0, sizeof text);
    if (note != NULL) {
        const u8 *b = pak_range((u32)v * 12u + 0x57Cu, 12);

        record.checksum = pb_get32(b);
        record.count = pb_get16(b + 4);
        record.wins = pb_get16(b + 6);
        record.others = pb_get16(b + 8);
        record.absolute = pb_get16(b + 0xA);
    } else {
        record = ARRAY_AT(battle_stats, v - 12);
    }
    font(0xB);
    colour(1);
    for (row = 0; row != 3; row++) {
        const u8 *name;
        s32 xr;
        s32 lx;
        s32 ys;
        RdlArg args[2];

        if (row == 0) {
            x = 0xBE;
            y = 0x5A;
        }
        name = label(0x3A, row);
        xr = (s16)(x + 4);
        lx = text_right_align_x(name, (s16)(x - 4));
        ys = (s16)y;
        draw(lx, ys, name);
        args[0].k = 'i';
        args[0].v.i = row == 0 ? record.count : row == 1 ? record.wins : record.others;
        args[1].k = 0;
        args[1].v.i = 0;
        pp_text_sprintf(text, FMT_NUMBER, args);
        draw(xr, ys, text);
        y += line_h();
    }
    frame_box(0x50, 0x56, 0xF0, (u32)y + 4u);
}

/* ---- ROM: 0x803ACA94 ---------------------------------------------------------------------------------------- */
/* fe_records_stats: the stunt record of the selected track, one row per figure (the coin rows only with a note) */
void pp_fe_records_stats(void)
{
    u8 text[48];
    StuntStat record;
    u16 coins = 0;
    s32 x = 0;
    s32 y = 0;
    u32 rows = 0;
    u32 row;

    memset(text, 0, sizeof text);
    stunt_record(&record);
    if (note != NULL)
        coins = pb_get16(pak_range((u32)track * 64u + 0xCu + 0x3Cu, 2));
    font(0xB);
    colour(1);
    for (row = 0; row != 8; row++) {
        const u8 *name;
        s32 xr;
        s32 lx;
        s32 ys;
        RdlArg args[2];

        if (row == 0) {
            x = 0xBE;
            y = 0x5A;
        } else if (row == 4 || row == 5) {
            continue;
        } else if ((row == 6 || row == 7) && note == NULL) {
            continue;
        }
        name = label(0x3C, row);
        xr = (s16)(x + 4);
        lx = text_right_align_x(name, (s16)(x - 4));
        ys = (s16)y;
        draw(lx, ys, name);
        args[1].k = 0;
        args[1].v.i = 0;
        args[0].k = 'i';
        switch (row) {
        case 0: args[0].v.i = (s32)record.maximum; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 1: args[0].v.i = (s32)record.rate; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 2: args[0].v.i = (s32)record.total; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 3: args[0].v.i = (s32)record.frames; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 6: args[0].v.i = pp_unl_bitcount(coins & 0xFFu, 0x10); pp_text_sprintf(text, FMT_OF_EIGHT, args); break;
        default: args[0].v.i = pp_unl_bitcount(coins & 0xFF00u, 0x10); pp_text_sprintf(text, FMT_OF_EIGHT, args); break;
        }
        draw(xr, ys, text);
        y += line_h();
        rows++;
    }
    frame_box(0x50, 0x56, 0xF0, (u32)line_h() * rows + 0x5Eu);
}

/* ---- ROM: 0x803AD0D4 ---------------------------------------------------------------------------------------- */
/* fe_records_totals: the totals of the selected track record (races, kinds of place, flags, distance, coins) */
void pp_fe_records_totals(void)
{
    u8 text[64];
    RankWeights record;
    u16 coins;
    u32 speed;
    s32 x = 0;
    s32 y = 0;
    u32 row;

    memset(text, 0, sizeof text);
    mode(0, 3);
    track_record(&record, &coins);
    speed = record.distance;
    if (options.metric != 0)
        speed = speed * 10u / 6u;
    font(0xB);
    frame_box(0xC, 0x56, 0x134, (u32)line_h() * 8u + 0x5Eu);
    colour(1);
    for (row = 0; row != 0xE; row++) {
        const u8 *name;
        s32 xr;
        s32 lx;
        s32 ys;
        RdlArg args[3];
        u32 table;

        if (row == 0) {
            x = 0x64;
            y = 0x5A;
        } else if (row == 3) {
            x = 0x6E;
            y += line_h();
        } else if (row == 7) {
            x = 0x10E;
            y = line_h() * 4 + 0x5A;
        } else if (row == 10) {
            x = 0x104;
            y = 0x5A;
            continue;
        } else if ((row == 12 || row == 13) && note == NULL) {
            continue;
        }
        table = 0x38;
        xr = (s16)(x + 4);
        name = label(table, row);
        if (row == 11 && options.metric != 0)
            name = label(table, 14);
        lx = text_right_align_x(name, (s16)(x - 4));
        ys = (s16)y;
        draw(lx, ys, name);
        args[0].k = 'i';
        args[1].k = 0;
        args[1].v.i = 0;
        args[2].k = 0;
        args[2].v.i = 0;
        switch (row) {
        case 0: pp_fe_records_time(text, record.sum); break;
        case 1: args[0].v.i = record.flagged; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 2: {
            u32 n = record.flagged;
            f32 average = 0.0f;

            if ((s32)n > 0)
                average = record.sum / u2f(n);
            pp_fe_records_time(text, average);
            break;
        }
        case 3: args[0].v.i = record.count; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 4: args[0].v.i = record.first_count; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 5: args[0].v.i = record.second_count; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 6: args[0].v.i = record.third_count; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 7: args[0].v.i = record.samples; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 8: args[0].v.i = record.flag_count; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 9: args[0].v.i = record.flag_all_samples_count; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 10: args[0].v.i = record.updates; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 11:
            args[0].v.i = (s32)(speed / 10u);
            args[1].k = 'i';
            args[1].v.i = (s32)(speed % 10u);
            pp_text_sprintf(text, FMT_TENTHS, args);
            break;
        case 12: args[0].v.i = pp_unl_bitcount(coins & 0xFFu, 0x10); pp_text_sprintf(text, FMT_OF_EIGHT, args); break;
        default: args[0].v.i = pp_unl_bitcount(coins & 0xFF00u, 0x10); pp_text_sprintf(text, FMT_OF_EIGHT, args); break;
        }
        if (row == 0 || row == 2)
            font(ROW_TIME_SMALL);
        draw(xr, ys, text);
        if (row == 0 || row == 2)
            font(0xB);
        y += line_h();
    }
}

/* ---- ROM: 0x803AA3D8 ---------------------------------------------------------------------------------------- */
/* the two dialog boxes of fe_records_list (dlg_a / dlg_c == 1): text formatted with the selected note's name (records_dialog_text, which
 * fe_rec_records_input fills: the address the original passes) when a note is present, or fixed text; `extra` rows more for the first box */
static void list_box(s32 x, s32 *py, u32 fmt, u32 alt, s32 extra, int second)
{
    u8 text[96];
    const u8 *message;
    s32 lines;
    s32 half;
    u32 below;
    u32 height;

    memset(text, 0, sizeof text);
    pp_text_depth_set(0.0f);
    *py += line_h();
    if (note != NULL) {
        RdlArg args[] = { RDL_S(records_dialog_text), RDL_END };

        pp_text_sprintf(text, lang_string(fmt), args);
        message = text;
    } else {
        message = lang_string(alt);
    }
    lines = (s16)text_wrap_line_count(records_dialog_width, message);
    height = (u32)line_h() * (u32)(lines + extra);
    half = records_dialog_width / 2;
    below = height + (u32)*py + 4;
    frame_box((x - half) - 4, *py - 4, (half + x) + 4, below);
    colour(1);
    mode(1, 3);
    pp_text_draw_wrapped((s16)x, (s16)*py, records_dialog_width, records_dialog_height, -1, 0, (u8 *)message);
    mode(0, 3);
    if (!second) {
        /* the first box: YES / NO under it */
        const u8 *answer;
        s32 ys;
        s32 lx;

        lines = (s16)text_wrap_line_count(records_dialog_width, message);
        height = (u32)line_h() * (u32)(lines + 1);
        *py += (s32)height;
        answer = label(0x30, 0);
        colour(dlg_b == 1 ? 0x16 : 1);
        lx = text_right_align_x(answer, (s16)(x - 5));
        ys = (s16)*py;
        draw(lx, ys, answer);
        answer = label(0x30, 1);
        colour(dlg_b == 0 ? 0x16 : 1);
        draw(x + 5, ys, answer);
    }
}

/* the profile slot a list node stands for: a node of the list is a link to the slot record */
static const ProfileSlot *ref_slot(const ProfileRef *ref) { return ref != NULL ? ref->slot : NULL; }

/* rows 3 .. 10: the (row - 3)-th note of the selected port in the pak lists (the name of its slot), or `fallback` */
static const u8 *list_note(u32 row, const u8 *fallback)
{
    u32 seen = 0;
    const u8 *found = fallback;

    if (note == NULL) {
        /* no selection: the slots of the ghost list in list order, those of the selected port */
        const ProfileRef *head = (const ProfileRef *)ghost_refs_a.first;
        const ProfileSlot *slot;

        if (head == NULL)
            return fallback;
        slot = head->slot;
        for (;;) {
            u32 position = seen + 3;

            if ((u32)ctl == slot->note->note->port) {
                if (row == position)
                    found = slot->name;
                seen++;
            }
            if (slot->link == NULL)
                break;
            slot = ref_slot(slot->link);
        }
        return found;
    } else {
        const ProfileSlot *slot = note_slot();
        s32 selected = curr;

        for (;;) {
            s32 d = (s32)row - selected;
            int smaller = (s32)row < selected;
            const ProfileRef *next;

            if ((u32)ctl == slot->note->note->port) {
                u32 distance = (u32)(d < 0 ? -d : d);

                if (distance == seen)
                    found = slot->name;
                seen++;
            }
            next = smaller ? slot->left : slot->link;
            if (next == NULL)
                break;
            slot = ref_slot(next);
        }
        return found;
    }
}

void pp_fe_records_list(void)
{
    s16 xy[2];
    f32 depth;
    s32 x;
    s32 y;
    const u8 *title;
    const f32 value_offset = 25.0f;
    const f32 name_offset = 45.0f;
    const f32 select_phase = records_slide_select_phase;
    const f32 hidden_max = records_slide_hidden_max;
    const f32 hidden_min = records_slide_hidden_min;
    s32 name_x = 0;
    s32 value_x;
    u32 row;

    mode(0, 1);
    proj(ARRAY_AT(records_rows, 17).pos, xy);
    depth = ARRAY_AT(records_rows, 17).pos[2];
    x = xy[0];
    y = xy[1];
    screen_dim_curve_set(depth - 10.0f);
    colour(1);
    font(0xD);
    colour(1);
    title = lang_string(0xBC);
    draw(text_center_x(title, (s16)x), y, title);
    y += (s32)((u32)line_h() * 2u);
    font(0xA);
    if (dlg_a == 1) {
        list_box(x, &y, 0x23C, 0x240, 2, 0);
        return;
    }
    if (dlg_c == 1) {
        list_box(x, &y, 0x248, 0x24C, 0, 1);
        return;
    }
    value_x = x;
    for (row = 0; row != NAME_ROWS; row++) {
        const ScreenRow *obj = &ARRAY_AT(records_rows, row);
        f32 phase;

        frame_box(-0x14, 0, -0xA, 0xA);
        screen_dim_curve_set(obj->pos[2] - 10.0f);
        proj(obj->pos, xy);
        if (obj->kind == 0xB)
            name_x = xy[0];
        else if (obj->kind == 9)
            name_x = pg_scale(65.0f, xy[0]);
        else
            name_x = pg_scale(name_offset, xy[0]);
        y = xy[1];
        if (row == 1) {
            proj(ARRAY_AT(records_rows, 14).pos, xy);
            value_x = pg_scale(value_offset, xy[0]);
        } else {
            proj(ARRAY_AT(records_rows, 13).pos, xy);
            value_x = pg_scale(name_offset, xy[0]);
        }
        if ((s32)row >= 3 && (s32)row < 0xB && (s32)row == curr) {
            f32 current = ARRAY_AT(records_rows, 13).angle;

            if (current < hidden_min || hidden_max < current) {
                u8 fade = ARRAY_AT(records_rows, 13).alpha;

                if (fade != 0) {
                    screen_fade_set(u2f(fade));
                    if (ARRAY_AT(records_rows, 13).angle < select_phase) {
                        shadow();
                        colour(1);
                    } else {
                        shadow();
                        colour(0x16);
                    }
                    title = label(0x64, 2);
                    font(0xB);
                    draw(value_x, y, title);
                    font(0xA);
                }
            }
        }
        phase = obj->angle;
        if (hidden_min < phase && phase < hidden_max)
            continue;
        if (obj->alpha == 0)
            continue;
        screen_fade_set(u2f(obj->alpha));
        if (obj->angle < select_phase) {
            shadow();
            colour(1);
        } else {
            shadow();
            colour(0x16);
        }
        if (row == 0) {
            title = label(0x64, 0);
            draw(name_x, y, title);
        } else if (row == 1) {
            s32 ys = (s16)y;

            draw(name_x, ys, label(0x64, 1));
            title = ARRAY_AT(ui_word_table, ctl);
            draw(value_x, ys, title);
        } else if (row == 2) {
            static const u16 text_offset[5] = { 0x294, 0x2A4, 0x298, 0x2A0, 0x250 };
            u32 selector = ARRAY_AT(pak_port_notes, ctl).port_note_count + 4u;
            s32 ys = (s16)y;

            if (selector < 5)
                title = lang_string(text_offset[selector]);
            colour(0);
            draw(text_center_x(title, (s16)name_x), ys, title);
        } else if ((s32)row >= 3 && (s32)row < 0xB) {
            s32 ys = (s16)y;
            u32 width;

            title = list_note(row, title);
            width = (u32)pp_text_width(title, -1);
            if (!(width < 0x8D))
                pp_text_char_spacing_set(0);
            text_draw_fitted((s16)name_x, (s16)ys, 0x62, title);
            pp_text_char_spacing_set(-1);
        }
        pp_text_line_height();
    }
}

/* ---- ROM: 0x803AD57C ---------------------------------------------------------------------------------------- */
/* page 6 of the record pages: the ten counters of the selected stunt record in two columns */
static void page6(void)
{
    u8 text[96];
    StuntStat record;
    s32 x = 0;
    s32 y = 0;
    u32 k;

    memset(text, 0, sizeof text);
    stunt_record(&record);
    font(0xB);
    colour(1);
    for (k = 0; k != 10; k++) {
        const u8 *name;
        s32 xl;
        s32 xr;
        s32 lx;
        s32 ys;
        RdlArg args[2];

        if (k == 0) {
            x = 0x6E;
            y = 0x5A;
        } else if (k == 5) {
            x = 0xFA;
            y = 0x5A;
        }
        name = label(0x4A, k);
        xl = (s16)(x - 4);
        xr = (s16)(x + 4);
        args[0].k = 'p';
        args[0].v.p = name;
        args[1].k = 0;
        args[1].v.i = 0;
        pp_text_sprintf(text, FMT_LABEL, args);
        lx = text_right_align_x(text, (s16)xl);
        ys = (s16)y;
        draw(lx, ys, text);
        args[0].k = 'i';
        args[0].v.i = (s32)record.counters[k];
        pp_text_sprintf(text, FMT_NUMBER, args);
        draw((s16)xr, (s16)ys, text);
        y += line_h();
    }
    frame_box(0x14, 0x56, 0x12C, (u32)line_h() * 5u + 0x5Eu);
}

s32 pp_fe_records_page(const Blit *task)
{
    s16 xy[2];
    u8 text[96];
    s32 x;
    s32 y;
    const u8 *name;
    f32 depth;
    u32 column;
    u32 page;

    (void)task;
    pp_text_depth_set(0.0f);
    if (records_page == 0) {
        pp_fe_records_list();
        pp_text_depth_set(-1.0f);
        return 1;
    }
    if (records_page != 1) {
        pp_text_depth_set(-1.0f);
        return 1;
    }
    memset(text, 0, sizeof text);
    mode(1, 1);
    proj(ARRAY_AT(records_rows, 17).pos, xy);
    depth = ARRAY_AT(records_rows, 17).pos[2];
    x = xy[0];
    y = xy[1];
    screen_dim_curve_set(depth - 10.0f);
    colour(1);
    font(0xD);
    colour(1);
    if (note != NULL)
        name = note_slot()->name;
    else
        name = lang_string(0x2C0);
    text_draw_fitted((s16)x, (s16)y, 0x8C, name);
    mode(0, 1);
    pp_text_line_height();
    font(0xB);
    for (column = 0; column != 2; column++) {
        const ScreenRow *obj = &ARRAY_AT(records_rows, 11 + column);
        s32 lx;
        s32 vx;
        s32 ys;

        if (records_page_hidden_min < obj->angle && obj->angle < records_page_hidden_max)
            continue;
        if (obj->alpha == 0)
            continue;
        screen_fade_set(u2f(obj->alpha));
        if (obj->angle < records_page_select_phase) {
            shadow();
            colour(1);
        } else {
            shadow();
            colour(0x16);
        }
        screen_dim_curve_set(obj->pos[2] - 10.0f);
        proj(obj->pos, xy);
        lx = pg_scale(35.0f, xy[0]);
        ys = xy[1];
        proj(ARRAY_AT(records_rows, 15).pos, xy);
        vx = pg_scale(55.0f, xy[0]);
        ys = (s16)ys;
        if (column == 1 && records_online_active())   /* NEW: the online board's row */
            draw(lx, ys, (const u8 *)"BOARD");
        else
            draw(lx, ys, label(0x66, column));
        if (column == 0) {
            u32 stat = kind;
            const u8 *str;

            if (stat == 4) {
                RdlArg args[] = { RDL_S(label(0x58, (u32)(s32)circuit_page)), RDL_S(lang_string(0xA8)), RDL_END };

                pp_text_sprintf(text, FMT_TWO_STRINGS, args);
                str = text;
            } else if (stat == 5) {
                str = lang_string(0x2C0);
            } else {
                s32 tv = track;
                s32 t = tv < 13 ? tv / 2 : tv - 6;

                if (tv < 12 && (tv & 1)) {
                    RdlArg args[] = { RDL_S(ARRAY_AT(track_name_strings, t)), RDL_S(lang_string(0x18)), RDL_END };

                    pp_text_sprintf(text, FMT_TWO_STRINGS, args);
                    str = text;
                } else {
                    str = ARRAY_AT(track_name_strings, t);
                }
            }
            draw(vx, ys, str);
        } else if (column == 1) {
            u32 pg = ARRAY_AT(fe_ovl_pak_screen, kind).port_status;

            draw(vx, ys, records_online_active() ? records_online_board_label() : label(0x68, pg));   /* NEW: the online board */
        }
    }
    mode(0, 3);
    screen_fade_set(-1.0f);
    pp_text_depth_set(0.0f);
    page = ARRAY_AT(fe_ovl_pak_screen, kind).port_status;
    if (records_online_active()) {   /* NEW: the online board of the selected track (records_online.c) */
        records_online_page_draw();
        mode(0, 3);
        pp_text_depth_set(-1.0f);
        return 1;
    }
    switch (page) {
    case 0: pp_fe_records_totals(); break;
    case 1: pp_fe_records_laps(0); break;
    case 2: pp_fe_records_laps(1); break;
    case 3: pp_fe_records_laps(2); break;
    case 4: pp_fe_records_counts(); break;
    case 5: pp_fe_records_stats(); break;
    case 6: page6(); break;
    case 7: pp_fe_records_p7(); break;
    case 8: pp_fe_records_p8(); break;
    case 9: pp_fe_records_p9(); break;
    case 10: pp_fe_records_p10(); break;
    case 11: pp_fe_records_p11(); break;
    case 12: pp_fe_records_p12(); break;
    default: break;
    }
    records_online_hint_draw();   /* NEW: "R: ONLINE RECORDS" while a host is installed */
    mode(0, 3);
    pp_text_depth_set(-1.0f);
    return 1;
}

/* ==== the RECORDS / TOTALS pages 7, 8 and 11 of fe_records_page ============ */
static u32 text_wide(const u8 *s) { return (u32)pp_text_width(s, -1); }

/* ---- ROM: 0x803AC7F4: page 7, the obstacle record of the selected track in four rows (font 11, colour 1; x 0xBE, y from 0x5A): the best and the total time, the count and the finishes */
void pp_fe_records_p7(void)
{
    u8 text[48];
    ObstacleStat record;
    s32 v = track;
    s32 x = 0;
    s32 y = 0;
    u32 row;

    memset(text, 0, sizeof text);
    if (note != NULL) {
        const u8 *b = pak_range((u32)v * 24u + 0x42Cu, 24);

        record.checksum = pb_get32(b);
        record.minimum = pb_getf(b + 4);
        record.total = pb_getf(b + 8);
        record.count = pb_get16(b + 0xC);
        record.finished = pb_get16(b + 0xE);
    } else {
        record = (&obstacle_stats)[array_index(v - 24, 1, __LINE__)];
    }
    font(0xB);
    colour(1);
    for (row = 0; row != 4; row++) {
        const u8 *name;
        s32 xr;
        s32 lx;
        s32 ys;
        RdlArg args[2];

        if (row == 0) {
            x = 0xBE;
            y = 0x5A;
        }
        name = label(0x3E, row);
        xr = (s16)(x + 4);
        lx = text_right_align_x(name, (s16)(x - 4));
        ys = (s16)y;
        draw(lx, ys, name);
        args[0].k = 'i';
        args[1].k = 0;
        args[1].v.i = 0;
        switch (row) {
        case 0: pp_fe_records_time(text, record.minimum); break;
        case 1: pp_fe_records_time(text, record.total); break;
        case 2: args[0].v.i = record.count; pp_text_sprintf(text, FMT_NUMBER, args); break;
        default: args[0].v.i = record.finished; pp_text_sprintf(text, FMT_NUMBER, args); break;
        }
        if (row == 0 || row == 1)
            font(2);
        draw(xr, ys, text);
        if (row == 0 || row == 1)
            font(0xB);
        y += line_h();
    }
    frame_box(0x28, 0x56, 0x118, (u32)line_h() * 4u + 0x5Eu);
}

/* ---- ROM: 0x803AC54C: page 8, the circuit record of the selected circuit in eight rows: seven counters and the best time */
void pp_fe_records_p8(void)
{
    u8 text[48];
    CircuitStat record;
    s32 v = circuit_page;
    s32 x = 0;
    s32 y = 0;
    u32 row;

    memset(text, 0, sizeof text);
    if (note != NULL) {
        const u8 *b = pak_range((u32)v * 28u + 0x684u, 28);

        record.checksum = pb_get32(b);
        record.total = pb_get16(b + 4);
        record.count[0] = pb_get16(b + 6);
        record.count[1] = pb_get16(b + 8);
        record.count[2] = pb_get16(b + 0xA);
        record.unkC = pb_get16(b + 0xC);
        record.unkE = pb_get16(b + 0xE);
        record.best = pb_get16(b + 0x10);
        record.bestTime = pb_getf(b + 0x14);
        record.sum = (s32)pb_get32(b + 0x18);
    } else {
        record = ARRAY_AT(circuit_stats, v);
    }
    font(0xB);
    colour(1);
    for (row = 0; row != 8; row++) {
        const u8 *name;
        s32 xr;
        s32 lx;
        s32 ys;

        if (row == 0) {
            x = 0xB4;
            y = 0x5A;
        }
        name = label(0x40, row);
        xr = (s16)(x + 4);
        lx = text_right_align_x(name, (s16)(x - 4));
        ys = (s16)y;
        draw(lx, ys, name);
        if (row < 7) {
            u16 counters[7] = { record.total, record.count[0], record.count[1], record.count[2], record.unkC, record.unkE, record.best };
            RdlArg args[] = { RDL_I(counters[row]), RDL_END };

            pp_text_sprintf(text, FMT_NUMBER, args);
        } else {
            pp_fe_records_time(text, record.bestTime);
        }
        if (row == 7)
            font(2);
        draw(xr, ys, text);
        if (row == 7)
            font(0xB);
        y += line_h();
    }
    frame_box(0x32, 0x56, 0x10E, (u32)y + 4u);
}

/* the unlock tables for the note as player 0's profile (the player count is one for the duration) */
static void note_unlocks_recompute(void)
{
    const ProfileOwner *owners[4] = { NULL, NULL, NULL, NULL };
    s16 humans = num_humans;

    owners[0] = profile_owner_build((const ProfileRef *)note);
    num_humans = 1;
    pp_unl_recompute(owners);
    num_humans = humans;
    profile_owner_release(owners[0]);
}

/* flag k (0 .. 18) of the first player's track unlock row */
_Static_assert(sizeof(UnlockRec) == 19, "UnlockRec is 19 flag bytes");
static s8 track_flag(s32 k) { return (s8)((const u8 *)&ARRAY_AT(unlock_tracks, 0))[array_index(k, 19, __LINE__)]; }

/* a centred list line at x: the widest-line tracking of pages 10 and 11 (a line not narrower than w, compared unsigned, replaces it; s16), the text at y, y += line height (s16) */
static s32 wide_line(const u8 *s, s32 x, s32 w, s32 *y)
{
    if (text_wide(s) < (u32)w)
        w = (s16)w;
    else
        w = (s16)text_wide(s);
    draw(text_center_x(s, (s16)x), *y, s);
    *y = (s16)(*y + line_h());
    return w;
}

/* ---- ROM: 0x803AB5FC: page 11, the unlocked cars 6 .. 12 of the note (only with a note); nothing unlocked: the text of the language list at 0xF4 */
void pp_fe_records_p11(void)
{
    s32 w = 0x14;
    s32 y = 0x5A;
    s32 k;
    s32 half;

    if (note == NULL)
        return;
    mode(0, 3);
    note_unlocks_recompute();
    font(0xC);
    colour(1);
    for (k = 6; k < 0xD; k++) {
        if (ARRAY_AT(unlock_cars, 0).car[k] == 0)
            continue;
        w = wide_line(ARRAY_AT(car_name_strings, k), 0xA0, w, &y);
    }
    if (y == 0x5A)
        w = wide_line(lang_string(0xF4), 0xA0, w, &y);
    half = w / 2;
    pp_ui_box_move_record(frame_group, 0x98 - half, 0x56, half + 0xA8, y + 4);
}

/* ---- ROM: 0x803ABEC8: page 9, the grand totals of the note's record set (only with a note): distance, flagged count, per-kind sums and coin bit counts */
static u32 bits16(u32 v) { return (u32)pp_unl_bitcount(v, 0x10); }
void pp_fe_records_p9(void)
{
    u8 text[48];
    u32 distance = 0;
    u32 stunt_total = 0;
    u16 track_coins_a = 0;
    u16 track_coins_b = 0;
    u16 stunt_coins_a = 0;
    u16 stunt_coins_b = 0;
    u16 battle_others = 0;
    s32 x = 0;
    s32 y = 0;
    s32 t;
    s32 b;
    u32 e;
    s32 k;

    if (note == NULL)
        return;
    memset(text, 0, sizeof text);
    mode(0, 3);
    for (t = 0; t < 0xC; t++) {
        const u8 *rec = pak_range(0x8Cu + (u32)t * 0x60u, 0x60);

        distance += pb_get32(rec + 0x58);
        if (t < 6) {
            u32 coins = pb_get16(rec + 0x5C);

            track_coins_a = (u16)(track_coins_a + bits16(coins & 0xFFu));
            track_coins_b = (u16)(track_coins_b + bits16(coins & 0xFF00u));
        }
    }
    for (b = 0; b < 4; b++) {
        const u8 *rec = pak_range(0x50Cu + ((u32)b << 6), 64);
        u32 coins = pb_get16(rec + 0x3C);

        stunt_total += pb_get32(rec + 0xC);
        stunt_coins_a = (u16)(stunt_coins_a + bits16(coins & 0xFFu));
        stunt_coins_b = (u16)(stunt_coins_b + bits16(coins & 0xFF00u));
    }
    for (e = 0; e < 8; e++)
        battle_others = (u16)(battle_others + pb_get16(pak_range(0x60Cu + e * 12u, 12) + 8));
    font(0xB);
    colour(1);
    for (k = 0; k < 7; k++) {
        const u8 *name;
        s32 xr;
        s32 lx;
        RdlArg args[3];

        if (k == 0) {
            x = 0xB4;
            y = 0x5A;
        }
        name = label(0x42, (u32)k);
        xr = (s16)(x + 4);
        if (k == 0 && options.metric != 0)
            name = label(0x38, 7);
        lx = text_right_align_x(name, (s16)(x - 4));
        draw(lx, y, name);
        args[0].k = 'i';
        args[1].k = 'i';
        args[2].k = 0;
        args[2].v.i = 0;
        switch (k) {
        case 0:
            if (options.metric != 0) {
                u32 v = distance * 10u / 6u;

                args[0].v.i = (s32)(v / 10u);
                args[1].v.i = (s32)(v % 10u);
                pp_text_sprintf(text, FMT_TENTHS, args);
            } else {
                args[0].v.i = (s32)(distance / 10u);
                args[1].v.i = (s32)(distance % 10u);
                pp_text_sprintf(text, FMT_TENTHS, args);
            }
            break;
        case 1: args[0].v.i = (s32)stunt_total; args[1].k = 0; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 2: args[0].v.i = battle_others; args[1].k = 0; pp_text_sprintf(text, FMT_NUMBER, args); break;
        case 3: args[0].v.i = track_coins_a; args[1].v.i = 0x30; pp_text_sprintf(text, FMT_FRACTION, args); break;
        case 4: args[0].v.i = track_coins_b; args[1].v.i = 0x30; pp_text_sprintf(text, FMT_FRACTION, args); break;
        case 5: args[0].v.i = stunt_coins_a; args[1].v.i = 0x20; pp_text_sprintf(text, FMT_FRACTION, args); break;
        default: args[0].v.i = stunt_coins_b; args[1].v.i = 0x20; pp_text_sprintf(text, FMT_FRACTION, args); break;
        }
        draw(xr, y, text);
        y = (s16)(y + line_h());
    }
    frame_box(0xC, 0x56, 0x134, (u32)line_h() * 7u + 0x5Eu);
}

/* ---- ROM: 0x803AB848: page 10, the unlocked tracks and cars of the note (only with a note) in one or two columns; nothing unlocked: the four texts of the language list from 0xE4 */
void pp_fe_records_p10(void)
{
    u8 text[96];
    int a = 0;
    int b = 0;
    s32 y = 0x5A;
    s32 w = 0x14;
    s32 x;
    s32 lowest = 0x5A;
    s32 half;
    s32 k;
    s32 c;

    if (note == NULL)
        return;
    memset(text, 0, sizeof text);
    mode(0, 3);
    note_unlocks_recompute();
    for (k = 0; k < 0x13; k++) {
        if (k <= 3 || k == 0xE || (k >= 6 && k <= 9))
            continue;
        if (track_flag(k) == 0)
            continue;
        if (k < 0xE)
            a = 1;
        else
            b = 1;
    }
    for (c = 1; c < 4; c++)
        if (ARRAY_AT(unlock_circuits, 0).circuit[c] != 0)
            b = 1;
    font(0xC);
    colour(1);
    x = a ? (b ? 0x50 : 0xA0) : 0xA0;
    for (k = 0; k < 0x13; k++) {
        if (k == 0xE) {
            x = a && b ? 0xF0 : 0xA0;
            if (a && b)
                y = 0x5A;
        }
        if (k <= 3 || k == 0xE || (k >= 6 && k <= 9))
            continue;
        if (track_flag(k) != 0)
            w = wide_line(ARRAY_AT(track_name_strings, k), x, w, &y);
        if (!(y < lowest))
            lowest = (s16)y;
    }
    for (c = 1; c < 4; c++) {
        if (ARRAY_AT(unlock_circuits, 0).circuit[c] == 0)
            continue;
        {
            /* the circuit's strings are looked up only for an unlocked circuit, as the original does */
            RdlArg args[] = { RDL_S(label(0x58, (u32)c)), RDL_S(lang_string(0xA8)), RDL_END };

            pp_text_sprintf(text, FMT_TWO_STRINGS, args);
        }
        w = wide_line(text, x, w, &y);
    }
    if (!a && !b) {
        u32 o;

        for (o = 0xE4; o <= 0xF0; o += 4)
            w = wide_line(lang_string(o), 0xA0, w, &y);
    } else if (a && b) {
        w = (s16)(w + 0xA0);
    }
    if (!(y < lowest))
        lowest = (s16)y;
    half = w / 2;
    pp_ui_box_move_record(frame_group, 0x98 - half, 0x56, half + 0xA8, lowest + 4);
}

/* ---- ROM: 0x803AAF0C: page 12, the unlocked extras of the note in four lists (engines, frames, transmissions, tires; only with a note) */
static void centred_line(const u8 *s, s32 x, s32 *y)
{
    draw(text_center_x(s, (s16)x), *y, s);
    *y = (s16)(*y + line_h());
}

/* one list of page 12: the set flags flag[lo .. hi) as lang_label(off, k) at x; returns 1 when none was set (the "none" line printed) */
static int list_unlocked(const s8 *flag, s32 lo, s32 hi, u32 off, s32 x, s32 *y)
{
    int none = 1;
    s32 k;

    for (k = lo; k < hi; k++) {
        if (flag[k] == 0)
            continue;
        none = 0;
        centred_line(label(off, (u32)k), x, y);
    }
    if (none)
        centred_line(label(0x1E, 0), x, y);
    return none;
}

void pp_fe_records_p12(void)
{
    s32 y;
    s32 left_bottom;
    int nothing = 1;
    s32 v;

    if (note == NULL)
        return;
    mode(0, 3);
    note_unlocks_recompute();
    colour(1);
    font(0xB);
    {
        const u8 *heading = label(0x44, 0);

        draw(text_center_x(heading, 0x50), 0x5A, heading);
        y = (s16)(line_h() + 0x5A);
    }
    font(0xC);
    if (!list_unlocked(ARRAY_AT(unlock_engines, 0).engine, 3, 9, 0xC, 0x50, &y))
        nothing = 0;
    y = (s16)(y + line_h());
    font(0xB);
    centred_line(label(0x44, 1), 0x50, &y);
    font(0xC);
    if (!list_unlocked(ARRAY_AT(unlock_frames, 0).frame, 3, 6, 0x10, 0x50, &y))
        nothing = 0;
    left_bottom = (s16)(y + 4);
    font(0xB);
    {
        const u8 *heading = label(0x44, 2);

        draw(text_center_x(heading, 0xF0), 0x5A, heading);
        y = (s16)(line_h() + 0x5A);
    }
    font(0xC);
    if (!list_unlocked(ARRAY_AT(unlock_trans, 0).trans, 2, 8, 0x8, 0xF0, &y))
        nothing = 0;
    y = (s16)(y + line_h());
    font(0xB);
    centred_line(label(0x44, 3), 0xF0, &y);
    font(0xC);
    if (!list_unlocked(ARRAY_AT(unlock_tires, 0).tire, 1, 5, 0xE, 0xF0, &y))
        nothing = 0;
    if (nothing != 0) {
        y = (s16)(y + line_h());
        centred_line(lang_string(0xF8), 0xA0, &y);
    }
    v = y + 4;
    if (!(v < left_bottom))
        left_bottom = (s16)v;
    frame_box(0xC, 0x56, 0x134, (u32)left_bottom);
}
