/*
 * battle_update — per-frame weapon projectile update and the battle-mode frame update.
 *
 * battle_weapons_update walks the active projectile list (WeaponRec, pool weapon_pool) once per battle frame: held mines follow the owner's launch point; lifetimes
 * count down and expired records release their objects; each kind moves its own way (kinds 0 to 7: straight shots at 1000 or 2000 units/s, a lob, a mine with drag,
 * homing, thrust, the expanding ring); a sweep test against cars and a world ray cast then bounce, explode (900-unit radial damage) or leave a wall decal; objects are
 * placed by kind. Damage per kind: 400, 114, 800, 960, 960, -, 520, 66, other 80. battle_frame is the battle-mode (game mode 6) frame update: it moves shell casings,
 * then for each player runs the status effects, auto-aim, weapon drop, refire timer and firing (creating projectile records; mines are armed instead), clears the
 * decal list and runs the projectile update and the smoke trail pass. A private helper restores a car's top-speed statistics when a boost weapon is dropped.
 *
 * ROM: 0x8038E114 (5196 bytes)  battle_weapons_update
 * ROM: 0x8038FCE0 (3056 bytes)  battle_frame
 */
#include "battle.h"
#include "race/race_seats.h"

#define HOST_POOL(p) ((HostPool *)&(p))
#define ROWS(m) ((f32 (*)[3])(m))

/* the sound of each weapon kind (the mine's, 88, is the arming sound) */
static const s32 weapon_sound[9] = { 92, 87, 90, 88, 91, 93, 94, 95, 89 };

/* a weapon's sound for the car that fires it: this machine's own car's at the speakers (the original's), NEW (online) another player's where
 * that car is, as a positioned voice (race_seats.h race_car_sounds_own) */
static void weapon_fire_sound(s32 sound, s32 car)
{
    if (race_car_sounds_own(car)) {
        sfx_play(sound, car, 1, 1);
        return;
    }
    if (sfx_enable.enabled != 0)
        (void)voice_play_3d_checked(ARRAY_AT(game_car, car).pos, 0, 400.0f, 0.0f, 1.0f, 0.0f, sound, car, 0, 0x80);
}

static void free_record(WeaponRec *rec)
{
    host_pool_node_remove(HOST_POOL(weapon_pool), rec);
}

static s32 held_mine_ok(const CarData *pl, const Car *car)
{
    return pl->pl_weapon == 3 && car->enabled == 0 && pl->pl_active != 0 && pl->pl_excluded == 0;
}

/* Explosion: radial damage around the impact + effect (kinds 2 / 4 / 6). */
static void explode(WeaponRec *rec, const f32 *endpoint, s32 magnitude)
{
    battle_radial_damage(rec->pos, endpoint, rec->owner, 900.0f, magnitude);
    pp_blast_effect_spawn(rec->pos, 0, 0.5f, 1);
}

/* HIT_WALL decal: a quad of +/-(row 0 * k) +/-(row 1 * k) around the position, drawn from the decal pool */
static void wall_decal(WeaponRec *rec, f32 k)
{
    f32 v[12];
    DecalNode *node;
    PolyRecord *h;
    f32 ax = rec->mat[0] * k;
    f32 ay = rec->mat[1] * k;
    f32 az = rec->mat[2] * k;
    f32 bx = rec->mat[3] * k;
    f32 by = rec->mat[4] * k;
    f32 bz = rec->mat[5] * k;
    f32 px = rec->pos[0];
    f32 py = rec->pos[1];
    f32 pz = rec->pos[2];
    static const u32 white = 0xFFFFFFFFu;

    rec->life = 1.0e-7f;
    v[0] = (px - ax) - bx;  v[1] = (py - ay) - by;  v[2] = (pz - az) - bz;
    v[3] = (ax + px) - bx;  v[4] = (ay + py) - by;  v[5] = (az + pz) - bz;
    v[6] = bx + (ax + px);  v[7] = by + (ay + py);  v[8] = bz + (az + pz);
    v[9] = bx + (px - ax);  v[10] = by + (py - ay); v[11] = bz + (pz - az);
    if (wall_decal_sprite == 0)
        (void)pp_MBOX_FindTexture_Err("HIT_WALL", (s16 *)&wall_decal_sprite, 0, (s8)(lang.language - 1), 1);
    node = host_pool_alloc(HOST_POOL(decal_pool));
    if (node == NULL)
        pp_fault("wall_decal: the decal pool is empty", 0);
    h = battle_poly_record(prim_alloc(4, (const Vec3 *)v, wall_decal_sprite, &white, 0x20F, 1));
    node->prim = h;
    if (h == NULL)   /* no record free (the original tests the address against 0) */
        host_pool_node_remove(HOST_POOL(decal_pool), node);
}

