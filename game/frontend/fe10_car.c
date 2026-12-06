/*
 * fe10_car — the car-select screen handler (front-end state 0x100).
 *
 * fe_car_screen runs once per frame. On the first frame it runs the set-up (fe_car_setup, flag car_select_open). Each frame it reads the players' pad words (edge word: A and B 3, START 4), moves each player's cursor
 * over the rows of their option list (car, colour, transmission, engine, tires, frame and so on; row kinds 0..18), changes the row's value with left and right in the option tables, handles confirmation and
 * backing out (the next game state is set with set_next_game_state), and runs the per-frame update (fe_car_frame) and the screen's leave path (fe_car_leave).
 *
 * ROM: 0x803A1EAC (7104 bytes)  fe_car_screen
 * Native: the per-player state of the screen is the arrays car_choice, car_list, car_confirmed, car_row_cursor and their neighbours (types.h), the options tables are
 * car_trans / car_engine / car_tire / car_frame / car_colour / car_param_idx / car_tex_index / car_tune_idx / car_variant_idx / wheel_scale_front / wheel_scale_rear (13 default
 * entries, then the chosen value of each (player, car) at 13 + 13 * player + car), the boxes are car_boxes, the ghost slots ghost_binds and the slot list ghost_refs_b.
 * The frame word that tells whether the left / right sound plays (set to 0 by the options that make their own sound) is one local of fe_car_screen passed on to
 * player_input. The callees take typed pointers (their own ports).
 */
#include "native/array_bounds.h"
#include "native/lang_table.h"
#include "native/profile_blk.h"
#include "native/ghost.h"
#include "modes/modes.h"

/* callee ports: the native functions of their files, called directly */
s32 pp_text_width(const u8 *str, s16 maxlen);
s16 pp_text_line_height(void);
s32 pp_font_size_set(s32 sel);
void title_pos_calc(s32 idx, const f32 *node, const f32 *gfx, f32 *cam, s16 *xy);
void pp_ui_box_move_record(const UiBox *box, s32 x1, s32 y1, s32 x2, s32 y2);    /* ui_box_move.c */
void pp_profile_car_part_set(ProfileRef *obj, u8 index, u8 field, s8 value);
void pp_profile_car_set(ProfileRef *handle, u8 value);
void pp_profile_colour_set(ProfileRef *handle, u8 value);
void car_part_texture_set(s16 part, s16 car, s16 tex);
u32 snd_play(u32 index, u32 other, u32 value, u8 mode);
void snd_free(s32 h);
void pp_menu_input_sound_play(s32 arg0);
void menu_input_sound_leftright(s32 arg0);
s8 pp_pak_enabled_get(s32 port);
s8 pp_pak_present_get(s32 port);
s8 pp_unl_car_unlocked(s32 row, s32 col);
s8 pp_unl_trans_unlocked(s32 row, s32 column);
s8 pp_unl_engine_unlocked(s32 row, s32 column);
s8 pp_unl_tire_unlocked(s32 row, s32 column);
s8 pp_unl_frame_unlocked(s32 row, s32 col);
void pp_set_next_game_state(s32 arg0);
void pp_speed_mode0_wrapper(f32 blend, f32 amount);
void pp_controls_map_apply(s32 mode);
void pp_ghost_entry_images_release(PakEntrySlot *h);
/* the other functions of the car-select overlay (fe10_carsetup.c, fe10_carfns1.c, fe10_carfns2.c) */
void fe_car_setup(void);
void fe_car_leave(void);
void fe_car_frame(void);
void fe_car_ghosts(void);
void fe_car_rows_build(s32 p);
void fe_car_rows_update(s32 p);
void fe_car_stat_factors(s32 p);
PakEntrySlot *fe_car_ghost_next(PakEntrySlot *cursor, s32 d);

#define TEXT_UNLIMITED ((s16)-1)

