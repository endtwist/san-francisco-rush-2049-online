/*
 * battle_hud2 — battle and stunt HUD: health bar, status and weapon icons, stunt box.
 *
 * battle_healthbar is a HUD-object callback that draws a player's health bar in colours by remaining health (above 0.8 green, 0.6 green to yellow, 0.4 yellow, below
 * that red ramp). battle_status_icons and battle_weapon_icons place a 3-D icon per viewport for the player's status and weapon. battle_icons draws the battle icons
 * per frame (and the stunt trick icons in stunt mode). battle_stunt_hud draws the stunt-mode box: the combo and bonus text, the score and the wings bonus.
 *
 * ROM: 0x80392FE4 (1332 bytes)  battle_healthbar
 * ROM: 0x80391650 (532 bytes)  battle_status_icons
 * ROM: 0x80391864 (668 bytes)  battle_weapon_icons
 * ROM: 0x80391B00 (2380 bytes)  battle_icons
 * ROM: 0x80392894 (1872 bytes)  battle_stunt_hud
 *
 * Native: the icon slots are HudIcon / CoinIcon / StuntIcon records (their transforms are the scene nodes' transforms, the position of the transform the point the icon
 * is drawn at by view_screen_point_unproject); the layouts are the position tables of the model. The two stack words the ROM's status and weapon icon functions
 * carry from one call to the next (read before they are written, written back at the end) are carried.status_kind and carried.weapon_icon.
 */
#include "battle.h"
#include "race/race_seats.h"
#include "native/view_pass.h"

#define ROWS(m) ((f32 (*)[3])(m))
#define TEXT_SIZE 64

static void stunt_board_draw(void);   /* NEW (online): the stunt leaderboard, stunt_board.c */

/* the kind of status icon (0 none, 1 armour, 2 shield) the last viewport showed, and the weapon icon id of the last weapon icon built (the ROM keeps both in a stack
 * word that survives between calls) */
static struct {
    s32 status_kind;
    s32 weapon_icon;
    s32 stunt_types_shown[4];   /* NEW (online): per view, the bonus banners shown of the combo's new trick types (stunt_scores[].new_types) */
} carried;

/* NEW (online, race/view_state.h): the values the icons carry from one frame to the next */
void battle_hud_carried_region(const void **p, size_t *n)
{
    *p = &carried;
    *n = sizeof carried;
}

static const char *const status_icon_names[3] = { "", "WEPICON_INVSG1", "WEPICON_SHLDG1" };
static const char *const team_coin_names[4] = { "BCOIN_BLUEG1", "BCOIN_REDG1", "BCOIN_YELLOWG1", "BCOIN_GREENG1" };
static const char *const stunt_icon_names[10] = {
    "STNT_FLIP_B", "STNT_FLIP_F", "STNT_ROLL_L", "STNT_ROLL_R", "STNT_HELI", "STNT_MULTI", "STNT_2WHL_S", "STNT_2WHL_B", "STNT_2WHL_F", "STNT_AIR"
};

/* the resource id of a named resource in the battle's bank */
static s32 res_lookup(const char *name)
{
    return pp_res_record_find_by_name((const u8 *)name, 0, (s8)(lang.language - 1), 1);
}

/* a "%i" formatted into buf */
static void format_int(u8 *buf, s32 value)
{
    const RdlArg args[] = { RDL_I(value), RDL_END };

    pp_text_sprintf(buf, (const u8 *)"%i", args);
}

/* Battle health bar: HUD-object callback. The object's animation id: bits 4..7 player, bits 0..3 kind. A player beyond the active count: the callback is cleared and the
 * object hidden (its result returned). Otherwise the bar is centred on the layout of the player (rows by viewport count); kind 0 sets bit 0 of the flags of the sprite
 * slot of the object; any other kind sizes the bar by health / 800 and picks the colour pair (bright, dark): > 0.8 green, > 0.6 green->yellow ramp, > 0.4 yellow,
 * > 0.2 yellow->red ramp, else red; the player's health bar record takes the pair and the object its image. Then the object is refreshed; returns 1. */