/* surface bounce: v' = M^-1 * (Mv with y := f(y)) using the raycast frame; mode 0 reflects y scaled by k, else y := k */
static void bounce(WeaponRec *rec, const f32 *frame, s32 mode, f32 k)
{
    f32 loc[3];

    mat3_mul_vec3(rec->vel, loc, frame);
    if (mode == 0)
        loc[1] = -loc[1] * k;
    else
        loc[1] = k;
    vec3_mul_mat3(loc, rec->vel, frame);
}

/* The launch point of the held mine: the owner's position moved by the mine's mount offset (row 3 of the car model's mounts and the weapon offset) along the
 * owner's frame. */
static void held_mine_position(WeaponRec *rec, const CarData *pl, const Car *car)
{
    const MountVec *mount = &ARRAY_AT(ARRAY_AT(battle_mount, 3).pos, car->car_type);
    const MountVec *offset = &ARRAY_AT(weapon_offset, 3);
    f32 ox = mount->v[0] + offset->v[0];
    f32 oy = mount->v[1] + offset->v[1];
    f32 oz = mount->v[2] + offset->v[2];

    rec->pos[0] = pl->pos[0];
    rec->pos[1] = pl->pos[1];
    rec->pos[2] = pl->pos[2];
    rec->pos[0] = oz * pl->matrix[6] + rec->pos[0];
    rec->pos[1] = oz * pl->matrix[7] + rec->pos[1];
    rec->pos[2] = oz * pl->matrix[8] + rec->pos[2];
    rec->pos[0] = oy * pl->matrix[3] + rec->pos[0];
    rec->pos[1] = oy * pl->matrix[4] + rec->pos[1];
    rec->pos[2] = oy * pl->matrix[5] + rec->pos[2];
    rec->pos[0] = ox * pl->matrix[0] + rec->pos[0];
    rec->pos[1] = ox * pl->matrix[1] + rec->pos[1];
    rec->pos[2] = ox * pl->matrix[2] + rec->pos[2];
}

/* The projectile update. Per record: 1. a held mine (kind 3, age 0) follows the owner and arms (the owner's state 1 makes its objects, 2 follows and launches it on the
 * fire button); 2. the lifetime; 3. the motion by kind; 4. the sweep and ray collisions; 5. the ring; 6. the objects are placed and the three frames after a hit pass. */