/* the fixed offsets into the string pool car_select_text (the pool of the overlay's constant strings) */
#define TEXT_ALL_CONFIRMED   0x1B0
#define TEXT_CAR_NAME_WIDTH  0x1C4
#define TEXT_CAR_NAME_WIDTH2 0x1D4

/* the offsets of the language strings (byte offsets into lang_text.strs) the boxes are sized from */
#define LANG_WAITING_ONE_ALL 0x25C
#define LANG_WAITING_MANY    0x7C
#define LANG_SLOT_EMPTY_B    0x384
#define LANG_SLOT_EMPTY_A    0x380

#define OPTION_SOUND_ROW  68      /* the sound option's table inside car_tex_index */
#define OPTION_MODEL_ROW  136     /* the model-type option's table inside car_tex_index */
#define OPTION_CURRENT    13      /* the chosen values follow the 13 defaults */

static const u8 *lang_str(u32 off)
{
    return lang_table_string(lang_text.strs, off);
}

static s32 text_w(const u8 *s)
{
    return pp_text_width(s, TEXT_UNLIMITED);
}

/* profile_colour_get: the car colour of the mode block the profile's mode byte picks (the block of mode 6, 4 or 5, else the race block), a byte 2 into it */
static u8 profile_colour(const ProfileRef *handle)
{
    const ProfileBlock *data = pb_data(handle->slot);

    switch (data->mode) {
    case 6:
        return data->b6[2];
    case 4:
        return data->b4[2];
    case 5:
        return data->b5[2];
    default:
        return data->a[2];
    }
}

static ProfileRef *profile_of(s32 p)
{
    return (ProfileRef *)ARRAY_AT(players, p).profile;
}

/* a confirmed player's box: the view position of the anchor car_confirm_anchor, the width: the text "all confirmed" when every other player is confirmed, else the wider of
 * lang string 0x25C and (one player waiting) his profile name / (more) lang string 0x7C; the box around it; then fe_car_rows_update. */
static void confirmed_box(s32 p)
{
    f32 pos[3];
    s16 xy[2];
    s32 width, top_y, height, center_x, line_height, q;
    s32 waiting = 0;
    s32 waiting_player = 0;
    s32 humans;

    pos[0] = car_confirm_anchor[0];
    pos[1] = car_confirm_anchor[1];
    pos[2] = car_confirm_anchor[2];
    pp_font_size_set(nplayers == 1 ? 0xD : 0xC);
    title_pos_calc(p, pos, ARRAY_AT(views, p).orientation, NULL, xy);
    center_x = xy[0];
    line_height = pp_text_line_height();
    top_y = (s16)(xy[1] - line_height);
    humans = num_humans;
    for (q = 0; q < humans; q++) {
        if (q == p || ARRAY_AT(car_confirmed, q) != 0)
            continue;
        waiting_player = q;
        waiting++;
    }
    if (waiting == 0) {
        top_y = (s16)(top_y + pp_text_line_height());
        height = (s16)pp_text_line_height();
        width = (s16)text_w(&car_select_text[TEXT_ALL_CONFIRMED]);
    } else {
        width = (s16)text_w(lang_str(LANG_WAITING_ONE_ALL));
        height = (s16)(pp_text_line_height() << 1);
        if (waiting == 1) {
            const u8 *name = ARRAY_AT(players, waiting_player).profile->slot->name;

            if (!((u32)text_w(name) < (u32)width))
                width = (s16)text_w(name);
        } else {
            if (!((u32)text_w(lang_str(LANG_WAITING_MANY)) < (u32)width))
                width = (s16)text_w(lang_str(LANG_WAITING_MANY));
        }
    }
    top_y = (s16)(top_y - pp_text_line_height() / 2);
    pp_ui_box_move_record(ARRAY_AT(car_boxes, p).box, center_x - width / 2 - 4, top_y - 4, center_x + width / 2 + 4, top_y + height + 4);
    fe_car_rows_update((s32)(s8)p);
}