s32 battle_healthbar(Blit *obj)
{
    u32 w2c = obj->anim_id;
    s32 p = (s32)((w2c & 0xF0u) >> 4);
    s32 kind = (s32)(w2c & 0xFu);
    s32 x, y, w, h;
    f32 frac;

    if (!(p < race_local_humans())) {   /* a health bar per view on this machine (race_seats.h) */
        obj->anim_func = NULL;
        return pp_blit_hide_set(obj, 1);
    }
    x = ARRAY_AT(ARRAY_AT(battle_health_pos, nplayers - 1).x, p);
    w = obj->width;
    frac = (f32)BATTLE_PLAYER(race_view_car(p))->pl_health / 800.0f;   /* the view's car (race_seats.h view seat) */
    h = obj->height;
    obj->x = (s16)(x - w / 2);
    y = ARRAY_AT(ARRAY_AT(battle_health_pos, nplayers - 1).y, p);
    obj->y = (s16)(y - h / 2);
    if (kind == 0) {
        ui_sprites_t *sprite = &ARRAY_AT(ui_sprites, obj->render_slot);

        sprite->flags = (u8)(sprite->flags | 1u);
    } else {
        HealthColor *col = &ARRAY_AT(health_color, p);

        obj->x = (s16)(obj->x + 8);
        obj->left = 8;
        obj->right = (s16)pp_f2i_s32((f32)(w - 0x11) * frac + 8.0f);
        if (0.8f < frac) {
            col->bright[0] = 0; col->bright[1] = 0xE0; col->bright[2] = 0;
            col->dark[0] = 0; col->dark[1] = 0x70; col->dark[2] = 0;
        } else if (0.6f < frac) {
            f32 t = (0.8f - frac) * 5.0f;

            col->bright[0] = (u8)pp_f2i_u32(t * 224.0f); col->bright[1] = 0xE0; col->bright[2] = 0;
            col->dark[0] = (u8)pp_f2i_u32(t * 112.0f); col->dark[1] = 0x70; col->dark[2] = 0;
        } else if (0.4f < frac) {
            col->bright[0] = 0xE0; col->bright[1] = 0xE0; col->bright[2] = 0;
            col->dark[0] = 0x70; col->dark[1] = 0x70; col->dark[2] = 0;
        } else {
            f32 c02 = 0.2f;

            if (c02 < frac) {
                f32 t = (frac - c02) * 5.0f;

                col->bright[0] = 0xE0; col->bright[1] = (u8)pp_f2i_u32(t * 224.0f); col->bright[2] = 0;
                col->dark[0] = 0x70; col->dark[1] = (u8)pp_f2i_u32(t * 112.0f); col->dark[2] = 0;
            } else {
                col->bright[0] = 0xE0; col->bright[1] = 0; col->bright[2] = 0;
                col->dark[0] = 0x70; col->dark[1] = 0; col->dark[2] = 0;
            }
        }
        {
            HealthBar *bar = &ARRAY_AT(health_bar, p);

            bar->palette.colors = col->bright;
            obj->image = &bar->palette;    /* the blit's image: the bar's palette record, whose colours are the player's colour pair */
        }
    }
    pp_UpdateBlit(obj);
    return 1;
}

/* the icon slot's node released and cleared */
static void release_icon(s16 *handle)
{
    if (*handle != -1) {
        scene_node_release_one(*handle);
        *handle = -1;
    }
}

/* the node of an icon shown to viewport v only: hidden from all then shown through the viewport's mask, its scale set */
static void icon_node_setup(s32 node, s32 v, f32 scale)
{
    ARRAY_AT(models, node).scaleB = scale;
    scene_node_hide(node, 1, 0xF);
    scene_node_show(node, 0, ARRAY_AT(view_mask, v));
}

/* Battle status icon per viewport v (slot battle_status_icon[v]): the kind from the player's status word: 0 -> 0, bit 0 -> 1, bit 1 -> 2, any other nonzero value keeps the
 * previous viewport's kind (for viewport 0 the kind the last call ended with). On a kind change the old node is released; a nonzero kind without a node creates one from the
 * name table. Every viewport: the node's matrix is the view's scaled by 0.025, turned about y by the HUD angle, and its position the unprojected layout point. Returns 1. */
