/*
 * hud_finish_panel_anim — finish-screen HUD task.
 *
 * Counts the finished players and whether the local team (total_laps) is present. When two or more players have all finished it draws the centre
 * banner box (cached in rumble_box[4]). Then, for each finished player, it draws a result panel at the player's anchor (wrong_way_anchor), with text
 * chosen by game mode: mode 4 a score line, 5 a time (m:ss.mmm) or a fixed string, 6 a count, otherwise the position with the best lap and the time
 * or team line. Text is formatted with sprintf into local buffers. Returns 1.
 *
 * The player records are cars[i] (laps, slot, kind), the race records game_car[i], the panel anchors wrong_way_anchor[players - 1].x[i] /
 * .y[i], the box handles rumble_box[i].box (rumble_box[4] is the cached banner box; a box pointer one past the table means that no group was free).
 * The player's race record index is the first byte of players[i].car, the name the string inside the note object the player's handle names. The
 * three text buffers (140, 32 and 32 bytes) are plain locals; the format strings are entries of the pool hud_text and the language strings entries
 * of the language string table (native/lang_table.h). The unsigned float conversion is kept as in the original (w2_f2u).
 *
 * ROM: 0x80105EA8 (2508 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/host.h"
#include "native/array_bounds.h"
#include "native/lang_table.h"
#include "render/rdl_text.h"
#include "frontend/text_native.h"
#include "native/bits.h"
void pp_text_color_set(s32 mode);
s32 pp_text_font_set(s32 selection);
void pp_text_depth_set(f32 value);

s32 pp_text_sprintf(u8 *dst, const u8 *fmt, const RdlArg *args);
void pp_text_draw_wrapped(s16 x, s16 y, s16 width, s16 height, s16 page, s16 skip_lines, u8 *str);   /* camera/text_draw_wrapped.c */

/* IDO float -> unsigned under round-to-zero (as emitted here): a valid cvt.w.s that
 * is negative gives 0xFFFFFFFF; an invalid one (>= 2^31 / NaN) retries biased by 2^31
 * and ORs the top bit (0xFFFFFFFF if still invalid). Hardware semantics; mipsi raises
 * no Invalid flag (gives 0x7FFFFFFF) - the two agree on every finite value < 2^31. */
static u32 w2_f2u(f32 f)
{
    if (!(f > -2147483649.0f && f < 2147483648.0f)) {
        f32 g = f - 2147483648.0f;
        if (!(g > -2147483649.0f && g < 2147483648.0f))
            return 0xFFFFFFFFu;
        return (u32)(s32)g | (1u << 31);
    }
    s32 r = (s32)f;
    return r < 0 ? 0xFFFFFFFFu : (u32)r;
}

/* the offsets of the format strings in the pool hud_text */
#define TEXT_FMT_STUNT_SCORE 0x20       /* name, score, "points" */
#define TEXT_FMT_TRIAL_NAME 0x2C
#define TEXT_FMT_TRIAL_TIME 0x34        /* name, "time", minutes, seconds, milliseconds */
#define TEXT_FMT_BATTLE_COUNT 0x48
#define TEXT_FMT_BEST_TIME 0x54         /* "time", minutes, seconds, milliseconds */
#define TEXT_FMT_PANEL 0x64             /* name, position text, time text */

#define ARG_INT(v) { 'i', { .i = (s32)(v) } }
#define ARG_STR(s) { 'p', { .p = (s) } }
#define ARG_END { 0, { .i = 0 } }

/* the string the entry at byte offset off of the language string table names */
static const u8 *strtab(u32 off) { return lang_table_string(lang_text.strs, off); }

/* the name inside the note object a player's handle names */
static const u8 *player_name(s32 player)
{
    return race_seat_name(player);   /* a remote seat: the name the host handed over (race_seats.h) */
}

/* the m:ss.mmm arguments of a finish time */
static void time_parts(f32 t, u32 *min, u32 *sec, u32 *ms)
{
    u32 whole = w2_f2u(t);

    *min = whole / 60u % 100u;
    *sec = whole % 60u;
    *ms = w2_f2u(t * 1000.0f) % 1000u;
}