/* mode 2: the extra boxes k = 1 .. car_extra_slots (box != NULL) at the view position of (x, -z / 2, y) of car_select_screens[0].titles[0].pos; width: slot k empty ->
 * lang string 0x384 (0x380 when car_select_ghost_rows is set), else the wider of its car name (a member of its entry) and the two strings of the pool. */
static void mode2_boxes(void)
{
    s32 n = car_extra_slots + 1;
    s32 k;

    for (k = 1; k < n; k++) {
        f32 pos[3];
        s16 xy[2];
        s32 center_x, top_y, width, height;
        PakEntrySlot *slot;

        if (ARRAY_AT(car_boxes, k).box == NULL)
            continue;
        pos[1] = -car_select_screens[0].titles[0].pos[1] * 0.5f;
        pos[0] = car_select_screens[0].titles[0].pos[0];
        pos[2] = car_select_screens[0].titles[0].pos[2];
        title_pos_calc(k, pos, ARRAY_AT(views, k).orientation, NULL, xy);
        center_x = xy[0];
        top_y = xy[1];
        pp_font_size_set(0xC);
        slot = ARRAY_AT(ghost_binds, k).slot;
        if (slot == NULL) {
            if (car_select_ghost_rows == 0)
                width = (s16)text_w(lang_str(LANG_SLOT_EMPTY_B));
            else
                width = (s16)text_w(lang_str(LANG_SLOT_EMPTY_A));
            height = (s16)pp_text_line_height();
        } else {
            width = (s16)text_w(&slot->entry->name[0]);
            if (!((u32)text_w(&car_select_text[TEXT_CAR_NAME_WIDTH]) < (u32)width))
                width = (s16)text_w(&car_select_text[TEXT_CAR_NAME_WIDTH2]);
            height = (s16)(pp_text_line_height() << 1);
        }
        top_y = (s16)(top_y - pp_text_line_height() / 2);
        pp_ui_box_move_record(ARRAY_AT(car_boxes, k).box, center_x - width / 2 - 4, top_y - 4, center_x + width / 2 + 4, top_y + height + 4);
        n = car_extra_slots + 1;
    }
}

/* an option byte of player p (default table, chosen values from `current`) stepped by d, wrapping below 0 to lo_v and at >= lim to 0 (d = 0: the default),
 * then profile_car_part_set (profile, car, id, value) */
static void opt_plain(const s8 *defaults, s8 *current, s32 p, s32 d, s32 lo_v, s32 lim, u8 id)
{
    s32 car = ARRAY_AT(car_choice, p);
    s8 *slot = &current[13 * p + car];
    s32 v;

    if (d) {
        *slot = (s8)(*slot + d);
        v = *slot;
        if (v < 0) {
            *slot = (s8)lo_v;
            v = *slot;
        } else if (v >= lim) {
            *slot = 0;
            v = *slot;
        }
    } else {
        *slot = defaults[car];
        v = *slot;
    }
    pp_profile_car_part_set(profile_of(p), (u8)(car & 0xFF), id, (s8)v);
}

/* as opt_plain, the step repeated until the check (player, value) accepts */
static void opt_check(const s8 *defaults, s8 *current, s32 p, s32 d, s32 lo_v, s32 lim, s8 (*accepts)(s32, s32), u8 id)
{
    s32 car;
    s8 *slot;

    if (d) {
        do {
            slot = &current[13 * p + ARRAY_AT(car_choice, p)];
            *slot = (s8)(*slot + d);
            if (*slot < 0)
                *slot = (s8)lo_v;
            else if (*slot >= lim)
                *slot = 0;
        } while (accepts(p, *slot) == 0);
        car = ARRAY_AT(car_choice, p);
        slot = &current[13 * p + car];
    } else {
        car = ARRAY_AT(car_choice, p);
        slot = &current[13 * p + car];
        *slot = defaults[car];
    }
    pp_profile_car_part_set(profile_of(p), (u8)(car & 0xFF), id, *slot);
}