s32 battle_status_icons(void)
{
    s32 v;
    s32 kind;
    f32 scale;

    if (nplayers <= 0)
        return 1;
    scale = 0.025f;
    kind = carried.status_kind;
    for (v = 0; v < nplayers; v++) {
        HudIcon *slot = &ARRAY_AT(battle_status_icon, v);
        View *cam = &ARRAY_AT(views, v);
        u32 st = BATTLE_PLAYER(race_view_car(v))->pl_flags;
        s32 shown;
        s16 point[2];

        if (st == 0)
            kind = 0;
        else if (st & 1)
            kind = 1;
        else if (st & 2)
            kind = 2;
        shown = slot->kind;
        if (kind != shown) {
            release_icon(&slot->handle);
            slot->kind = (s16)kind;
            shown = slot->kind;
        }
        if (shown != 0 && slot->handle == -1) {
            s32 res = res_lookup(ARRAY_AT(status_icon_names, shown));

            slot->handle = (s16)battle_scene_create((u32)res, &slot->xf, -1, 0);
            icon_node_setup(slot->handle, v, 1.5f);
        }
        mat3_scale((const f32 (*)[3])cam->orientation, ROWS(slot->xf.m), scale);
        mat3_rotate_y(hud_icon_angle, ROWS(slot->xf.m));
        point[0] = (s16)ARRAY_AT(status_icon_pos, nplayers - 1).x[v];
        point[1] = (s16)ARRAY_AT(status_icon_pos, nplayers - 1).y[v];
        view_screen_point_unproject(v, point, cam, 2.0f, &slot->xf.pos_x);
    }
    carried.status_kind = kind;
    return 1;
}

/* Weapon icon per viewport v (slot battle_weapon_icon[v]) follows the player's held kind. Kind 8 (none) shows nothing. Creating: the sprite id of the weapon icon table
 * entry 0xD8 + kind for kinds 0..7 (for a kind >= 9 the previous icon id is kept; for viewport 0 the one the last call ended with), white, scale 1.5. Kind 7 uses the scale
 * 0.175 and the draw depth 5.75, others 0.069 and 2.0. Returns 1. */
s32 battle_weapon_icons(void)
{
    s32 v;
    s32 icon;
    f32 small_scale;
    f32 ring_scale;

    if (nplayers <= 0)
        return 1;
    small_scale = 0.069f;
    ring_scale = 0.175f;
    icon = carried.weapon_icon;
    for (v = 0; v < nplayers; v++) {
        CarData *pl = BATTLE_PLAYER(race_view_car(v));
        HudIcon *slot = &ARRAY_AT(battle_weapon_icon, v);
        View *cam = &ARRAY_AT(views, v);
        s32 kind = pl->pl_weapon;
        s32 shown = slot->kind;
        s16 point[2];

        if (kind != shown) {
            if (slot->handle != -1) {
                release_icon(&slot->handle);
                kind = pl->pl_weapon;
            }
            slot->kind = (s16)kind;
            shown = slot->kind;
        }
        if (shown != 8) {
            if (slot->handle == -1) {
                u32 white = 0xFFFFFFFFu;

                if ((u32)shown < 8u)
                    icon = 0xD8 + shown;
                slot->handle = (s16)battle_scene_create(ARRAY_AT(texframes, icon).res_id, &slot->xf, -1, 0x42000);
                scene_node_color_set(slot->handle, &white);
                icon_node_setup(slot->handle, v, 1.5f);
                shown = slot->kind;
            }
        }
        mat3_scale((const f32 (*)[3])cam->orientation, ROWS(slot->xf.m), shown == 7 ? ring_scale : small_scale);
        mat3_rotate_y(hud_icon_angle, ROWS(slot->xf.m));
        point[0] = (s16)ARRAY_AT(ammo_pos, nplayers - 1).x[v];
        point[1] = (s16)ARRAY_AT(ammo_pos, nplayers - 1).y[v];
        view_screen_point_unproject(v, point, cam, slot->kind == 7 ? 5.75f : 2.0f, &slot->xf.pos_x);
    }
    carried.weapon_icon = icon;
    return 1;
}

/* the new stunt icon of trick k in a free slot (index slot) of player p's ring: its node, kind, timer and the screen points it moves between; the older icons below it are
 * moved up by their current points */
