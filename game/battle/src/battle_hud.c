/*
 * battle_hud — battle HUD drawing: ammo counters, HUD set-up and the scoreboard.
 *
 * battle_ammo_hud prints each viewport's ammo count (when its player holds a weapon with ammo >= 0) at the per-layout positions, with a black shadow at (+1,+1), font
 * size 10; it returns 1. battle_hud_setup runs once at race start: in battle it starts the HUD script, in stunt mode it sizes one box per player from "8888888" and
 * attaches it; both reset the hit-event ring and the viewports' HUD slot tables. battle_scoreboard_hud draws every player's score and plays the queued hit-event
 * animations (a marker flying over 40 frames; self-hits and kills show a message, with the victim's name for three or more players); a finished entry adds its value to
 * the score matrix and the player's score. Frames only advance while not paused.
 *
 * ROM: 0x80393518 (400 bytes)  battle_ammo_hud
 * ROM: 0x803925D0 (708 bytes)  battle_hud_setup
 * ROM: 0x803936A8 (1164 bytes)  battle_scoreboard_hud
 *
 * Native: the layouts are the position tables of the model (ammo_pos, battle_score_pos, stunt_box_pos, wrong_way_anchor); the text goes through the text callees with
 * typed strings and argument lists; the HUD scripts are the BlitDescriptor tables battle_hud_blits and stunt_hud_blits.
 */
#include "battle.h"
#include "race/race_seats.h"

#define HUD_TEXT_BUF_SIZE 32

/* a number formatted with a "%d" into buf */
static void format_number(u8 *buf, s32 value)
{
    const RdlArg args[] = { RDL_I(value), RDL_END };

    pp_text_sprintf(buf, (const u8 *)"%d", args);
}

/* Ammo counters: for each of the viewports whose player holds a weapon (not 8) with ammo >= 0, print the ammo at the per-layout position (rows by viewport count, four
 * (x, y) pairs a row), a black shadow at (+1,+1) then colour 1. Font size 10. Returns 1. */
s32 battle_ammo_hud(void)
{
    s32 n;
    s32 i;
    u8 buf[HUD_TEXT_BUF_SIZE];

    pp_text_depth_set(0.0f);
    pp_font_size_set(10);
    pp_text_mode_set(1, 1);
    n = nplayers;
    for (i = 0; i < n; i = (s16)(i + 1)) {
        CarData *pl = BATTLE_PLAYER(race_view_car(i));   /* the view's car (race_seats.h view seat) */
        s32 ammo;
        s32 x;
        s32 y;

        if (pl->pl_weapon == WEAPON_NONE)
            continue;
        ammo = pl->pl_ammo;
        x = ARRAY_AT(ARRAY_AT(ammo_pos, n - 1).x, i);
        y = ARRAY_AT(ARRAY_AT(ammo_pos, n - 1).y, i);
        if (ammo < 0)
            continue;
        format_number(buf, ammo);
        pp_text_color_set(0);
        pp_text_draw((s16)(x + 1), (s16)(y + 1), buf);
        pp_text_color_set(1);
        pp_text_draw((s16)x, (s16)y, buf);
        n = nplayers;
    }
    pp_text_mode_set(0, 3);
    pp_text_depth_set(-1.0f);
    return 1;
}

/* HUD setup at race start, once (guard: the loop-sound blit). Battle (game mode 6): the battle HUD script. Mode 4: the font by viewport count (10 / 11 / 12), one box
 * per player sized from "8888888" at the stunt box layout, with the player's two text words, then the stunt HUD script. Always: reset the hit-event ring and the
 * viewports' HUD slot tables (compare battle_hud_teardown). */
void battle_hud_setup(void)
{
    s32 gm;
    s32 v;

    if (hud_loop_sound != NULL)
        return;
    gm = game_mode;
    if (gm == 6) {
        hud_loop_sound = pp_NewMultiBlit(0, 0, battle_hud_blits, 10);
    } else if (gm == 4) {
        s32 nv = nplayers;
        s32 w;
        s32 h;
        s32 half_w;
        s32 half_h;
        s32 i;

        if (nv == 1)
            pp_font_size_set(10);
        else if (nv == 2)
            pp_font_size_set(11);
        else
            pp_font_size_set(12);
        w = pp_text_width((const u8 *)"8888888", -1) + 8;
        h = pp_text_line_height() + 4;
        half_w = w / 2;
        half_h = h / 2;
        for (i = 0; i < race_local_humans(); i++) {   /* a box per view on this machine (race_seats.h) */
            s32 x = ARRAY_AT(ARRAY_AT(stunt_box_pos, nplayers - 1).x, i);
            s32 y = ARRAY_AT(ARRAY_AT(stunt_box_pos, nplayers - 1).y, i);
            UiBox *box = pp_ui_box_create(x - half_w, y - half_h, x + half_w, y + half_h, 0x80, 0, i * 16, 1);

            pp_ui_box_text_pair_set(box, ARRAY_AT(stunt_box_words, i).first, ARRAY_AT(stunt_box_words, i).second);
        }
        hud_loop_sound = pp_NewMultiBlit(0, 0, stunt_hud_blits, 0x11);
    }
    hit_event_next = 0;
    for (v = 0; v < 4; v++)
        battle_ovl_hit_event[v].active = 0;
    for (v = 0; v < 4; v++) {
        s32 k;

        battle_weapon_icon[v].kind = 8;
        battle_weapon_icon[v].handle = -1;
        battle_status_icon[v].kind = 0;
        battle_status_icon[v].handle = -1;
        battle_team_coin[v].handle = -1;
        for (k = 0; k < 10; k++) {
            stunt_icon_ring[v].icon[k].kind = 11;
            stunt_icon_ring[v].icon[k].handle = -1;
        }
    }
}