/* an f32 option (defaults [car], the chosen value of player p at 13 + 13 p + car) stepped by d x step, wrapping below lo to 1.5 and above hi to 0.75
 * (d = 0: the default); profile_car_part_set (profile, car, id, (s8)(v x 100 - 75)) */
static void opt_float(const f32 *defaults, f32 *current, s32 p, s32 d, f32 step, f32 lo, f32 hi, u8 id)
{
    s32 car = ARRAY_AT(car_choice, p);
    f32 *slot = &current[13 * p + car];
    f32 value;

    if (d) {
        f32 dd = (f32)d * step;

        *slot = *slot + dd;
        value = *slot;
        if (value < lo) {
            *slot = 1.5f;
            value = *slot;
        } else if (hi < value) {
            *slot = 0.75f;
            value = *slot;
        }
    } else {
        *slot = defaults[car];
        value = *slot;
    }
    pp_profile_car_part_set(profile_of(p), (u8)(car & 0xFF), id, (s8)pp_f2i_s32(value * 100.0f - 75.0f));
}

/* the colour option: 0..7 until the colour is unlocked (battle: odd colours skipped) */
static void option_colour(PlayerRec *rec, s32 p, s32 d, s32 *play_sound)
{
    s32 value;
    s8 *cur = &car_colour.current[13 * p];

    if (game_mode == 6) {
        *play_sound = 0;
        return;
    }
    if (d) {
        for (;;) {
            s8 *b;

            do {
                b = &cur[ARRAY_AT(car_choice, p)];
                *b = (s8)(*b + d);
                value = *b;
                if (value < 0) {
                    *b = 7;
                    value = *b;
                } else if (value >= 8) {
                    *b = 0;
                    value = *b;
                }
            } while (pp_unl_trans_unlocked(p, value) == 0);
            if (game_mode != 6)
                break;
            if (!(cur[ARRAY_AT(car_choice, p)] & 1))
                break;
        }
        value = cur[ARRAY_AT(car_choice, p)];
    } else {
        s32 car = ARRAY_AT(car_choice, p);
        s8 *b = &cur[car];

        *b = car_colour.defaults[car];
        value = *b;
    }
    rec->active = (u8)value;
    pp_profile_colour_set((ProfileRef *)rec->profile, (u8)(value & 0xFF));
}

/* the car option: the list index wraps over the list length until the car is unlocked; the car's colour byte and the colour table follow */
static void option_car(PlayerRec *rec, s32 p, s32 d)
{
    if (d) {
        s8 *pos = &car_list_pos[p];
        const s8 *list = &car_list[13 * p];
        s32 i;

        do {
            *pos = (s8)(*pos + d);
            i = *pos;
            if (i < 0) {
                *pos = (s8)(car_count[p] - 1);
                i = *pos;
            } else if (!(i < car_count[p])) {
                *pos = 0;
                i = *pos;
            }
        } while (pp_unl_car_unlocked(p, list[i]) == 0);
    }
    car_choice[p] = (s8)ARRAY_AT(car_list, 13 * p + car_list_pos[p]);
    if (game_mode == 6)
        rec->active = 6;
    else
        rec->active = profile_colour((ProfileRef *)rec->profile);
    {
        s32 k;
        u8 c = rec->active;

        for (k = 0; k < 13; k++)
            car_colour.current[13 * p + k] = (s8)c;
    }
    fe_car_rows_build(p);
    car_stats_dirty[p] = 1;
}

/* the paint-shop transmission-style option 0..1 (0..2 in mode 4) */
static void option_param(s32 p, s32 d)
{
    s32 car = ARRAY_AT(car_choice, p);
    s8 *b = &car_param_idx.v[OPTION_CURRENT + 13 * p + car];
    s32 value;

    if (d) {
        s32 mode = game_mode;

        *b = (s8)(*b + d);
        value = *b;
        if (value < 0) {
            *b = (s8)(mode == 4 ? 2 : 1);
            value = *b;
        } else if ((mode == 4 ? 2 : 1) < value) {
            *b = 0;
            value = *b;
        }
    } else {
        *b = car_param_idx.v[car];
        value = *b;
    }
    pp_profile_car_part_set(profile_of(p), (u8)(car & 0xFF), 4, (s8)value);
}