s32 pp_hud_finish_panel_anim(Blit *blit)
{
    u8 line[0x8C];      /* the text of a panel */
    u8 pos_text[0x20];  /* the position and ordinal */
    u8 time_text[0x20]; /* the best lap or time */
    s32 n;
    s32 i;
    s32 finished = 0;
    s32 team = 0;

    (void)blit;
    memset(line, 0, sizeof line);
    memset(pos_text, 0, sizeof pos_text);
    memset(time_text, 0, sizeof time_text);

    n = nplayers;
    for (i = 0; i < n; i++) {
        if (total_laps == ARRAY_AT(cars, race_view_car(i)).laps)   /* the view's car (race_seats.h view seat) */
            team = 1;
        if (ARRAY_AT(game_car, race_view_listed_car(i)).place_locked == 1)
            finished++;
    }
    pp_text_depth_set(0.0f);
    justify = 1;
    justify_v = 1;
    text_mutex_take();
    pp_text_font_set(10);
    text_mutex_give();

    n = nplayers;
    if (n >= 2 && finished == n && (elimination_rule == 0 || team != 0)) {
        s32 me;

        if (rumble_box[4].box == NULL) {
            s32 half = pp_text_line_height() / 2;

            rumble_box[4].box = pp_ui_box_create(0x5B, 0x6A - half, 0xE5, half + 0x72, 0xC0, 0, 0, 1);
        }
        pp_text_color_set(0x16);
        me = finish_order[0].player;
        if (ARRAY_AT(cars, ARRAY_AT(cars, me).slot).kind == 1) {
            const RdlArg args[] = { ARG_END };

            pp_text_sprintf(line, strtab(0x320), args);
        } else if (winner_tie_count != 0) {
            const RdlArg args[] = { ARG_INT((u32)winner_tie_count + 1u), ARG_STR(&cars[0]), ARG_END };

            pp_text_sprintf(line, strtab(0x324), args);
        } else {
            const RdlArg args[] = { ARG_STR(player_name(me)), ARG_STR(&cars[0]), ARG_END };

            pp_text_sprintf(line, strtab(0x31C), args);
        }
        pp_text_draw_wrapped(0xA0, 0x6E, 0xA0, 0x6E, -1, 0, line);
    }

    pp_text_color_set(1);
    n = nplayers;
    for (i = 0; i < n; i++) {
        const HudAnchorRow *anchor;
        s32 x, y, mode, car;
        const u8 *name;

        if (elimination_rule != 0 && total_laps != ARRAY_AT(cars, race_view_car(i)).laps)
            continue;
        if (ARRAY_AT(game_car, race_view_listed_car(i)).place_locked != 1)
            continue;
        anchor = &ARRAY_AT(wrong_way_anchor, n - 1);
        x = ARRAY_AT(anchor->x, i);
        y = anchor->y[i];
        if (n == 4 && i >= 2)
            y += 12;
        if (ARRAY_AT(rumble_box, i).box == NULL) {
            s32 h = pp_text_line_height() * 3 / 2;
            UiBox *box = pp_ui_box_create(x - 0x45, y - h - 4, x + 0x45, h + y + 4, 0xC0, 0, i * 16, 1);
            u32 color_a = f32_to_bits(ARRAY_AT(finish_panel_colors, i).color_a);
            u32 color_b = (u32)ARRAY_AT(finish_panel_colors, i).color_b;
            u8 first[4] = { (u8)(color_a >> 24), (u8)(color_a >> 16), (u8)(color_a >> 8), (u8)color_a };      /* the colours as the big-endian bytes of their words */
            u8 second[4] = { (u8)(color_b >> 24), (u8)(color_b >> 16), (u8)(color_b >> 8), (u8)color_b };

            ARRAY_AT(rumble_box, i).box = box;
            pp_ui_box_text_pair_set(box, first, second);
        }
        mode = game_mode;
        name = player_name(race_view_player(i));   /* the view's player (race_seats.h view seat) */
        car = (s32)((u32)ARRAY_AT(players, race_view_player(i)).car >> 24);
        if (mode == 4) {
            const RdlArg args[] = { ARG_STR(name), ARG_INT(ARRAY_AT(stunt_scores, race_view_player(i)).key), ARG_STR(strtab(0x208)), ARG_END };

            pp_text_sprintf(line, &hud_text[TEXT_FMT_STUNT_SCORE], args);
        } else if (mode == 5) {
            if (ARRAY_AT(lap_index, race_view_player(i)) != 1) {
                const RdlArg args[] = { ARG_STR(name), ARG_STR(strtab(0x358)), ARG_END };

                pp_text_sprintf(line, &hud_text[TEXT_FMT_TRIAL_NAME], args);
            } else {
                u32 min, sec, ms;

                time_parts(ARRAY_AT(game_car, car).fintime, &min, &sec, &ms);
                {
                    const RdlArg args[] = { ARG_STR(name), ARG_STR(strtab(0x340)), ARG_INT(min), ARG_INT(sec), ARG_INT(ms), ARG_END };

                    pp_text_sprintf(line, &hud_text[TEXT_FMT_TRIAL_TIME], args);
                }
            }
        } else if (mode == 6) {
            const RdlArg args[] = { ARG_STR(name), ARG_INT(ARRAY_AT(game_car, race_view_car(i)).pl_kills), ARG_STR(strtab(0x208)), ARG_END };

            pp_text_sprintf(line, &hud_text[TEXT_FMT_BATTLE_COUNT], args);
        } else {
            s32 place = ARRAY_AT(game_car, car).place;
            s32 laps = ARRAY_AT(cars, car).laps;
            const u8 *ordinal = lang_table_string(lang_text.strings, (u32)bytes_be16(lang_text.header, 0x6E) * 4u + (u32)place * 4u);

            const RdlArg pos_args[] = { ARG_INT(place + 1), ARG_STR(ordinal), ARG_END };
            const RdlArg panel_args[] = { ARG_STR(name), ARG_STR(pos_text), ARG_STR(time_text), ARG_END };

            pp_text_sprintf(pos_text, strtab(0x318), pos_args);
            if (total_laps != laps) {
                const RdlArg lap_args[] = { ARG_INT(laps), ARG_INT(total_laps), ARG_END };

                pp_text_sprintf(time_text, strtab(0x33C), lap_args);
            } else {
                u32 min, sec, ms;

                time_parts(ARRAY_AT(game_car, car).fintime, &min, &sec, &ms);
                {
                    const RdlArg time_args[] = { ARG_STR(strtab(0x340)), ARG_INT(min), ARG_INT(sec), ARG_INT(ms), ARG_END };

                    pp_text_sprintf(time_text, &hud_text[TEXT_FMT_BEST_TIME], time_args);
                }
            }
            pp_text_sprintf(line, &hud_text[TEXT_FMT_PANEL], panel_args);
        }
        pp_text_draw_wrapped((s16)x, (s16)y, 0xA0, 0x6E, -1, 0, line);
        n = nplayers;
    }
    pp_text_depth_set(-1.0f);
    justify_v = 3;
    justify = 0;
    return 1;
}
