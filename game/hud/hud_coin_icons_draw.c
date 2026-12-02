/*
 * hud_coin_icons_draw — draws the two spinning coin icons and their counts for each player.
 *
 * For each of the nplayers players, two icons: the first time it creates a scene node for the icon model, then scales and spins it (hud_icon_angle),
 * places it at the player's HUD anchor and renders it. When the coin display is on (options.coin_display) and the player is not finished it shows
 * the node and prints the coin count (player_coin_count) twice, shadow first, otherwise hides it. Text is drawn under the ghost_port_status[4] lock
 * with font 10 (one player) or 12.
 *
 * The icons are hud_coin_icon[player * 2 + k] (the scene-node handle and the Xform the node is drawn with); the anchor of an icon is the entry
 * (players - 1) * 4 + player of coin_pos (battle_coin_pos in the battle mode, game mode 4); the camera record of a player is views[player]; the two
 * resource names are coin_icon_names[k].name (handed on to res_record_find_by_name); the screen point and the count text are locals; the profile of a
 * player's coin count is the chain profile_view_of makes from the player's handle.
 *
 * ROM: 0x800B7A40 (1464 bytes)
 */
#include "native/types.h"
#include "native/host.h"
#include "native/array_bounds.h"
#include "native/array_idx.h"
#include "native/profile_view.h"
#include "render/rdl_text.h"
#include "race/race_seats.h"
void pp_text_draw(s16 x, s16 y, const u8 *object);
void pp_text_color_set(s32 mode);
void scene_node_show(s32 node, s32 mode, u32 views);
void scene_node_hide(s32 node, s32 mode, u32 views);
s32 scene_node_create(s32 id, Xform *object, s16 parent, s32 flags);                  /* render/scene_node_create.c (typed interface of the hub contract) */
s32 pp_res_record_find_by_name(const u8 *name, s8 first, s8 last, s8 complain);        /* frontend/res_record_find_by_name.c */
void view_screen_point_unproject(s32 view, const s16 *screen, const View *cam, f32 depth, f32 *out);   /* render/view_screen_point_unproject.c */
u8 player_coin_count(s32 index, s32 lane, const ProfileOwner *owner);                  /* race/player_coin_count.c */
s32 pp_text_font_set(s32 selection);
void pp_text_depth_set(f32 value);
void mat3_rotate_y(f32 angle, f32 (*uv)[3]);
void mat3_scale(const f32 (*src)[3], f32 (*dst)[3], f32 scale);

s32 pp_text_sprintf(u8 *dst, const u8 *fmt, const RdlArg *args);

#define TEXT_FMT_COIN_COUNT 0x90        /* offset in hud_text of the coin count format */

/* the profile chain of a player's coin count: the player's profile handle, or the default car of its selector (byte 1 of the first word of the record) */
static const ProfileOwner *coin_owner(ProfileView *view, s32 p)
{
    const PlayerRec *player = &ARRAY_AT(players, p);
    const ProfileRef *handle = player->profile ? player->profile : &default_car[ARRAY_IDX(((u32)player->car >> 16) & 0xFFu, 4)];

    return profile_view_of(view, handle);
}

static const SpeedoSlot *anchor_of(s32 players, s32 p)
{
    s32 entry = (players - 1) * 4 + p;

    return game_mode == 4 ? &ARRAY_AT(battle_coin_pos, entry) : &ARRAY_AT(coin_pos, entry);
}
static s32 step_y(s32 n) { return n == 1 ? 15 : n == 2 ? 12 : 8; }

s32 pp_hud_coin_icons_draw(s32 arg0)
{
    s16 xy[2];
    u8 text[8];
    s32 p, k;

    (void)arg0;
    memset(xy, 0, sizeof xy);
    memset(text, 0, sizeof text);
    pp_text_depth_set(0.0f);
    text_mutex_take();
    pp_text_font_set(nplayers == 1 ? 10 : 12);
    text_mutex_give();
    justify = 0;
    justify_v = 1;
    if (nplayers > 0) {
        f32 scale_default = hud_icons.scale_default, scale_split = hud_icons.scale_mode_1_2;

        for (p = 0; p < nplayers; p++) {
            const View *view = &ARRAY_AT(views, p);

            for (k = 0; k < 2; k++) {
                CoinIcon *icon = &ARRAY_AT(hud_coin_icon, p * 2 + k);
                f32 sc;
                const SpeedoSlot *slot;

                if (icon->handle == -1) {
                    s32 node;

                    /* the resource name: the string of the program data the table holds */
                    node = pp_res_record_find_by_name((const u8 *)ARRAY_AT(coin_icon_names, k).name, 0, (s8)(lang.language - 1), 1);
                    node = scene_node_create(node, &icon->xf, -1, 0);
                    icon->handle = (s16)node;
                    scene_node_hide((u32)(s32)icon->handle, 1, 15);
                    ARRAY_AT(models, icon->handle).scaleB = 10.0f;
                }
                sc = num_humans == 1 || num_humans == 2 ? scale_split : scale_default;
                mat3_scale((const f32 (*)[3])(view), (f32 (*)[3])(&icon->xf), sc);
                mat3_rotate_y(hud_icon_angle, (f32 (*)[3])(&icon->xf));
                slot = anchor_of(nplayers, p);
                xy[0] = (s16)(u16)slot->x;
                xy[1] = (s16)(u16)((u32)step_y(nplayers) * (u32)k + (u32)slot->y);
                view_screen_point_unproject(p, xy, view, 2.0f, &icon->xf.pos_x);
                /* a spectator's watched drone has no player's coins (race_seats.h race_view_has_driver) */
                if (options.coin_display != 0 && race_view_has_driver(p) && ARRAY_AT(game_car, race_view_car(p)).place_locked != 1) {
                    s32 x, y;

                    scene_node_show((u32)(s32)icon->handle, 0, ARRAY_AT(player_view_mask, p));
                    slot = anchor_of(nplayers, p);
                    x = (s16)((nplayers == 1 ? 12 : 8) + slot->x);
                    y = (s16)((u32)step_y(nplayers) * (u32)k + (u32)slot->y);
                    ProfileView profile;
                    const RdlArg count_args[] = { { 'i', { .i = (s32)player_coin_count(race_view_player(p), k + 1, coin_owner(&profile, race_view_player(p))) } }, { 0, { .i = 0 } } };

                    pp_text_sprintf(text, &hud_text[TEXT_FMT_COIN_COUNT], count_args);
                    pp_text_color_set(0);
                    pp_text_draw((s16)((s32)(s16)(x + 1)), (s16)((s32)(s16)(y + 1)), text);
                    pp_text_color_set(1);
                    pp_text_draw((s16)(x), (s16)(y), text);
                } else {
                    scene_node_hide((u32)(s32)icon->handle, 1, 15);
                }
            }
        }
        justify = 0;
    }
    justify_v = 3;
    pp_text_depth_set(-1.0f);
    return 1;
}
