/*
 * battle_core — image B battle core: damage, effect objects, hit-event ring, pools, HUD slot release.
 *
 * battle_fx_pools_init sets up the particle and trail pools; battle_fx_create takes a node from the effect pool and creates its scene object. battle_radial_damage
 * hurts every live player inside a radius by ((r2-d2)/r2)^2 * magnitude, times 0.35 for a shielded target hit from the front. battle_wrec_release_fx releases a
 * weapon record's effect objects by kind. battle_counter_inc and battle_counter_clear step and clear the pickup count. battle_hit_event pushes a score event (the
 * two players, the value and the four screen coordinates its marker flies between) into the 4-slot ring after adding a negative value to the score matrix.
 * battle_scorch_reset empties the scorch-mark ring. battle_hud_release and battle_lock_release free a player's HUD and lock-on slots. battle_init sets up
 * the projectile, decal, effect and casing pools and the resource and sprite handles. battle_hud_teardown stops the loop sound and releases every viewport's
 * HUD slots.
 *
 * ROM: 0x8038D1A8 (88 bytes)  battle_fx_pools_init
 * ROM: 0x8038D328 (124 bytes)  battle_fx_create
 * ROM: 0x8038D798 (736 bytes)  battle_radial_damage
 * ROM: 0x8038E088 (140 bytes)  battle_wrec_release_fx
 * ROM: 0x80391490 (24 bytes)  battle_counter_inc
 * ROM: 0x803914A8 (12 bytes)  battle_counter_clear
 * ROM: 0x803914B4 (396 bytes)  battle_hit_event
 * ROM: 0x8038A8CC (144 bytes)  battle_scorch_reset
 * ROM: 0x8038A95C (184 bytes)  battle_hud_release
 * ROM: 0x8038AA14 (120 bytes)  battle_lock_release
 * ROM: 0x803908D0 (560 bytes)  battle_init
 * ROM: 0x8039244C (380 bytes)  battle_hud_teardown
 *
 * Native: the pools are the header records of the model (weapon_pool, fx_pool, particle_pool, trail_pool, decal_pool, casing_pool) over their node arrays;
 * pool_header_init (game/memory/pool_header_init.c) sets them up, as the ROM's battle_init and battle_fx_pools_init call it; the nodes are chained through
 * their first member, as host.h's HostPool does, which allocates and frees them. The slot size a header holds is the game's
 * (the value of the header word), the stride of the chain the native record's size.
 */
#include <stddef.h>
#include "battle.h"
#include "race/race_seats.h"
#include "native/pool.h"

#define HOST_POOL(p) ((HostPool *)&(p))
#define HOST_POOL_CHECK(pool_t) _Static_assert(sizeof(pool_t) == sizeof(HostPool), #pool_t " is a HostPool")

HOST_POOL_CHECK(WeaponPool);
HOST_POOL_CHECK(FxPool);
HOST_POOL_CHECK(ParticlePool);
HOST_POOL_CHECK(TrailPool);
HOST_POOL_CHECK(DecalPool);
HOST_POOL_CHECK(CasingPool);