static void stunt_icon_spawn(StuntIconRing *ring, s32 slot, s32 p, s32 k)
{
    StuntIcon *icon = &ring->icon[slot];
    u8 name[TEXT_SIZE];
    const RdlArg args[] = { RDL_S(stunt_icon_names[k]), RDL_END };
    s32 nv;
    s32 offset;
    s32 i;

    pp_text_sprintf(name, (const u8 *)"%sG1", args);
    if (icon->handle != -1) {
        s32 res = res_lookup((const char *)name);

        scene_node_id_set(icon->handle, (u16)(res & 0xFFFF));
    } else {
        s32 res = res_lookup((const char *)name);

        icon->handle = (s16)battle_scene_create((u32)res, &icon->xf, -1, 0x42000);
    }
    ARRAY_AT(models, icon->handle).scaleB = 1.5f;
    icon->kind = (s16)k;
    icon->time = 0.5f;
    nv = nplayers;
    offset = nv == 1 ? -0x1C : nv == 2 ? -0x10 : -0xC;
    icon->goal[0] = (s16)ARRAY_AT(ARRAY_AT(wrong_way_anchor, nv - 1).x, p);
    icon->goal[1] = (s16)(ARRAY_AT(ARRAY_AT(wrong_way_anchor, nplayers - 1).y, p) + offset);
    icon->origin[0] = (s16)ARRAY_AT(ARRAY_AT(stunt_text_pos, nplayers - 1).x, p);
    icon->origin[1] = (s16)(ARRAY_AT(ARRAY_AT(stunt_text_pos, nplayers - 1).y, p) + offset);
    for (i = slot - 1; i >= 0; i--) {
        StuntIcon *older = &ring->icon[i];
        s32 step = nplayers == 1 ? 0x12 : 8;

        older->time = 0.5f;
        older->goal[0] = older->pos[0];
        older->goal[1] = older->pos[1];
        offset -= step;
        older->origin[0] = (s16)ARRAY_AT(ARRAY_AT(stunt_text_pos, nplayers - 1).x, p);
        older->origin[1] = (s16)(ARRAY_AT(ARRAY_AT(stunt_text_pos, nplayers - 1).y, p) + offset);
    }
}

/* the combo record of a stunt player cleared (the state the stunt box starts from) */
static void stunt_combo_reset(StuntScore *rec)
{
    s32 i;

    rec->active = 0;
    rec->no_bonus = 0;
    rec->prev = 1;
    rec->wing_msg_prev = 0;
    rec->msg_prev = 0;
    rec->last = 0;
    for (i = 0; i < 10; i++)
        rec->prevcnt[i] = 0;
}

/* NEW (online): the stunt HUD of the original keeps the score records' display fields from its draw pass (the running combo's icon counts
 * and points, the combo record cleared once its box has faded, the bonus banners counted off new_types). Those fields are simulation state
 * (no_bonus, which the combo reset clears, decides whether the next combo scores), and an online peer draws when it can, not once per sim
 * step: the draws would change the sim and its hash. In an online match (view_pass_isolation) the sim does those writes itself, once per step
 * for every player, as the HUD does after each step of a local game; the HUD only reads, and counts the banners in its own view state. A
 * local game is unchanged. */
static int stunt_records_kept_by_sim(void)
{
    return view_pass_isolation != 0;
}

void stunt_records_settle(void)
{
    s32 i;

    if (!stunt_records_kept_by_sim() || game_mode != 4)
        return;
    if ((gstate & 0x7C03FFFEu) != 0)
        return;
    for (i = 0; i < num_humans && i < RACE_SEATS; i++) {
        StuntScore *rec = &ARRAY_AT(stunt_scores, i);
        s32 k;

        if (rec->active != 0 && (race_clock - rec->time < 2.69f || rec->count != 0)) {
            if (rec->flag == 0)
                for (k = 0; k < 10; k++)
                    rec->prevcnt[k] = rec->cnt[k];
        } else if (rec->count == 0) {
            stunt_combo_reset(rec);
        }
        if (rec->flag == 0)
            rec->last = rec->cur;
    }
}

/* The battle icons per frame. Game mode 6 (battle): the weapon and status icons, then a team coin per viewport (made from the name table by the car's team, scale 1.5, scaled
 * 0.009 with fewer than 3 players else 0.012, turned -pi/2 about x, drawn at the score layout). Mode 4 (stunt): unless the game state & 0x7C03FFFE or paused, per player (stunt
 * record): alpha = (1 - (clock - time) / 2.69) * 255 while no_bonus is set (else 255), at least 0; with a combo running (active) and either younger than 2.69 s or count
 * set, each of the 10 stunt kinds with a nonzero count (refreshed from the live counts while flag is clear) gets an icon of the trick's name in the player's 10-slot ring
 * (kind 11 = free): a new icon flies in from the stunt text layout to the anchor and pushes the older ones up; each icon interpolates over 0.5 s, is drawn at its point
 * and scaled 0.0035 (2 viewports) or 0.005, alpha into its colour. Otherwise, with count clear, the record and ring are reset (nodes released). */