void battle_weapons_update(void)
{
    WeaponRec *rec = weapon_pool.active;
    f32 decal_size = 0.0f;   /* per-kind decal size (the ROM carries it in a stack spill, so a kind that sets none keeps the last one) */

    while (rec != NULL) {
        WeaponRec *next = rec->link;
        CarData *pl;
        Car *car;
        f32 px, py, pz, radius;
        s32 mag = 0;
        CarData *hit;
        u32 kind;
        s32 wall;
        f32 frame[9];       /* raycast output frame */
        f32 prevp[3];       /* previous position */

        /* ---------------- 1. held mine ---------------- */
        if (rec->kind == 3 && 0.0f == rec->age) {
            pl = BATTLE_PLAYER(rec->owner);
            car = BATTLE_CAR(rec->owner);
            held_mine_position(rec, pl, car);
            mat3_copy(pl->matrix, rec->mat);
            mat3_rotate_x(2.0734513f, ROWS(rec->mat));
            if (pl->pl_held_mine_state == 1) {
                if (!held_mine_ok(pl, car)) {
                    pl->pl_held_mine_state = 0;
                    free_record(rec);
                    rec = next;
                    continue;
                }
                pl->pl_held_mine_state = 2;
                if (rec->fx_a == NULL) {
                    u32 col = battle_owner_color(pl);
                    FxNode *b;

                    rec->fx_a = battle_fx_create(4, -1, 0x2000, 0);
                    scene_node_color_set((s16)rec->fx_a->handle, &col);
                    b = battle_fx_create(5, rec->fx_a->handle, 0x2080, 1);
                    rec->fx_b = b;
                    scene_node_color_set((s16)b->handle, &col);
                    battle_node_texture_set((s16)b->handle, battle_texture((u16)ARRAY_AT(team_frame, ARRAY_AT(team_table, rec->owner))));
                }
                rec->radius = 0.0f;
            }
            if (pl->pl_held_mine_state == 2) {
                PlayerRec *input;
                u32 col;

                if (!held_mine_ok(pl, car)) {
                    pl->pl_held_mine_state = 0;
                    battle_wrec_release_fx(rec);
                    free_record(rec);
                    rec = next;
                    continue;
                }
                rec->fx_a->xf.pos_x = rec->pos[0];
                rec->fx_a->xf.pos_y = rec->pos[1];
                rec->fx_a->xf.pos_z = rec->pos[2];
                mat3_copy(rec->mat, rec->fx_a->xf.m);
                col = battle_owner_color(pl);
                scene_node_color_set((s16)rec->fx_a->handle, &col);
                scene_node_color_set((s16)rec->fx_b->handle, &col);
                input = pl->pl_input;
                if (input != NULL && (input->btn_wings & input->edge) != 0) {
                    s32 am;

                    col = (col & 0xFFFFFF00u) | 0xFFu;
                    scene_node_color_set((s16)rec->fx_a->handle, &col);
                    scene_node_color_set((s16)rec->fx_b->handle, &col);
                    am = pl->pl_ammo;
                    if (am > 0)
                        pl->pl_ammo = (s8)(am - 1);
                    pl->pl_fire_flash = 6;
                    weapon_fire_sound(weapon_sound[3], rec->owner);
                    pl->pl_refire_time = 1.0f;
                    rec->vel[0] = rec->mat[3] * 15.0f + pl->vel[0];
                    rec->vel[1] = rec->mat[4] * 15.0f + pl->vel[1];
                    rec->vel[2] = rec->mat[5] * 15.0f + pl->vel[2];
                    pl->pl_held_mine_state = 0;
                    rec->life = 5.0f;
                } else {
                    mat3_scale((const f32 (*)[3])rec->fx_a->xf.m, ROWS(rec->fx_a->xf.m), 0.5f);
                    rec = next;
                    continue;
                }
            }
        }

        /* ---------------- 2. lifetime ---------------- */
        rec->life = rec->life - tick_dt;
        rec->age = rec->age + tick_dt;
        if (rec->life <= 0.0f) {
            battle_wrec_release_fx(rec);
            free_record(rec);
            rec = next;
            continue;
        }

        /* ---------------- 3. motion ---------------- */
        px = rec->pos[0];
        py = rec->pos[1];
        pz = rec->pos[2];
        prevp[0] = px;
        prevp[1] = py;
        prevp[2] = pz;
        pl = BATTLE_PLAYER(rec->owner);
        kind = (u8)rec->kind;
        radius = rec->radius;
        {
            s32 fwd = 0;        /* displacement along the shot direction (row 2 of the matrix) */
            f32 step = 0.0f;

            switch (kind) {
            case 3: {
                f32 vy = rec->vel[1] - force_scale * tick_dt;
                f32 vx = rec->vel[0] * 0.9f;
                f32 vz = rec->vel[2] * 0.9f;

                decal_size = 10.0f;
                mag = 0x3C0;
                rec->vel[1] = vy;
                rec->vel[0] = vx;
                rec->vel[2] = vz;
                break;
            }
            case 2: {
                f32 g = force_scale * tick_dt * 2.5f;

                decal_size = 10.0f;
                radius = 0.5f;
                mag = 0x320;
                rec->vel[1] = rec->vel[1] - g;
                break;
            }
            case 4: {
                f32 s;

                decal_size = 12.0f;
                mag = 0x3C0;
                battle_homing_steer(rec);
                s = rec->vel[2];
                rec->vel[2] = s + (100.0f - s) * tick_dt;
                step = rec->vel[2] * tick_dt;
                fwd = 1;
                break;
            }
            case 6:
                decal_size = 8.0f;
                mag = 0x208;
                rec->vel[0] = rec->mat[6] * (800.0f * tick_dt) + rec->vel[0];
                rec->vel[1] = rec->mat[7] * (800.0f * tick_dt) + rec->vel[1];
                rec->vel[2] = rec->mat[8] * (800.0f * tick_dt) + rec->vel[2];
                break;
            case 0: decal_size = 10.0f; mag = 0x190; step = 1000.0f * tick_dt; fwd = 1; break;
            case 1: decal_size = 3.0f;  mag = 0x72;  step = 2000.0f * tick_dt; fwd = 1; break;
            case 7: mag = 0x42; break;
            default: decal_size = 3.0f; mag = 0x50; step = 2000.0f * tick_dt; fwd = 1; break;
            }
            if (fwd) {
                rec->pos[0] = rec->mat[6] * step + px;
                rec->pos[1] = rec->mat[7] * step + py;
                rec->pos[2] = rec->mat[8] * step + pz;
            } else if (kind != 7) {
                rec->pos[0] = rec->vel[0] * tick_dt + px;
                rec->pos[1] = rec->vel[1] * tick_dt + py;
                rec->pos[2] = rec->vel[2] * tick_dt + pz;
            }
        }
        if (rec->particle != NULL) {
            rec->particle->flags = rec->particle->flags | 0x10u;
            rec->particle->pos[0] = rec->pos[0];
            rec->particle->pos[1] = rec->pos[1];
            rec->particle->pos[2] = rec->pos[2];
        }

        if (rec->kind == 7) {
            /* ---------------- 5. ring ---------------- */
            if (rec->fx_a != NULL) {
                f32 a;

                battle_sonic_ring(rec);
                rec->fx_a->xf.pos_x = pl->pos[0];
                rec->fx_a->xf.pos_y = pl->pos[1];
                rec->fx_a->xf.pos_z = pl->pos[2];
                a = rec->age;
                if (0.0333333f <= a) {
                    ModelRec *node;

                    rec->age = a - 0.0333333f;
                    node = &ARRAY_AT(models, rec->fx_a->handle);
                    node->scaleA = node->scaleA + 1.0f;
                    rec->fx_a->xf.m[0] = ARRAY_AT(models, rec->fx_a->handle).scaleA;
                    rec->fx_a->xf.m[4] = ARRAY_AT(models, rec->fx_a->handle).scaleA;
                    rec->fx_a->xf.m[8] = ARRAY_AT(models, rec->fx_a->handle).scaleA;
                }
            }
        } else {
            s32 k;
            s32 car_hit = 0;   /* the sweep or the fuse hit a car: damage or explode, then place */

            /* ---------------- 4. collisions ---------------- */
            if (rec->kind == 4 || rec->kind == 6)
                hit = battle_sweep_hit(rec, rec->prev);
            else
                hit = battle_sweep_hit(rec, prevp);
            if (hit != NULL)
                rec->flags = (s8)(rec->flags | 0x80);
            wall = world_raycast_at(prevp, rec->pos, frame, radius, 0, 0xFFFF) != 0;
            if (wall) {
                rec->flags = (s8)(rec->flags | 0x80);
                k = rec->kind;
                if (k == 2) {
                    if (hit != NULL || rec->life <= tick_dt) {   /* fuse expiring: explode */
                        car_hit = 1;
                    } else {
                        f32 r;

                        bounce(rec, frame, 0, 0.9f);
                        r = pp_rand_float_max(3.0f);
                        /* the bounce sound: no second position (the ROM passes a constant address the callee does not read) */
                        (void)voice_play_3d_checked(rec->pos, 0, 400.0f, 0.0f, 1.0f, 0.0f, (s32)(r + 70.0f), rec->owner, 0, 0x80);
                    }
                } else if (k == 3) {
                    s32 fl = rec->flags;

                    if (fl & 2) {
                        if (fabsf(rec->vel[0]) < 10.0f && fabsf(rec->vel[2]) < 10.0f) {
                            AnimScene mine_name;

                            rec->life = 1.0e-7f;
                            memset(&mine_name, 0, sizeof mine_name);
                            memcpy(mine_name.name, "WPR_MINE", 9);
                            (void)pp_venue_object_spawn_node(&mine_name, NULL, -2, rec->pos, rec->owner, 1, 0);
                        } else {
                            bounce(rec, frame, 0, 0.4f);
                        }
                    } else {
                        rec->flags = (s8)(fl | 2);
                        bounce(rec, frame, 1, 15.0f);
                    }
                } else if (k == 4 || k == 6) {
                    Particle *fx;

                    explode(rec, rec->prev, mag);
                    fx = rec->particle;
                    rec->life = 1.0e-7f;
                    if (fx != NULL)
                        fx->flags = fx->flags | 0x1000u;
                } else {
                    wall_decal(rec, decal_size);
                }
            } else if (hit == NULL) {
                k = rec->kind;
                if (rec->life <= tick_dt && (k == 2 || k == 4 || k == 6)) {
                    if (k == 4 || k == 6)
                        explode(rec, rec->prev, mag);
                    else
                        explode(rec, prevp, mag);
                    if (rec->particle != NULL)
                        rec->particle->flags = rec->particle->flags | 0x1000u;
                    rec->life = 1.0e-7f;
                }
            } else {
                car_hit = 1;
            }
            if (car_hit) {
                k = rec->kind;
                rec->life = 1.0e-7f;
                if (k == 2 || k == 4 || k == 6) {
                    if (rec->particle != NULL)
                        rec->particle->flags = rec->particle->flags | 0x1000u;
                    if (rec->kind == 4 || rec->kind == 6)
                        explode(rec, rec->prev, mag);
                    else
                        explode(rec, prevp, mag);
                } else {
                    s32 amount = mag;

                    if (rec->flags & 1)
                        amount = (s32)((f32)amount * 0.35f);
                    battle_apply_damage(pl, hit, amount);
                    wall_decal(rec, decal_size);
                }
            }
        }
        /* ---------------- 6. placement + flag phase ---------------- */
        if ((rec->flags & 0x70) == 0) {
            rec->prev[0] = prevp[0];
            rec->prev[1] = prevp[1];
            rec->prev[2] = prevp[2];
        }
        {
            static const s8 res_for_kind[9] = { 2, 1, 3, -1, 7, -1, 8, 9, 1 };
            static const s8 mode_for_kind[9] = { 0, 0, 0, 2, 0, -1, 0, 1, 0 };

            kind = (u8)rec->kind;
            if (kind == 7) {
                /* ROM quirk: the ring object is only placed on the frame it is created */
                if (rec->fx_a == NULL) {
                    rec->fx_a = battle_fx_create(9, -1, 0x00800000, 0);
                    battle_place_object(rec, 1);
                }
            } else if (kind < 9 && mode_for_kind[kind] >= 0) {
                if (res_for_kind[kind] >= 0 && rec->fx_a == NULL)
                    rec->fx_a = battle_fx_create(res_for_kind[kind], -1, 0, 0);
                battle_place_object(rec, mode_for_kind[kind]);
            }
        }
        {
            s32 fl = rec->flags;

            if (fl & 0x10) {
                rec->flags = (s8)(fl & 0xFFEF);
                rec->flags = (s8)(rec->flags | 0x20);
            } else if (fl & 0x20) {
                rec->flags = (s8)(fl & 0xFFDF);
                rec->flags = (s8)(rec->flags | 0x40);
            } else if (fl & 0x40) {
                rec->flags = (s8)(fl & 0xFFBF);
            }
        }
        rec = next;
    }
}