/* team 0..3, stepped again while every other player has the same team.
 * NEW (online): with no other player in the car select the step is taken once. The original shows this row only in BATTLE, which its
 * SELECT MODE offers with two players or more, so some other player always ends the loop; the ONLINE screens open the battle car select
 * for the one local player (game/boot/boot_online.c car_change_open, num_humans 1), where the original's loop never ends (the page hangs). */
static void option_team(s32 p, s32 d)
{
    s8 *t = &team_table[p];
    s32 humans, same, q;

    if (!d) {
        *t = (s8)p;
        return;
    }
    humans = num_humans;
    same = 1;
    do {
        s32 value;

        *t = (s8)(*t + d);
        value = *t;
        if (value < 0)
            *t = 3;
        else if (!(value < 4))
            *t = 0;
        for (q = 0; q < humans; q++)
            if (q != p && ARRAY_AT(team_table, q) != *t)
                same = 0;
    } while (same == 1 && humans > 1);
}

/* the engine-sound option 0..9: the old sound is freed, the new one (sound 0x1A + value) started */
static void option_sound(PlayerRec *rec, s32 p, s32 d, s32 *play_sound)
{
    s32 car = ARRAY_AT(car_choice, p);
    s8 *cur = &car_tex_index[OPTION_SOUND_ROW + OPTION_CURRENT + 13 * p];
    s32 h;

    *play_sound = 0;
    if (d) {
        s32 w;

        cur[car] = (s8)(cur[car] + d);
        w = cur[car];
        if (w < 0)
            cur[car] = 9;
        else if (!(w < 10))
            cur[car] = 0;
    } else {
        cur[car] = car_tex_index[OPTION_SOUND_ROW + car];
    }
    snd_free(ARRAY_AT(car_part_sound, p));
    h = (s32)snd_play((u32)(cur[ARRAY_AT(car_choice, p)] + 0x1A), 0, 1, 0);
    car = ARRAY_AT(car_choice, p);
    ARRAY_AT(car_part_sound, p) = h;
    pp_profile_car_part_set((ProfileRef *)rec->profile, (u8)(car & 0xFF), 9, cur[car]);
}

/* the part-texture option 0..10 */
static void option_texture(s32 p, s32 d)
{
    s32 car = ARRAY_AT(car_choice, p);
    s16 *b = &ARRAY_AT(car_select_part_texture, p);
    s32 value;

    if (d) {
        *b = (s16)(*b + d);
        value = *b;
        if (value < 0) {
            *b = 10;
            value = *b;
        } else if (value >= 11) {
            *b = 0;
            value = *b;
        }
    } else {
        *b = 0;
        value = *b;
    }
    car_part_texture_set((s16)car, (s16)p, (s16)value);
}

/* a ghost list cursor (kind 16..18: ghost_binds[1..3]) stepped by d */
static void option_ghost(s32 kind, s32 d)
{
    GhostBind *cursor = &ARRAY_AT(ghost_binds, kind - 15);

    cursor->slot = fe_car_ghost_next(cursor->slot, (s32)(s8)d);
}

/* a player still choosing: his box, A / B confirms (the race-entry record slots[p]: flags 0xA0, car, the colour bytes: team colour in battle (mode 6, no paint-shop value),
 * else the car's colour bytes; frame counter cleared); up / down (sound 0x28 / 0x27) move the cursor row wrapping over the row count; left / right (d = -1 / +1; 0x80 alone:
 * d = 0) step the row's option by its kind unless the input is not armed (sound 0x2A); then the visible window, the car shown (profile_car_set when it changed), the mode-2
 * boxes, fe_car_rows_update and fe_car_stat_factors. */