void battle_icons(void)
{
    s32 gm = game_mode;

    if (gm == 6) {
        s32 v;

        battle_weapon_icons();
        battle_status_icons();
        if (nplayers > 0) {
            f32 small_scale = 0.009f;
            f32 turn = -1.5707964f;
            f32 large_scale = 0.012f;

            for (v = 0; v < nplayers; v++) {
                CoinIcon *coin = &ARRAY_AT(battle_team_coin, v);
                View *cam = &ARRAY_AT(views, v);
                s16 point[2];

                if (coin->handle == -1) {
                    s32 team = ARRAY_AT(team_table, race_view_player(v));
                    s32 res = res_lookup(ARRAY_AT(team_coin_names, team));

                    coin->handle = (s16)battle_scene_create((u32)res, &coin->xf, -1, 0);
                    ARRAY_AT(models, coin->handle).scaleB = 1.5f;
                    scene_node_hide(coin->handle, 1, 0xF);
                    scene_node_show(coin->handle, 0, ARRAY_AT(view_mask, v));
                }
                mat3_scale((const f32 (*)[3])cam->orientation, ROWS(coin->xf.m), race_local_humans() < 3 ? small_scale : large_scale);
                mat3_rotate_x(turn, ROWS(coin->xf.m));
                point[0] = (s16)ARRAY_AT(ARRAY_AT(battle_score_pos, nplayers - 1).x, v);
                point[1] = (s16)ARRAY_AT(ARRAY_AT(battle_score_pos, nplayers - 1).y, v);
                view_screen_point_unproject(v, point, cam, 2.0f, &coin->xf.pos_x);
            }
        }
        gm = game_mode;
    }
    if (gm != 4)
        return;
    if ((gstate & 0x7C03FFFEu) != 0)
        return;
    if (walk_disable != 0)
        return;
    {
        s32 p;
        s32 np = race_local_humans();   /* the stunt icons of the views on this machine (race_seats.h) */
        f32 big_scale;
        f32 small_scale;

        if (np <= 0)
            return;
        big_scale = 0.0035f;
        small_scale = 0.005f;
        for (p = 0; p < np; p++) {
            StuntScore *rec = &ARRAY_AT(stunt_scores, race_view_player(p));   /* the player view p watches (race_seats.h) */
            StuntIconRing *ring = &ARRAY_AT(stunt_icon_ring, p);
            f32 fade;
            u32 alpha;
            u32 color;
            s32 reset = 0;

            if (rec->no_bonus != 0)
                fade = (1.0f - (race_clock - rec->time) / 2.69f) * 255.0f;
            else
                fade = 255.0f;
            if (fade < 0.0f)
                fade = 0.0f;
            alpha = pp_f2i_u32(fade);
            color = 0xFFFFFF00u | (alpha & 0xFFu);
            if (rec->active == 0)
                reset = 1;
            else if (!(race_clock - rec->time < 2.69f) && rec->count == 0)
                reset = 1;
            if (!reset) {
                s32 k;

                for (k = 0; k != 10; k++) {
                    s32 slot = 0;
                    StuntIcon *icon;

                    if (rec->flag == 0 && !stunt_records_kept_by_sim())
                        rec->prevcnt[k] = rec->cnt[k];
                    if (rec->prevcnt[k] == 0)
                        continue;
                    for (;;) {
                        s32 shown = ring->icon[slot].kind;

                        if (k == shown)
                            break;
                        if (shown == 11) {
                            stunt_icon_spawn(ring, slot, p, k);
                            break;
                        }
                        if (!(slot + 1 < 10))
                            break;
                        slot++;
                    }
                    icon = &ring->icon[slot];
                    if (icon->handle == -1)
                        continue;
                    {
                        View *cam = &ARRAY_AT(views, p);
                        f32 t;
                        f32 f0;
                        s32 x0;
                        s32 y0;

                        icon->time = icon->time - tick_dt;
                        t = icon->time;
                        if (t < 0.0f) {
                            icon->time = 0.0f;
                            t = icon->time;
                        }
                        f0 = t / 0.5f;
                        x0 = icon->origin[0];
                        y0 = icon->origin[1];
                        icon->pos[0] = (s16)pp_f2i_s32((f32)(icon->goal[0] - x0) * f0 + (f32)x0);
                        icon->pos[1] = (s16)pp_f2i_s32((f32)(icon->goal[1] - y0) * f0 + (f32)y0);
                        view_screen_point_unproject(p, icon->pos, cam, 2.0f, &icon->xf.pos_x);
                        mat3_scale((const f32 (*)[3])cam->orientation, ROWS(icon->xf.m), nplayers == 2 ? big_scale : small_scale);
                        icon->alpha = fade;
                        color = 0xFFFFFF00u | (alpha & 0xFFu);
                        scene_node_color_set(icon->handle, &color);
                        scene_node_show(icon->handle, 0, ARRAY_AT(view_mask, p));
                    }
                }
                np = race_local_humans();
            } else if (rec->count == 0) {
                s32 i;

                if (!stunt_records_kept_by_sim())
                    stunt_combo_reset(rec);
                for (i = 0; i != 10; i++) {
                    release_icon(&ring->icon[i].handle);
                    ring->icon[i].kind = 11;
                }
                np = race_local_humans();
            } else {
                np = race_local_humans();
            }
        }
    }
}