/* the car's top-speed statistics from the bounds row of its model (dropping the boost weapon restores them) */
static void car_stats_restore(Car *car)
{
    const bounds_t *b = &ARRAY_AT(bounds, car->car_type);
    f32 f0 = b->front;
    f32 f2;
    f32 f14;

    car->BODYR_1_z = f0;
    car->BODYR_0_z = f0;
    f2 = b->rear;
    f14 = f2 < f0 ? car->BODYR_0_z : f2;
    car->colrad = sqrtf((f14 * f14 + b->side * b->side) + b->height * b->height);
}

/* Battle-mode frame update (game mode 6; the pickup pass follows). A. the shell casings fly (life, gravity x2.5, position) and are released at the end of their life.
 * B. per player: status effects when the status word is set; auto-aim for weapons 0 / 1 / 6 / 8; the weapon is dropped on the drop button or when its ammo is 0 (the boost
 * restores the car's top-speed statistics); the refire timer counts down; firing on the fire button (pressed, or held for weapon 1) makes a projectile record with the
 * per-kind launch speed / life / radius, the launch offset and a spark (mines are armed instead; weapon 1 also ejects a casing). C. the decal list is cleared, then the
 * projectiles update and the smoke trails. */
void battle_frame(void)
{
    Casing *c = casing_pool.active;
    DecalNode *d;
    s32 i;

    /* A. casings */
    while (c != NULL) {
        Casing *nx = c->link;

        c->life = c->life - tick_dt;
        if (c->life <= 0.0f) {
            scene_node_release_one((s16)c->handle);
            host_pool_node_remove(HOST_POOL(casing_pool), c);
        } else {
            c->vel[1] = c->vel[1] - force_scale * tick_dt * 2.5f;
            c->xf.pos_x = c->vel[0] * tick_dt + c->xf.pos_x;
            c->xf.pos_y = c->vel[1] * tick_dt + c->xf.pos_y;
            c->xf.pos_z = c->vel[2] * tick_dt + c->xf.pos_z;
        }
        c = nx;
    }

    /* B. players */
    for (i = 0; i < BATTLE_PLAYERS; i++) {
        CarData *pl = BATTLE_PLAYER(i);
        s32 ci = pl->pl_car;
        Car *car = BATTLE_CAR(ci);
        PlayerRec *input;
        WeaponRec *rec;
        s32 w;
        s32 spark_type = 0;
        s32 spark = 0;
        s32 am;
        f32 f0;
        s32 drop;

        if (pl->pl_flags != 0)
            battle_status_fx(pl, car, ci);
        w = pl->pl_weapon;
        if (w == 0 || w == 1 || w == 6 || w == 8)
            battle_auto_aim(pl);
        input = pl->pl_input;
        if (input == NULL)
            pp_fault("battle_frame: a player without an input record", 0);
        drop = (input->btn_reset & input->edge) != 0;
        if (!drop && pl->pl_ammo == 0) {
            if (pl->pl_weapon == 5)
                car_stats_restore(car);
            drop = 1;
        }
        if (drop) {
            pl->pl_weapon = 8;
            pl->pl_ammo = -1;
            pl->pl_aim_pitch = 0.0f;
            pl->pl_aim_yaw = 0.0f;
        }
        f0 = pl->pl_refire_time;
        if (0.0f < f0) {
            pl->pl_refire_time = f0 - tick_dt;
            f0 = pl->pl_refire_time;
        }
        if (!(f0 <= 0.0f))
            continue;
        if (pl->pl_ammo == 0)
            continue;
        w = pl->pl_weapon;
        if (w == 3) {
            if (pl->pl_held_mine_state != 0)
                continue;
            pl->pl_held_mine_state = 1;
        } else {
            PlayerRec *in2 = pl->pl_input;
            u32 a0;

            if (in2 == NULL)
                continue;
            if (w == 5)
                continue;
            a0 = in2->btn_wings;
            if ((a0 & in2->edge) == 0) {
                if (w != 1)
                    continue;
                if ((a0 & in2->cur) == 0)
                    continue;
            }
            if (car->enabled != 0)
                continue;
            if (pl->pl_active == 0)
                continue;
            if (pl->pl_excluded != 0)
                continue;
            pl->pl_fire_flash = 6;
        }
        /* create projectile record */
        rec = host_pool_alloc(HOST_POOL(weapon_pool));
        if (rec == NULL)
            continue;
        rec->hit_mask = 0;
        rec->fx_a = NULL;
        rec->fx_b = NULL;
        rec->flags = 0x10;
        rec->kind = pl->pl_weapon;
        rec->vel[2] = 0.0f;
        rec->vel[1] = 0.0f;
        rec->vel[0] = 0.0f;
        rec->age = 0.0f;
        rec->owner = pl->pl_car;
        rec->pos[0] = pl->pos[0]; rec->pos[1] = pl->pos[1]; rec->pos[2] = pl->pos[2];
        rec->prev[0] = pl->pos[0]; rec->prev[1] = pl->pos[1]; rec->prev[2] = pl->pos[2];
        mat3_copy(pl->matrix, rec->mat);
        if (rec->kind != 3)
            weapon_fire_sound(ARRAY_AT(weapon_sound, pl->pl_weapon), pl->pl_car);
        switch ((u32)rec->kind) {
        case 0:
            pl->pl_refire_time = 0.1666667f;
            rec->life = 4.0f;
            rec->radius = 0.5f;
            mat3_rotate_x(pl->pl_aim_pitch, ROWS(rec->mat));
            break;
        case 8:
            pl->pl_refire_time = 0.1666667f;
            rec->life = 4.0f;
            rec->radius = 0.5f;
            mat3_rotate_y(-pl->pl_aim_yaw, ROWS(rec->mat));
            mat3_rotate_x(pl->pl_aim_pitch, ROWS(rec->mat));
            break;
        case 2:
            spark_type = 1;
            spark = 1;
            mat3_rotate_x(0.5f, ROWS(rec->mat));
            pl->pl_refire_time = 0.1666667f;
            rec->life = 3.1666667f;
            rec->radius = 15.0f;
            rec->vel[0] = rec->mat[6] * 75.0f + pl->vel[0];
            rec->vel[1] = rec->mat[7] * 75.0f + pl->vel[1];
            rec->vel[2] = rec->mat[8] * 75.0f + pl->vel[2];
            break;
        case 4:
            spark_type = 0;
            spark = 1;
            pl->pl_refire_time = 1.0f;
            rec->life = 15.0f;
            rec->radius = 2.0f;
            rec->vel[2] = (rec->mat[8] * pl->vel[2] + (pl->vel[0] * rec->mat[6] + pl->vel[1] * rec->mat[7])) + 165.0f;
            break;
        case 6:
            spark_type = 2;
            spark = 1;
            pl->pl_refire_time = 0.1666667f;
            rec->life = 10.0f;
            rec->radius = 1.0f;
            mat3_rotate_x(pl->pl_aim_pitch, ROWS(rec->mat));
            rec->vel[0] = rec->mat[6] * 50.0f + pl->vel[0];
            rec->vel[1] = rec->mat[7] * 50.0f + pl->vel[1];
            rec->vel[2] = rec->mat[8] * 50.0f + pl->vel[2];
            break;
        case 7:
            pl->pl_refire_time = 1.0f;
            rec->life = 1.0f;
            rec->radius = 2.0f;
            break;
        case 1: {
            f32 r;
            Casing *cs;

            pl->pl_refire_time = 0.0666667f;
            rec->life = 4.0f;
            rec->radius = 0.25f;
            r = pp_rand_float_max(0.025f);
            mat3_rotate_y((r - 0.0125f) - pl->pl_aim_yaw, ROWS(rec->mat));
            r = pp_rand_float_max(0.025f);
            mat3_rotate_x((r - 0.0125f) + pl->pl_aim_pitch, ROWS(rec->mat));
            cs = host_pool_alloc(HOST_POOL(casing_pool));
            if (cs != NULL) {
                const MountVec *eject = &ARRAY_AT(ARRAY_AT(battle_mount, 1).pos, car->car_type);
                f32 e0 = 0.6f + eject->v[0];
                f32 e1 = 0.65f + eject->v[1];
                f32 e2 = -0.69f + eject->v[2];
                f32 k;

                cs->xf.pos_x = e2 * pl->matrix[6] + rec->pos[0];
                cs->xf.pos_y = e2 * pl->matrix[7] + rec->pos[1];
                cs->xf.pos_z = e2 * pl->matrix[8] + rec->pos[2];
                cs->xf.pos_x = e1 * pl->matrix[3] + cs->xf.pos_x;
                cs->xf.pos_y = e1 * pl->matrix[4] + cs->xf.pos_y;
                cs->xf.pos_z = e1 * pl->matrix[5] + cs->xf.pos_z;
                cs->xf.pos_x = e0 * pl->matrix[0] + cs->xf.pos_x;
                cs->xf.pos_y = e0 * pl->matrix[1] + cs->xf.pos_y;
                cs->xf.pos_z = e0 * pl->matrix[2] + cs->xf.pos_z;
                mat3_copy(pl->matrix, cs->xf.m);
                r = pp_rand_float_max(0.23f);
                mat3_rotate_z(r + 0.3f, ROWS(cs->xf.m));
                cs->handle = battle_scene_create(fx_res[0], &cs->xf, -1, 0);
                r = pp_rand_float_max(0.3f);
                k = 0.88f;
                cs->life = r + 0.5f;
                cs->vel[0] = cs->xf.m[3] * 28.0f + pl->vel[0];
                cs->vel[1] = cs->xf.m[4] * 28.0f + pl->vel[1];
                cs->vel[2] = cs->xf.m[5] * 28.0f + pl->vel[2];
                cs->vel[2] = cs->vel[2] * k;
                cs->vel[1] = cs->vel[1] * k;
                cs->vel[0] = cs->vel[0] * k;
            }
            break;
        }
        default:
            break;
        }
        /* launch offset */
        {
            f32 o0, o1, o2;

            w = pl->pl_weapon;
            if (w >= 8) {
                const MountVec *offset = &ARRAY_AT(weapon_offset, w);

                o0 = offset->v[0];
                o1 = offset->v[1];
                o2 = offset->v[2];
            } else {
                const MountVec *mount = &ARRAY_AT(ARRAY_AT(battle_mount, w).pos, car->car_type);
                const MountVec *offset = &ARRAY_AT(weapon_offset, w);

                o0 = mount->v[0] + offset->v[0];
                o1 = mount->v[1] + offset->v[1];
                o2 = mount->v[2] + offset->v[2];
            }
            rec->pos[0] = o2 * pl->matrix[6] + rec->pos[0];
            rec->pos[1] = o2 * pl->matrix[7] + rec->pos[1];
            rec->pos[2] = o2 * pl->matrix[8] + rec->pos[2];
            rec->pos[0] = o1 * pl->matrix[3] + rec->pos[0];
            rec->pos[1] = o1 * pl->matrix[4] + rec->pos[1];
            rec->pos[2] = o1 * pl->matrix[5] + rec->pos[2];
            rec->pos[0] = o0 * pl->matrix[0] + rec->pos[0];
            rec->pos[1] = o0 * pl->matrix[1] + rec->pos[1];
            rec->pos[2] = o0 * pl->matrix[2] + rec->pos[2];
        }
        if (spark)
            rec->particle = battle_spawn_particle(spark_type, rec->pos);
        else
            rec->particle = NULL;
        am = pl->pl_ammo;
        if (am > 0) {
            w = pl->pl_weapon;
            if (w != 5 && w != 3)
                pl->pl_ammo = (s8)(am - 1);
        }
    }

    /* C. decals, projectiles, then the smoke trails */
    d = decal_pool.active;
    while (d != NULL) {
        DecalNode *nx = d->link;

        poly_record_free(battle_poly_index(d->prim, "wall decal without a polygon record"));
        host_pool_node_remove(HOST_POOL(decal_pool), d);
        d = nx;
    }
    battle_weapons_update();
    battle_smoke_trails();
}