static void player_input(s32 p, s32 *play_sound)
{
    PlayerRec *rec = &ARRAY_AT(players, p);
    u32 e, v;
    s32 shown;
    s32 armed_path = 1;

    pp_ui_box_move_record(ARRAY_AT(car_boxes, p).box, -20, 0, -10, 10);
    e = rec->edge;
    if (e & 3) {
        SlotStatus *slot = &ARRAY_AT(slots, p);
        s32 car;

        pp_menu_input_sound_play((s32)e);
        ARRAY_AT(car_confirmed, p) = 1;
        slot->flags_6_ = 0xA0;
        car = ARRAY_AT(car_choice, p);
        slot->model = (u8)car;
        if (game_mode == 6 && cheats.battle_paint_shop_value == 0) {
            u8 c = ARRAY_AT(rgb_four, ARRAY_AT(team_table, p));

            slot->car_type = c;
            slot->tune_3_ = c;
            slot->variant_4_ = c;
        } else {
            s32 o = 13 * p + car;

            slot->car_type = (u8)ARRAY_AT(car_tex_index, OPTION_MODEL_ROW + OPTION_CURRENT + o);
            slot->tune_3_ = (u8)ARRAY_AT(car_tune_idx, OPTION_CURRENT + o);
            slot->variant_4_ = (u8)ARRAY_AT(car_variant_idx, OPTION_CURRENT + o);
        }
        car_confirm_frames = 0;
    }
    v = rec->repeat;
    if (v & 0x400) {
        s32 r;

        snd_play(0x28, 0, 1, 0);
        r = ARRAY_AT(car_row_cursor, p) - 1;
        ARRAY_AT(car_row_cursor, p) = r;
        if (r < 0)
            ARRAY_AT(car_row_cursor, p) = ARRAY_AT(car_row_count, p) - 1;
    } else if (v & 0x800) {
        s32 r;

        snd_play(0x27, 0, 1, 0);
        r = ARRAY_AT(car_row_cursor, p) + 1;
        ARRAY_AT(car_row_cursor, p) = r;
        if (!(r < ARRAY_AT(car_row_count, p)))
            ARRAY_AT(car_row_cursor, p) = 0;
    } else if (v & 0x3080) {
        s32 d = (v & 0x1000) ? -1 : (v & 0x2000) ? 1 : 0;

        if (ARRAY_AT(car_input_armed, p) == 0 || (d == 0 && ARRAY_AT(car_repeat_armed, p) == 0)) {
            snd_play(0x2A, 0, 1, 0);
            shown = ARRAY_AT(car_choice, p);
            armed_path = 0;
        } else {
            u32 kind = ARRAY_AT(car_rows, p).kind[ARRAY_AT(car_row_cursor, p)];

            switch (kind < 19 ? kind : 19) {
            case 0:
                option_car(rec, p, d);
                break;
            case 1:
                option_colour(rec, p, d, play_sound);
                break;
            case 2:
                opt_plain(car_trans.defaults, car_trans.current, p, d, 2, 3, 0);
                break;
            case 3:
                opt_check(car_engine.defaults, car_engine.current, p, d, 8, 9, pp_unl_engine_unlocked, 1);
                break;
            case 4:
                opt_check(car_tire.defaults, car_tire.current, p, d, 4, 5, pp_unl_tire_unlocked, 2);
                break;
            case 5:
                opt_check(car_frame.defaults, car_frame.current, p, d, 5, 6, pp_unl_frame_unlocked, 3);
                break;
            case 6:
                option_param(p, d);
                break;
            case 7:
                opt_plain(&car_tex_index[OPTION_MODEL_ROW], &car_tex_index[OPTION_MODEL_ROW + OPTION_CURRENT], p, d, 0x1F, 0x20, 5);
                break;
            case 8:
                opt_plain(car_tune_idx, &car_tune_idx[OPTION_CURRENT], p, d, 0x1F, 0x20, 6);
                break;
            case 9:
                opt_plain(car_variant_idx, &car_variant_idx[OPTION_CURRENT], p, d, 0x1F, 0x20, 7);
                break;
            case 10:
                option_team(p, d);
                break;
            case 11:
                opt_plain(car_tex_index, &car_tex_index[OPTION_CURRENT], p, d, 0x14, 0x15, 8);
                break;
            case 12:
                option_sound(rec, p, d, play_sound);
                break;
            case 13:
                opt_float(wheel_scale_front, &wheel_scale_front[OPTION_CURRENT], p, d, wheel_limits_front.step, wheel_limits_front.low,
                          wheel_limits_front.high, 0xA);
                break;
            case 14:
                opt_float(wheel_scale_rear, &wheel_scale_rear[OPTION_CURRENT], p, d, wheel_limits_rear.step, wheel_limits_rear.low, 1.5f, 0xB);
                break;
            case 15:
                option_texture(p, d);
                break;
            case 16:
            case 17:
            case 18:
                option_ghost((s32)kind, d);
                break;
            default:
                break;
            }
            if (*play_sound != 0)
                menu_input_sound_leftright((s32)rec->repeat);
        }
    }
    if (armed_path) {
        s32 r1 = ARRAY_AT(car_row_cursor, p) - 1, top = ARRAY_AT(car_select_top_row, p), cnt = ARRAY_AT(car_row_count, p);

        shown = ARRAY_AT(car_choice, p);
        if (r1 < top) {
            ARRAY_AT(car_select_top_row, p) = r1;
            top = r1;
        }
        if (top < r1) {
            ARRAY_AT(car_select_top_row, p) = r1;
            top = r1;
        }
        if (cnt - 3 < top) {
            ARRAY_AT(car_select_top_row, p) = cnt - 3;
            top = cnt - 3;
        }
        if (!(top > 0))
            ARRAY_AT(car_select_top_row, p) = 1;
        ARRAY_AT(car_input_armed, p) = 1;
    }
    {
        s32 slot_car = ARRAY_AT(car_select_slot_car, p);

        if (slot_car != shown) {
            if (slot_car >= 0) {
                pp_profile_car_set(profile_of(p), (u8)(shown & 0xFF));
                shown = ARRAY_AT(car_choice, p);
            }
            ARRAY_AT(car_select_slot_car, p) = (s16)shown;
        }
    }
    if (game_mode == 2)
        mode2_boxes();
    fe_car_rows_update((s32)(s8)p);
    fe_car_stat_factors(p);
}