/* Stunt-mode score text, per player p (stunt record). Nothing while the game state & 0x7C03FFFE. Font 10 (1 viewport) / 12. With a combo running (younger than 2.69 s
 * or count set): for every ring icon (kind != 11) whose count and alpha are nonzero, the screen fade is set to the alpha byte then "X %i" is drawn at the icon (x + 12 with 1
 * viewport, else + 6); then the running points ("%i") centred at the stunt text layout. Without a combo and count clear the record's combo fields are reset. Always: the
 * screen fade back to -1; a bonus banner while new_types > 0 - the per-player countdown (-1 -> -2 consumes one new_types, -2 -> 10 frames), the banner text "<BONUS> X <n>" at the
 * anchor; new_types <= 0 parks the countdown at -2. If flag is clear: last = cur; else, with no_bonus clear: the multiplier banner when prev >= 2, the stunt name and the wings
 * bonus (wing_msg_prev: 1 or 2), each line advanced by the line height. Last: the total ("%i") at the stunt box layout. Returns 1. */
s32 battle_stunt_hud(void)
{
    u8 buf[TEXT_SIZE];
    s32 p;

    if ((gstate & 0x7C03FFFEu) != 0)
        return 1;
    pp_text_depth_set(0.0f);
    pp_text_mode_set(0, 1);
    pp_font_size_set(nplayers == 1 ? 10 : 12);
    if (race_local_humans() > 0) {   /* the stunt HUD of the views on this machine (race_seats.h) */
        for (p = 0; ; ) {
            StuntScore *rec = &ARRAY_AT(stunt_scores, race_view_player(p));   /* the player view p watches (race_seats.h) */
            StuntIconRing *ring = &ARRAY_AT(stunt_icon_ring, p);
            s32 *counter = &ARRAY_AT(stunt_bonus_timer, p);
            s32 s2;
            s32 s3;

            pp_text_color_set(1);
            if (rec->active != 0 && (race_clock - rec->time < 2.69f || rec->count != 0)) {
                s32 i;
                s32 nv;
                s32 off;
                s32 x;

                for (i = 0; i != 10; i++) {
                    StuntIcon *icon = &ring->icon[i];
                    s32 k = icon->kind;
                    f32 a;

                    if (k == 11)
                        continue;
                    if (ARRAY_AT(rec->prevcnt, k) == 0)
                        continue;
                    a = icon->alpha;
                    if (0.0f == a)
                        continue;
                    screen_fade_set((f32)(s32)(pp_f2i_u32(a) & 0xFFu));
                    x = (nplayers == 1 ? 12 : 6) + icon->pos[0];
                    s3 = icon->pos[1];
                    {
                        const RdlArg args[] = { RDL_I(ARRAY_AT(rec->prevcnt, icon->kind)), RDL_END };

                        pp_text_sprintf(buf, (const u8 *)"X %i", args);
                    }
                    pp_text_draw((s16)x, (s16)s3, buf);
                }
                nv = nplayers;
                off = nv == 1 ? 12 : 6;
                x = ARRAY_AT(ARRAY_AT(stunt_text_pos, nv - 1).x, p);
                s3 = ARRAY_AT(ARRAY_AT(stunt_text_pos, nv - 1).y, p);
                format_int(buf, rec->last);
                x = text_center_x(buf, (s16)(off + x));
                pp_text_draw((s16)x, (s16)s3, buf);
            } else if (rec->count == 0 && !stunt_records_kept_by_sim()) {
                stunt_combo_reset(rec);
            }
            screen_fade_set(-1.0f);
            {
                s32 *shown = &ARRAY_AT(carried.stunt_types_shown, p);
                s32 v1;

                if (stunt_records_kept_by_sim()) {   /* the banners still to show: the record's count less the ones this view showed */
                    if (rec->new_types < *shown)
                        *shown = rec->new_types;
                    v1 = rec->new_types - *shown;
                } else {
                    v1 = rec->new_types;
                }
                if (v1 <= 0) {
                    *counter = -2;
                } else {
                    s32 v0 = *counter;

                    if (v0 == -1) {
                        v0 = -2;
                        if (stunt_records_kept_by_sim())
                            *shown = *shown + 1;
                        else
                            rec->new_types = v1 - 1;
                        *counter = v0;
                    } else if (v0 == -2) {
                        *counter = 10;
                        v0 = 10;
                    }
                    if (v0 >= 0) {
                        s32 x = ARRAY_AT(ARRAY_AT(wrong_way_anchor, nplayers - 1).x, p);
                        s32 y = ARRAY_AT(ARRAY_AT(wrong_way_anchor, nplayers - 1).y, p);
                        const RdlArg none[] = { RDL_END };
                        const RdlArg args[] = { RDL_S(buf), RDL_I(rec->prev), RDL_END };

                        pp_text_sprintf(buf, lang_table_string(lang_text.strs, 0x2D4), none);
                        pp_text_sprintf(buf, (const u8 *)"%s X %i", args);
                        x = text_center_x(buf, (s16)x);
                        pp_text_draw((s16)x, (s16)y, buf);
                        *counter = *counter - 1;
                    }
                }
            }
            if (rec->flag == 0) {
                if (!stunt_records_kept_by_sim())
                    rec->last = rec->cur;
            } else if (rec->no_bonus == 0) {
                s32 n6c = rec->prev;
                s32 v;

                s2 = ARRAY_AT(ARRAY_AT(wrong_way_anchor, nplayers - 1).x, p);
                s3 = ARRAY_AT(ARRAY_AT(wrong_way_anchor, nplayers - 1).y, p);
                if (!(n6c < 2)) {
                    s32 x;
                    const RdlArg none[] = { RDL_END };
                    const RdlArg args[] = { RDL_S(buf), RDL_I(rec->prev), RDL_END };

                    pp_text_sprintf(buf, lang_table_string(lang_text.strs, 0x2D4), none);
                    pp_text_sprintf(buf, (const u8 *)"%s X %i", args);
                    x = text_center_x(buf, (s16)s2);
                    pp_text_draw((s16)x, (s16)s3, buf);
                    s3 += pp_text_line_height();
                }
                v = rec->msg_prev;
                if (v != 0) {
                    const u8 *name = lang_table_string(lang_text.strings, (u32)bytes_be16(lang_text.header, 0x4C) * 4u + (u32)(v * 4) - 0xCu);
                    s32 x = text_center_x(name, (s16)s2);

                    pp_text_draw((s16)x, (s16)s3, name);
                    s3 += pp_text_line_height();
                }
                v = rec->wing_msg_prev;
                if (v == 1 || v == 2) {
                    const u8 *wings = lang_table_string(lang_text.strs, v == 1 ? 0x2CCu : 0x2D0u);
                    s32 x = text_center_x(wings, (s16)s2);

                    pp_text_draw((s16)x, (s16)s3, wings);
                }
            }
            pp_text_color_set(1);
            {
                s32 x;

                s2 = ARRAY_AT(ARRAY_AT(stunt_box_pos, nplayers - 1).x, p);
                s3 = ARRAY_AT(ARRAY_AT(stunt_box_pos, nplayers - 1).y, p);
                format_int(buf, rec->key);
                x = text_center_x(buf, (s16)s2);
                pp_text_draw((s16)x, (s16)s3, buf);
            }
            p++;
            if (!(p < race_local_humans()))
                break;
        }
    }
    stunt_board_draw();
    pp_text_mode_set(0, 3);
    pp_text_depth_set(-1.0f);
    return 1;
}