/* the pool headers as pool_header_init takes them (native/pool.h PoolHdr), which fills a header and builds its free list over the native node records */
#define POOL_HDR(p) ((PoolHdr *)&(p))
#define POOL_HDR_CHECK(pool_t)                                                                                                              \
    _Static_assert(offsetof(pool_t, doubly) == offsetof(PoolHdr, doubly) && offsetof(pool_t, count) == offsetof(PoolHdr, count) &&          \
                   offsetof(pool_t, size) == offsetof(PoolHdr, size) && offsetof(pool_t, mem) == offsetof(PoolHdr, mem) &&                  \
                   offsetof(pool_t, active) == offsetof(PoolHdr, active) && offsetof(pool_t, free) == offsetof(PoolHdr, free) &&            \
                   sizeof(pool_t) == sizeof(PoolHdr), #pool_t " is a PoolHdr")

POOL_HDR_CHECK(WeaponPool);
POOL_HDR_CHECK(FxPool);
POOL_HDR_CHECK(ParticlePool);
POOL_HDR_CHECK(TrailPool);
POOL_HDR_CHECK(DecalPool);
POOL_HDR_CHECK(CasingPool);

/* the resource names the battle registers (battle_init) */
static const char *const fx_res_names[10] = {
    "WPR_CASEINGG1", "WFX_TRACERG1", "WPR_CANNG1", "WPR_GRENG1", "WPR_MINEBASE",
    "WPR_MINECAP", "WPR_MINEGLOW", "WPR_MISSG1", "WPR_ROCKG1", "WPR_SONCG1"
};
static const char *const hud_res_names[7] = {
    "WFX_MFLSHG1", "WFX_MFLSHG11", "WFX_MFLSHG13", "WFX_MFLSHG17", "WFX_MFLSHG3", "WFX_SHIELDG1", "WFX_RIPSMOKE"
};
static const char *const bomb_sprite_names[5] = { "MINE_CAP_B", "MINE_CAP_R", "MINE_CAP_Y", "MINE_CAP_G", "MINE_CAP" };
static const char *const icon_sprite_names[5] = { "WFX_SHLDRIP01", "WFX_SHLDRIP02", "WFX_SHLDRIP03", "WFX_SHLDRIP04", "WFX_SHLDRIP05" };

/* the bank the resources are looked up in */
static s8 resource_bank(void)
{
    return (s8)(lang.language - 1);
}

/* Initialise the particle pool (50 nodes of 0x40 bytes) and the trail pool (150 nodes of 0x1C bytes). */
void battle_fx_pools_init(void)
{
    pp_pool_header_init(POOL_HDR(particle_pool), (u8 *)particles, 0x40, 0x32, 0, sizeof(Particle));
    pp_pool_header_init(POOL_HDR(trail_pool), (u8 *)trail_segs, 0x1C, 0x96, 0, sizeof(TrailSeg));
}

/* A node of the effect pool and a scene object for it: resource `res_index` of fx_res under `parent` with `flags`; no_transform makes the object without the
 * node's transform. The ROM does not test the pool for a free node. */
FxNode *battle_fx_create(s32 res_index, s32 parent, s32 flags, s32 no_transform)
{
    FxNode *node = host_pool_alloc(HOST_POOL(fx_pool));
    u32 res = ARRAY_AT(fx_res, res_index);

    if (node == NULL)
        pp_fault("battle_fx_create: the effect pool is empty", 0);
    if (no_transform != 0)
        node->handle = battle_scene_create(res, NULL, parent, flags);
    else
        node->handle = battle_scene_create(res, &node->xf, parent, flags);
    return node;
}

/* Radial (explosion) damage around `origin`: every live player inside radius_sq gets ((r2-d2)/r2)^2 * magnitude, times 0.35 when the target holds the
 * shield (weapon 5) and the blast direction (endpoint - origin in the target's frame) is within 1.35 radians of straight ahead. The player count is read again
 * every iteration. */
void battle_radial_damage(const f32 *origin, const f32 *endpoint, s32 source_player, f32 radius_sq, s32 magnitude)
{
    s32 i = 0;

    if (!(BATTLE_PLAYERS > 0))
        return;
    do {
        CarData *t = BATTLE_PLAYER(i);

        if (BATTLE_CAR(t->pl_car)->enabled == 0 && t->pl_active != 0 && t->pl_excluded == 0) {
            f32 dx = origin[0] - t->pos[0];
            f32 dy = origin[1] - t->pos[1];
            f32 dz = origin[2] - t->pos[2];
            f32 d2 = dz * dz + (dx * dx + dy * dy);

            if (d2 < radius_sq) {
                f32 w = (radius_sq - d2) / radius_sq;
                f32 mag = (f32)magnitude;
                CarData *src = BATTLE_PLAYER(source_player);

                if (t->pl_weapon == 5) {
                    f32 dir[3];
                    f32 out[3];
                    f32 ang;

                    dir[0] = endpoint[0] - origin[0];
                    dir[1] = endpoint[1] - origin[1];
                    dir[2] = endpoint[2] - origin[2];
                    mat3_mul_vec3(dir, out, t->matrix);
                    ang = pp_atan2f(out[0], out[2]);
                    if (ang < 0.0f)
                        ang = -ang;
                    if (ang < 1.35f)
                        battle_apply_damage(src, t, (s32)(w * w * mag * 0.35f));
                    else
                        battle_apply_damage(src, t, (s32)(w * w * mag));
                } else {
                    battle_apply_damage(src, t, (s32)(w * w * mag));
                }
            }
        }
        i++;
    } while (i < BATTLE_PLAYERS);
}

/* an effect node: its scene object is released and the node goes back to the pool */
static void fx_release(FxNode *node)
{
    scene_node_release_one((s16)node->handle);
    host_pool_node_remove(HOST_POOL(fx_pool), node);
}

/* Release the record's effect objects by kind: kind 3 releases the second then the first, kind 5 none, kinds 0-2, 4 and 6-8 the first. */
void battle_wrec_release_fx(WeaponRec *rec)
{
    u32 kind = (u8)rec->kind;

    if (kind >= 9)
        return;
    if (kind == 5)
        return;
    if (kind == 3)
        fx_release(rec->fx_b);
    fx_release(rec->fx_a);
}

/* the colour word of a player's mine and shield objects: the player's colour word, the alpha (low byte) at least 0x30 while it is armoured (status bit 0) */
u32 battle_owner_color(const CarData *pl)
{
    u32 col = pl->texture0;

    if (pl->pl_flags & 1u) {
        u32 a = pl->pl_armour_alpha;

        col = (col & 0xFFFFFF00u) | (a < 0x30 ? 0x30 : a);
    }
    return col;
}

/* the pickup count of the level: one more (a byte) */
void battle_counter_inc(void)
{
    pick_tab.count = (s8)(pick_tab.count + 1);
}

void battle_counter_clear(void)
{
    pick_tab.count = 0;
}

/* Hit / score event (the players a and b and the value c, all bytes). A negative c first adds c to the score matrix and, when the option byte is set, only goes on
 * while the scorer's score byte is above 0 (else the byte is cleared). The event takes the next of the four slots: the two players, the value and the screen
 * points of the marker (from the victim's anchor to the scorer's score position). */
void battle_hit_event(s32 a0, s32 a1, s32 a2)
{
    s32 a = (s8)a0;
    s32 b = (s8)a1;
    s32 c = (s8)a2;
    s32 idx;
    s32 row;
    battle_ovl_hit_event_t *e;

    if (c < 0) {
        battle_score_add(a, b, c);
        if (options.battle_penalty_option == 0)
            return;
        if (BATTLE_PLAYER(a)->pl_kills <= 0) {
            BATTLE_PLAYER(a)->pl_kills = 0;
            return;
        }
    }
    if (race_car_limit() > ORIGINAL_RACE_CARS) {
        /* a larger match (race_seats.h): the hit scores now, in the sim (the original scores it when its marker lands, battle_hud); the marker
         * flies only between two players with a view on this machine (its points are view anchors) */
        if (c > 0)
            battle_score_add(a, b, c);
        BATTLE_PLAYER(a)->pl_kills = (s8)(BATTLE_PLAYER(a)->pl_kills + c);
        if (a >= race_local_humans() || b >= race_local_humans())
            return;
    }
    idx = hit_event_next;
    hit_event_next = (s8)(idx + 1);
    if (hit_event_next >= 4)
        hit_event_next = 0;
    e = &ARRAY_AT(battle_ovl_hit_event, idx);
    e->active = 1;
    e->frame = 0;
    e->score_player = (s8)a;
    e->source_player = (s8)b;
    e->value = (s8)c;
    row = nplayers - 1;
    e->from_x = (f32)ARRAY_AT(ARRAY_AT(wrong_way_anchor, row).x, b);
    e->from_y = (f32)ARRAY_AT(ARRAY_AT(wrong_way_anchor, row).y, b);
    e->to_x = (f32)ARRAY_AT(ARRAY_AT(battle_score_pos, row).x, a);
    e->to_y = (f32)ARRAY_AT(ARRAY_AT(battle_score_pos, row).y, a);
}

/* Reset the scorch-mark ring: not full, slot 0, the "SCORCH_MARK" sprite registered, the 25 marks cleared. */
void battle_scorch_reset(void)
{
    s32 i;

    scorch_ring.full = 0;
    scorch_ring.next = 0;
    (void)pp_MBOX_FindTexture_Err("SCORCH_MARK", (s16 *)&scorch_ring.sprite, 0, resource_bank(), 1);
    for (i = 0; i < 25; i++)
        scorch_ring.mark[i] = NULL;
}

/* a scene node handle slot: the node is released and the slot set to -1 (none) */
static void release_slot(s32 *handle)
{
    if (*handle != -1) {
        scene_node_release_one((s16)*handle);
        *handle = -1;
    }
}

/* the same for a halfword slot */
static void release_slot16(s16 *handle)
{
    if (*handle != -1) {
        scene_node_release_one(*handle);
        *handle = -1;
    }
}

/* Release the five HUD object handles of a player and its centre marker (then its frame is -1). */
void battle_hud_release(s32 player)
{
    BattleHud *hud = &ARRAY_AT(battle_hud, (s16)player);
    s32 k;

    for (k = 0; k < 5; k++)
        release_slot(&hud->handle[k]);
    if (hud->centre != -1) {
        scene_node_release_one((s16)hud->centre);
        hud->centre = -1;
        hud->frame = -1;
    }
}

/* Release the five lock-on handles of a player. */
void battle_lock_release(s32 player)
{
    BattleLock *lock = &ARRAY_AT(battle_lock, (s16)player);
    s32 k;

    for (k = 0; k < 5; k++)
        release_slot(&lock->handle[k]);
}

/* Battle / HUD module init: the pools (projectiles 24 x 0x68, decals 24 x 8, effect objects 24 x 0x3C, casings 30 x 0x48), the resource handles from the name tables,
 * the sprite ids, the four shield bubble handles -1, then the particle and trail pools. */
#define BATTLE_SEAT_POOL_RECORDS 96

void battle_init(void)
{
    s32 i;

    wall_decal_sprite = 0;
    /* a larger match (race_seats.h): 16 players' projectiles and effects, 96 records each (the grown tables; the original's 24 keep their N64 home) */
    s32 pool_records = race_car_limit() > ORIGINAL_RACE_CARS ? BATTLE_SEAT_POOL_RECORDS : 0x18;

    pp_pool_header_init(POOL_HDR(weapon_pool), (u8 *)weapon_recs, 0x68, pool_records, 0, sizeof(WeaponRec));
    pp_pool_header_init(POOL_HDR(decal_pool), (u8 *)decal_nodes, 8, 0x18, 0, sizeof(DecalNode));
    pp_pool_header_init(POOL_HDR(fx_pool), (u8 *)fx_nodes, 0x3C, pool_records, 0, sizeof(FxNode));
    pp_pool_header_init(POOL_HDR(casing_pool), (u8 *)casings, 0x48, 0x1E, 0, sizeof(Casing));
    for (i = 0; i < 10; i++)
        fx_res[i] = (u32)pp_res_record_find_by_name((const u8 *)fx_res_names[i], 0, resource_bank(), 0);
    for (i = 0; i < 7; i++)
        hud_res[i] = (u32)pp_res_record_find_by_name((const u8 *)hud_res_names[i], 0, resource_bank(), 0);
    for (i = 0; i < 5; i++)
        (void)pp_MBOX_FindTexture_Err(bomb_sprite_names[i], &team_frame[i], 0, resource_bank(), 1);
    for (i = 0; i < 5; i++)
        (void)pp_MBOX_FindTexture_Err(icon_sprite_names[i], &icon_frame[i], 0, resource_bank(), 1);
    for (i = 0; i < 4; i++)
        shield_bubble[i].handle = -1;
    battle_fx_pools_init();
}

/* HUD teardown: stop the loop sound, then for each of the viewports release the handles of its weapon icon (kind 8), status icon (kind 0), team coin and its ten stunt
 * icons (kind 11). */
void battle_hud_teardown(void)
{
    s32 v;

    if (hud_loop_sound != NULL) {
        RemoveBlit(hud_loop_sound);
        hud_loop_sound = NULL;
    }
    if (nplayers <= 0)
        return;
    v = 0;
    do {
        s32 k;

        release_slot16(&ARRAY_AT(battle_weapon_icon, v).handle);
        ARRAY_AT(battle_weapon_icon, v).kind = 8;
        release_slot16(&ARRAY_AT(battle_status_icon, v).handle);
        ARRAY_AT(battle_status_icon, v).kind = 0;
        release_slot16(&ARRAY_AT(battle_team_coin, v).handle);
        for (k = 0; k != 10; k++) {
            StuntIcon *icon = &ARRAY_AT(stunt_icon_ring, v).icon[k];

            release_slot16(&icon->handle);
            icon->kind = 11;
        }
        v++;
    } while (v < nplayers);
}