/* the car select (state 0x100).
 * The slot table base car_slot_base = the ghost slot table (+ 3 slots x (venue + 6 if hhigh) in attract). Entry: a state change while the screen runs (gstate_latch != 1
 * and != the current state): fe_car_ghosts, request 0x40000, return; else gstate_latch = 1. Slots 1..3 (ghost_binds[k]) keep their entry only while it is still in the list
 * ghost_refs_b (with a note the pak check accepts) or is one of the three base slots; else NULL. Set-up while car_select_open == 0; per-frame fe_car_frame. A player whose
 * pak is gone -> leave, state 0x20; the abort flag -> leave, state 4 (both clear the frame counter). Frame counter + 1. Per player (not every one confirmed yet): START
 * un-confirms a confirmed player, else sound 0x26, leave, back to SELECT TRACK (0x80). A confirmed player gets his box (confirmed_box), the others player_input().
 * Then car_all_confirmed = every player confirmed; when it is and the counter reached 10: speed_mode0_wrapper (0.0, 3.0), request 0x40000 (the race), leave, mode 3:
 * circuit_session_rebuild; mode 2: the images of every list entry released, the slots 1..car_extra_slots compacted twice (an empty slot takes the next one's entry);
 * controls_map_apply (0). */
void fe_car_screen(void)
{
    s32 play_sound = 1;
    u32 latch;
    s32 k, p, npl, q;

    if (expansion_pak == 0) {
        car_slot_base = ghost_slots.slot_table->recs;
    } else {
        s32 bank = hhigh != 0 ? 6 : 0;
        s32 first = (bank + track_index) * 3;
        GhostSlotTable *table = ghost_slots.slot_table;

        /* The table holds the three slots of the race venues (40 records, both banks). The stunt and battle arenas have none: there the original
         * computes the address past the table's heap block, which only the identity test below compares (and which no slot or list entry can
         * equal: no entry lies there); the ghost lists that read the slots run in mode 2 only, on race venues. */
        car_slot_base = ghost_slot_table_at(table, first);
    }
    latch = gstate_latch;
    if (latch != 1) {
        if (gstate != latch) {
            fe_car_ghosts();
            pp_set_next_game_state(0x40000);
            return;
        }
        gstate_latch = 1;
    }
    for (k = 1; k < 4; k++) {
        GhostBind *bind = &ghost_binds[k];
        PakEntrySlot *cand = ghost_refs_b.first;

        while (cand != NULL) {
            PakEntry *n = cand->entry;
            PakNoteHandle *note = n->note;
            PakEntrySlot *after = n->next;

            if ((note == NULL || pp_pak_enabled_get(note->note->port) != 0) && cand == bind->slot)
                break;
            cand = after;
        }
        if (cand == NULL && car_slot_base != NULL) {
            PakEntrySlot *base = car_slot_base;
            PakEntrySlot *cur = bind->slot;
            s32 j;

            for (j = 0; j < 3; j++)
                if (&base[j] == cur) {
                    cand = cur;
                    break;
                }
        }
        bind->slot = cand;
    }
    if (car_select_open == 0)
        fe_car_setup();
    fe_car_frame();
    for (p = 0; p < num_humans; p++) {
        PakNoteHandle *note = ARRAY_AT(players, p).profile->slot->note;

        if (note == NULL)
            continue;
        if (pp_pak_present_get(note->note->port) != 0) {
            fe_car_leave();
            pp_set_next_game_state(0x20);
            car_confirm_frames = 0;
            return;
        }
    }
    if (abort_flag != 0) {
        fe_car_leave();
        pp_set_next_game_state(4);
        car_confirm_frames = 0;
        return;
    }
    car_confirm_frames = car_confirm_frames + 1;
    npl = num_humans;
    for (p = 0; p < npl; p = (s16)(p + 1)) {
        if (car_all_confirmed == 0 && (ARRAY_AT(players, p).edge & 4)) {
            if (ARRAY_AT(car_confirmed, p) == 1) {
                ARRAY_AT(car_confirmed, p) = 0;
            } else {
                snd_play(0x26, 0, 1, 0);
                fe_car_leave();
                pp_set_next_game_state(0x80);
                car_confirm_frames = 0;
                return;
            }
        }
        if (ARRAY_AT(car_confirmed, p) != 0)
            confirmed_box(p);
        else
            player_input(p, &play_sound);
        npl = num_humans;
    }
    car_all_confirmed = 1;
    for (q = 0; q < npl; q++)
        if (car_confirmed[q] == 0)
            car_all_confirmed = 0;
    if (car_all_confirmed == 0)
        return;
    if (car_confirm_frames < 10)
        return;
    pp_speed_mode0_wrapper(0.0f, 3.0f);
    pp_set_next_game_state(0x40000);
    fe_car_leave();
    if (game_mode == 3)
        circuit_session_rebuild();
    if (game_mode == 2) {
        PakEntrySlot *entry;
        s32 n, pass;

        for (entry = ghost_refs_b.first; entry != NULL; entry = entry->entry->next)
            pp_ghost_entry_images_release(entry);
        n = car_extra_slots;
        for (pass = 0; pass < 2; pass++)
            for (k = 1; k < n; k++) {
                PakEntrySlot *next;

                if (ghost_binds[k].slot != NULL)
                    continue;
                next = ARRAY_AT(ghost_binds, k + 1).slot;
                ARRAY_AT(ghost_binds, k + 1).slot = NULL;
                ghost_binds[k].slot = next;
            }
    }
    pp_controls_map_apply(0);
}