/* text drawn with a black shadow one pixel right and down, then in colour 1 */
static void draw_shadowed(s32 x, s32 y, const u8 *str)
{
    pp_text_color_set(0);
    pp_text_draw((s16)(x + 1), (s16)(y + 1), str);
    pp_text_color_set(1);
    pp_text_draw((s16)x, (s16)y, str);
}

/* Battle scoreboard: each player's score at the score layout, then the four hit-event animations queued by battle_hit_event: the marker flies from its start to its end
 * over 40 frames (x = ((to-from)/40)*t + from, truncated); self-hits draw "-1", others "+1" plus the victim's name (3+ players, in the team colour); at t >= 41 the entry
 * retires, adding its value to the score matrix and the player's score. Frames only advance while not paused. Returns 1. */
s32 battle_scoreboard_hud(void)
{
    u8 buf[HUD_TEXT_BUF_SIZE];
    s32 i;
    s32 e;

    pp_text_depth_set(0.0f);
    pp_font_size_set(10);
    pp_text_mode_set(1, 1);
    for (i = 0; i < race_local_views(num_humans); i++) {   /* the scores of the players with a view here (race_seats.h) */
        s32 x = ARRAY_AT(ARRAY_AT(battle_score_pos, nplayers - 1).x, i);
        s32 y = ARRAY_AT(ARRAY_AT(battle_score_pos, nplayers - 1).y, i);

        format_number(buf, BATTLE_PLAYER(race_view_car(i))->pl_kills);   /* the view's car (race_seats.h view seat) */
        draw_shadowed(x, y, buf);
    }
    for (e = 0; e != 4; e++) {
        battle_ovl_hit_event_t *ev = &battle_ovl_hit_event[e];
        s32 t;

        if (ev->active == 0)
            continue;
        t = ev->frame;
        if (t >= 0x29) {
            s32 v = ev->value;
            CarData *who;

            ev->active = 0;
            if (race_car_limit() > ORIGINAL_RACE_CARS)
                continue;   /* a larger match scored the hit when it happened (battle_hit_event): the marker only shows it */
            if (v > 0) {
                battle_score_add(ev->score_player, ev->source_player, (s8)v);
                v = ev->value;
            }
            who = BATTLE_PLAYER(ev->score_player);
            who->pl_kills = (s8)(who->pl_kills + v);
            continue;
        }
        {
            f32 f0 = ev->from_x;
            f32 f12 = ev->from_y;
            f32 f2 = (f32)t;
            s32 x = (s32)(((ev->to_x - f0) / 40.0f) * f2 + f0);
            s32 y = (s32)(((ev->to_y - f12) / 40.0f) * f2 + f12);

            if (ev->score_player == ev->source_player) {
                pp_text_color_set(1);
                pp_text_draw((s16)x, (s16)y, (const u8 *)"-1");
                x = ARRAY_AT(ARRAY_AT(wrong_way_anchor, nplayers - 1).x, ev->source_player);
                y = ARRAY_AT(ARRAY_AT(wrong_way_anchor, nplayers - 1).y, ev->source_player);
                if (!(race_local_humans() < 3)) {
                    pp_font_size_set(11);
                    pp_text_color_set(0);
                    pp_text_draw((s16)(x + 1), (s16)(y + 1), lang_table_string(lang_text.strs, 0x6C));
                    pp_text_color_set(1);
                    pp_text_draw((s16)x, (s16)y, lang_table_string(lang_text.strs, 0x6C));
                }
            } else {
                const RdlArg args[] = { RDL_S(battle_player_name(ev->score_player)), RDL_END };

                pp_text_color_set(1);
                pp_text_draw((s16)x, (s16)y, (const u8 *)"+1");
                x = ARRAY_AT(ARRAY_AT(wrong_way_anchor, nplayers - 1).x, ev->source_player);
                y = ARRAY_AT(ARRAY_AT(wrong_way_anchor, nplayers - 1).y, ev->source_player);
                pp_text_sprintf(buf, lang_table_string(lang_text.strs, 0x70), args);
                if (!(race_local_humans() < 3)) {
                    pp_font_size_set(11);
                    pp_text_color_set(0);
                    pp_text_draw_wrapped((s16)(x + 1), (s16)(y + 1), 0x90, 0x6E, -1, 0, buf);
                    pp_text_color_set(race_seat_text_colour(ARRAY_AT(team_table, ev->score_player)));
                    pp_text_draw_wrapped((s16)x, (s16)y, 0x90, 0x6E, -1, 0, buf);
                }
            }
            if (over2 == 0 && walk_disable == 0)
                ev->frame = (s8)(ev->frame + 1);
        }
    }
    pp_text_mode_set(0, 3);
    pp_text_depth_set(-1.0f);
    return 1;
}
