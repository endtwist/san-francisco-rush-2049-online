/*
 * battle_weapons — weapon projectile helpers: sparks, ring, swept collision, homing, auto-aim, status effects.
 *
 * A weapon projectile record (WeaponRec, pool weapon_pool): next, owner car, hit mask, kind, flags, timers, radius, position, previous position, orientation,
 * spark particle and two scene-object nodes. battle_spawn_particle takes a spark node from the particle pool by type 0 to 3. battle_place_object places the record's
 * object at its position with the matrix chosen by mode and scaled by its flags. battle_sonic_ring grows the kind-7 ring and hits every live car inside once, by
 * tier (800, 400 or 200 damage) with an impulse. battle_sweep_hit tests the segment from the previous to the current position against the enemy cars and returns
 * the hit player. battle_homing_steer turns the record toward the nearest enemy in front. battle_auto_aim steers the player's aim angles toward the nearest
 * enemy in view, leading the target. battle_status_fx runs the armour timer and the shield bubble phases (grow, hold, shrink). battle_smoke_trails is the
 * smoke-trail pass that fades trail segments and emits trail quads.
 *
 * ROM: 0x8038D054 (340 bytes)  battle_spawn_particle
 * ROM: 0x8038D200 (296 bytes)  battle_place_object
 * ROM: 0x8038D498 (768 bytes)  battle_sonic_ring
 * ROM: 0x8038DA78 (868 bytes)  battle_sweep_hit
 * ROM: 0x8038DDDC (684 bytes)  battle_homing_steer
 * ROM: 0x8038F568 (976 bytes)  battle_auto_aim
 * ROM: 0x8038F938 (928 bytes)  battle_status_fx
 * ROM: 0x8038CB20 (1332 bytes)  battle_smoke_trails
 *
 * Native: the records are the typed members of the model; the pools are HostPool headers (battle_core.c). Constants the ROM loads from image-B data are the
 * floats written out.
 */
#include "battle.h"
#include "race/race_seats.h"

#define HOST_POOL(p) ((HostPool *)&(p))

/* the 3x3 identity the ROM keeps at c_identity */
static const f32 identity[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };

/* Spawn a particle node from the particle pool at pos. type 0..3 selects (flags, rise): 0 -> (1, 0.75), 1 -> (2, 0.5), 2 -> (4, 0.35), 3 -> (8, 0.025, and the
 * life 0). Returns the node or NULL. A type above 3 reads a stack word nothing in the function writes; its only caller passes 0, 1 or 2, so the path stops. */
Particle *battle_spawn_particle(s32 type, const f32 *pos)
{
    Particle *n = host_pool_alloc(HOST_POOL(particle_pool));
    f32 rise = 0.0f;

    if (n == NULL)
        return NULL;
    n->life = 0.1f;
    switch (type) {
    case 0: rise = 0.75f;  n->flags = 1; break;
    case 1: rise = 0.5f;   n->flags = 2; break;
    case 2: rise = 0.35f;  n->flags = 4; break;
    case 3: n->life = 0.0f; rise = 0.025f; n->flags = 8; break;
    default: pp_fault("battle_spawn_particle: type above 3 reads an uninitialised stack word", 0);
    }
    n->pos[0] = pos[0]; n->pos[1] = pos[1]; n->pos[2] = pos[2];
    n->last[0] = pos[0]; n->last[1] = pos[1]; n->last[2] = pos[2];
    n->quad_a[0] = pos[0]; n->quad_a[1] = pos[1]; n->quad_a[2] = pos[2];
    n->quad_b[0] = pos[0];
    n->quad_b[1] = pos[1];
    n->quad_a[1] = n->quad_a[1] - rise;
    n->quad_b[2] = pos[2];
    n->quad_b[1] = n->quad_b[1] + rise;
    return n;
}

/* Place the record's primary object (fx_a) at the record position; mode 1 copies the identity matrix, mode 2 keeps the object's, others copy the record matrix. The
 * flags & 0x70 scale the matrix's third row by 0.2 (flag 0x80 with 0x10 and kind 1 or 8, or 0x80 with kind 0) or 0.4 (kind 0, no 0x80); flag 2 adds a 0.18 rotation. */
void battle_place_object(WeaponRec *rec, s32 mode)
{
    FxNode *obj = rec->fx_a;
    s32 fl;

    obj->xf.pos_x = rec->pos[0];
    obj->xf.pos_y = rec->pos[1];
    obj->xf.pos_z = rec->pos[2];
    if (mode == 1)
        mat3_copy(identity, obj->xf.m);
    else if (mode != 2)
        mat3_copy(rec->mat, obj->xf.m);
    fl = rec->flags;
    if (fl & 0x70) {
        s32 scale_by_fifth = 0;
        s32 scale_by_two_fifths = 0;

        if ((fl & 0x80) && (fl & 0x10)) {
            s32 k = rec->kind;

            if (k == 1 || k == 8)
                scale_by_fifth = 1;
            else if (k == 0)
                scale_by_fifth = 1;
        } else {
            if (rec->kind == 0) {
                if (fl & 0x80)
                    scale_by_fifth = 1;
                else
                    scale_by_two_fifths = 1;
            }
        }
        if (scale_by_fifth || scale_by_two_fifths) {
            f32 s = scale_by_fifth ? 0.2f : 0.4f;

            obj->xf.m[6] = obj->xf.m[6] * s;
            obj->xf.m[7] = obj->xf.m[7] * s;
            obj->xf.m[8] = obj->xf.m[8] * s;
            fl = rec->flags;
        }
    }
    if (fl & 2)
        mat3_rotate_x(0.18f, (f32 (*)[3])obj->xf.m);
}

/* Kind-7 expanding ring: the radius is the scale of the ring object's scene node; tier r <= 8: 800 damage, x1.0; r <= 20: 400, x0.6; else 200, x0.5. Each live car
 * (by loop index: cars[i].respawn == -1, active, not the owner, not yet in the hit mask) within (4r)^2 of the ring centre is hit once: its bit joins the mask, it takes
 * the damage and an impulse (330000 * the unit direction, +66000 up) * tier, rotated by the car's frame, added to the car's centre force and (with the vertical
 * component zeroed) to its centre moment. */
void battle_sonic_ring(WeaponRec *rec)
{
    CarData *src = BATTLE_PLAYER(rec->owner);
    FxNode *obj = rec->fx_a;
    f32 r = ARRAY_AT(models, obj->handle).scaleA;
    f32 tier;
    s32 dmg;
    f32 cx, cy, cz;
    s32 i;

    if (r <= 8.0f) {
        tier = 1.0f;
        dmg = 800;
    } else if (r <= 20.0f) {
        tier = 0.6f;
        dmg = 400;
    } else {
        tier = 0.5f;
        dmg = 200;
    }
    cx = obj->xf.pos_x;
    cy = rec->fx_a->xf.pos_y;
    cz = rec->fx_a->xf.pos_z;
    if (BATTLE_PLAYERS <= 0)
        return;
    i = 0;
    for (;;) {
        CarData *t = BATTLE_PLAYER(i);
        s32 car = t->pl_car;

        if (car != rec->owner && ARRAY_AT(cars, i).respawn == -1 && t->pl_active != 0 && (rec->hit_mask & (1 << car)) == 0) {
            f32 dx = t->pos[0] - cx;
            f32 dy = t->pos[1] - cy;
            f32 dz = t->pos[2] - cz;
            f32 d2 = dz * dz + (dx * dx + dy * dy);
            f32 reach = r * 4.0f;

            if (d2 <= reach * reach) {
                f32 v[3];
                f32 o[3];
                f32 d;
                Car *c;

                rec->hit_mask = (s8)(rec->hit_mask | (1 << t->pl_car));
                battle_apply_damage(src, t, dmg);
                d = sqrtf(d2);
                v[2] = (dz / d) * 330000.0f * tier;
                v[1] = ((dy / d) * 330000.0f + 66000.0f) * tier;
                v[0] = (dx / d) * 330000.0f * tier;
                mat3_mul_vec3(v, o, t->matrix);
                c = BATTLE_CAR(t->pl_car);
                c->CENTERFORCE_x = o[0] + c->CENTERFORCE_x;
                c->CENTERFORCE_y = o[1] + c->CENTERFORCE_y;
                c->CENTERFORCE_z = o[2] + c->CENTERFORCE_z;
                o[1] = 0.0f;
                c->CENTERMOMENT_x = o[0] + c->CENTERMOMENT_x;
                c->CENTERMOMENT_y = o[1] + c->CENTERMOMENT_y;
                c->CENTERMOMENT_z = o[2] + c->CENTERMOMENT_z;
            }
        }
        i++;
        if (!(i < BATTLE_PLAYERS))
            break;
    }
}

/* Swept collision of the segment prev -> the record position against every enemy car (by loop index: cars[i].respawn == -1, active, alive); returns the hit
 * player or NULL. Plane parameter t = ((P-prev).n) / (D.n) with n = (-Dx, 0, -Dz); accept 0 <= t <= t_best (t_best starts 1.0); the hit point H must satisfy
 * -radius <= (H-P).y <= 3.5+radius and |(H-P).xz| <= radius+6.75-0.5. A shielded (weapon 5) target inside 1.35 radians of straight ahead sets flag 1. The record
 * position snaps to H. Kind 3 never collides. */
CarData *battle_sweep_hit(WeaponRec *rec, const f32 *prev)
{
    f32 dx, dy, dz, nx, ny, nz, den, tbest;
    CarData *hit = NULL;
    s32 i;

    if (rec->kind == 3)
        return NULL;
    dx = rec->pos[0] - prev[0];
    dy = rec->pos[1] - prev[1];
    dz = rec->pos[2] - prev[2];
    nx = -dx;
    ny = 0.0f;
    nz = -dz;
    den = nz * dz + (dx * nx + dy * ny);
    if (fabsf(den) < 0.001f)
        return NULL;
    tbest = 1.0f;
    if (BATTLE_PLAYERS <= 0)
        return NULL;
    i = 0;
    for (;;) {
        CarData *t = BATTLE_PLAYER(i);

        if (t->pl_car != rec->owner && ARRAY_AT(cars, i).respawn == -1 && t->pl_active != 0 && ARRAY_AT(cars, i).enabled == 0) {
            f32 ex = t->pos[0] - prev[0];
            f32 ey = t->pos[1] - prev[1];
            f32 ez = t->pos[2] - prev[2];
            f32 tt = (nz * ez + (ex * nx + ey * ny)) / den;

            if (!(tt < 0.0f) && !(tbest < tt)) {
                f32 hx = dx * tt + prev[0];
                f32 hy = dy * tt + prev[1];
                f32 hz = dz * tt + prev[2];
                f32 rx = hx - t->pos[0];
                f32 ry = hy - t->pos[1];
                f32 rz = hz - t->pos[2];
                f32 rad = rec->radius;

                if (!(ry < -rad) && !(3.5f + rad < ry)) {
                    f32 dist = sqrtf(rz * rz + rx * rx);

                    if (!((rad + 6.75f) - 0.5f < dist)) {
                        if (t->pl_weapon == 5) {
                            f32 v[3];
                            f32 o[3];
                            f32 ang;

                            v[0] = prev[0] - rec->pos[0];
                            v[1] = prev[1] - rec->pos[1];
                            v[2] = prev[2] - rec->pos[2];
                            mat3_mul_vec3(v, o, t->matrix);
                            ang = fabsf(pp_atan2f(o[0], o[2]));
                            if (ang < 1.35f)
                                rec->flags = (s8)(rec->flags | 1);
                        }
                        hit = t;
                        tbest = tt;
                        rec->pos[0] = hx;
                        rec->pos[1] = hy;
                        rec->pos[2] = hz;
                    }
                }
            }
        }
        i++;
        if (!(i < BATTLE_PLAYERS))
            break;
    }
    return hit;
}

/* Homing steer: the nearest enemy car (alive, active, not excluded, other team) whose position in the record's frame lies in the forward pyramid z >= 0,
 * |x| <= z, |y| <= z and closer than 2000; turns the record matrix by -/+0.04 (about y, x > 0 / else) and +/-0.03 (about x, y > 0 / else). */
void battle_homing_steer(WeaponRec *rec)
{
    f32 best = 2000.0f;
    f32 bx = 0.0f;
    f32 by = 0.0f;
    s32 i = 0;

    if (BATTLE_PLAYERS > 0) {
        do {
            CarData *t = BATTLE_PLAYER(i);
            s32 car = t->pl_car;
            s32 own = rec->owner;

            if (car != own && ARRAY_AT(team_table, own) != ARRAY_AT(team_table, car) && BATTLE_CAR(car)->enabled == 0 && t->pl_active != 0 &&
                t->pl_excluded == 0) {
                f32 v[3];
                f32 o[3];
                f32 x, y, z;

                v[0] = t->pos[0] - rec->pos[0];
                v[1] = t->pos[1] - rec->pos[1];
                v[2] = t->pos[2] - rec->pos[2];
                mat3_mul_vec3(v, o, rec->mat);
                z = o[2];
                x = o[0];
                y = o[1];
                if (!(z < 0.0f) && !(x < -z) && !(z < x) && !(y < -z) && !(z < y)) {
                    f32 d = sqrtf(z * z + (x * x + y * y));

                    if (!(best <= d)) {
                        best = d;
                        bx = x;
                        by = y;
                    }
                }
            }
            i++;
        } while (i < BATTLE_PLAYERS);
    }
    if (best < 2000.0f) {
        if (0.0f < bx)
            mat3_rotate_y(-0.04f, (f32 (*)[3])rec->mat);
        else
            mat3_rotate_y(0.04f, (f32 (*)[3])rec->mat);
        if (0.0f < by)
            mat3_rotate_x(0.03f, (f32 (*)[3])rec->mat);
        else
            mat3_rotate_x(-0.03f, (f32 (*)[3])rec->mat);
    }
}

/* Auto-aim: for each enemy car, lead the target by -(lead) along the player's matrix row 1, where lead = the weapon offset's y (+ the car model's mount y when
 * the weapon is below 8); keep the nearest (by local z <= 2000) inside |x| <= z/2, |y| <= z, z >= 0 and steer the aim angles yaw (atan(x, z)) and pitch
 * (atan(y, z)) toward it in 0.01 steps (toward 0 when nothing is in view). */
void battle_auto_aim(CarData *pl)
{
    f32 best = 2000.0f;
    f32 yaw_t = 0.0f;
    f32 pitch_t = 0.0f;
    f32 f0;
    s32 i = 0;

    if (BATTLE_PLAYERS > 0) {
        do {
            CarData *t = BATTLE_PLAYER(i);
            s32 car = t->pl_car;
            s32 own = pl->pl_car;

            if (car != own && ARRAY_AT(team_table, own) != ARRAY_AT(team_table, car) && BATTLE_CAR(car)->enabled == 0 && t->pl_active != 0 &&
                t->pl_excluded == 0) {
                f32 v[3];
                f32 o[3];
                s32 w = pl->pl_weapon;
                f32 lead, x, y, z;
                f32 rx = t->pos[0] - pl->pos[0];
                f32 ry = t->pos[1] - pl->pos[1];
                f32 rz = t->pos[2] - pl->pos[2];

                if (w < 8) {
                    u32 model = BATTLE_CAR(pl->pl_car)->car_type;
                    f32 a = ARRAY_AT(ARRAY_AT(battle_mount, w).pos, model).v[1];
                    f32 b = ARRAY_AT(weapon_offset, w).v[1];

                    lead = (a + b) * -1.0f;
                } else {
                    lead = ARRAY_AT(weapon_offset, w).v[1] * -1.0f;
                }
                v[0] = pl->matrix[3] * lead + rx;
                v[1] = pl->matrix[4] * lead + ry;
                v[2] = pl->matrix[5] * lead + rz;
                mat3_mul_vec3(v, o, pl->matrix);
                z = o[2];
                if (!(z < 0.0f)) {
                    x = o[0];
                    if (!(x < z * -0.5f) && !(z * 0.5f < x)) {
                        y = o[1];
                        if (!(y < -z) && !(z < y) && !(best < z)) {
                            best = z;
                            yaw_t = pp_atan2f(x, z);
                            pitch_t = pp_atan2f(o[1], o[2]);
                        }
                    }
                }
            }
            i++;
        } while (i < BATTLE_PLAYERS);
    }
    f0 = pl->pl_aim_yaw;
    if (yaw_t < f0)
        pl->pl_aim_yaw = f0 - 0.01f;
    else if (f0 < yaw_t)
        pl->pl_aim_yaw = f0 + 0.01f;
    f0 = pl->pl_aim_pitch;
    if (pitch_t < f0)
        pl->pl_aim_pitch = f0 - 0.01f;
    else if (f0 < pitch_t)
        pl->pl_aim_pitch = f0 + 0.01f;
}

/* The shield bubble ends: its phase timer stops, status bits 1 to 4 clear (the ROM masks with -0x1F: bit 0 stays), its object is released */
static void shield_end(CarData *pl, ShieldBubble *bubble)
{
    pl->pl_shield_phase_time = 0.0f;
    pl->pl_flags = pl->pl_flags & 0xFFFFFFE1u;
    if (bubble->handle != -1) {
        scene_node_release_one((s16)bubble->handle);
        bubble->handle = -1;
    }
}

/* Status effects of a player (flags: bit 0 armour, bit 1 shield bubble, 3 grow, 4 hold, 5 shrink phase bits 8 / 4 / 0x10). Armour: the timer runs down by the
 * frame time; at <= 0 or the car's death the flash state becomes 2, the alpha 0x10 and the fade timer 0.666667. Shield bubble: the object (resource hud_res[5], made
 * on demand and coloured white, with the armour alpha at least 0x30 while armoured) follows the player, spins, and runs a grow / hold / shrink phase machine on
 * the phase timer and the scale (maximum per car model); it ends by clearing bits 0x1E and releasing the object. */
void battle_status_fx(CarData *pl, Car *car, s32 car_index)
{
    u32 col = 0xFFFFFFFFu;
    ShieldBubble *bubble;
    u32 flags;
    s32 a;

    if (pl->pl_flags & 1u) {
        if (pl->pl_armour_state != 2) {
            s32 expire = 0;

            pl->pl_status_time = pl->pl_status_time - tick_dt;
            if (pl->pl_status_time <= 0.0f) {
                pl->pl_status_time = 0.0f;
                expire = 1;
            } else if (car->enabled != 0) {
                pl->pl_status_time = 0.0f;
                expire = 1;
            }
            if (expire) {
                pl->pl_armour_state = 2;
                pl->pl_armour_alpha = 0x10;
                pl->pl_armour_fade_time = 0.666667f;
            }
        }
    }
    flags = pl->pl_flags;
    if (!(flags & 2u))
        return;
    bubble = &ARRAY_AT(shield_bubble, car_index);
    if (car->enabled != 0) {
        shield_end(pl, bubble);
        return;
    }
    bubble->xf.pos_x = pl->pos[0];
    bubble->xf.pos_y = pl->pos[1];
    bubble->xf.pos_z = pl->pos[2];
    mat3_copy(pl->matrix, bubble->xf.m);
    mat3_rotate_x(pl->pl_shield_spin, (f32 (*)[3])bubble->xf.m);
    pl->pl_shield_spin = pl->pl_shield_spin - 0.005f;
    pl->pl_shield_phase_time = pl->pl_shield_phase_time - tick_dt;
    if (pl->pl_shield_phase_time <= 0.0f) {
        flags = pl->pl_flags;
        if (flags & 8u) {
            f32 f0 = pl->pl_shield_scale;
            f32 f2 = ARRAY_AT(battle_ovl_shield_max_scale, car->car_type).scale;

            if (f2 <= f0) {
                u32 w = flags & ~8u;

                pl->pl_flags = w;
                pl->pl_shield_scale = f2;
                pl->pl_flags = w | 4u;
                pl->pl_shield_phase_time = 30.0f;
            } else {
                pl->pl_shield_scale = f0 + 0.05f;
                f2 = ARRAY_AT(battle_ovl_shield_max_scale, car->car_type).scale;
                if (f2 < pl->pl_shield_scale)
                    pl->pl_shield_scale = f2;
                pl->pl_shield_phase_time = 0.0333333f;
            }
        } else if (flags & 0x10u) {
            f32 f0 = pl->pl_shield_scale;

            if (f0 <= 0.06f) {
                shield_end(pl, bubble);
                return;
            }
            pl->pl_shield_scale = f0 - 0.05f;
            pl->pl_shield_phase_time = 0.0333333f;
        } else {
            u32 w = flags & ~4u;

            pl->pl_flags = w;
            pl->pl_flags = w | 0x10u;
            pl->pl_shield_phase_time = 0.0333333f;
        }
    }
    for (a = 0; a < 3; a++) {
        s32 k = a * 3;

        bubble->xf.m[k + 0] = bubble->xf.m[k + 0] * pl->pl_shield_scale;
        bubble->xf.m[k + 1] = bubble->xf.m[k + 1] * pl->pl_shield_scale;
        bubble->xf.m[k + 2] = bubble->xf.m[k + 2] * pl->pl_shield_scale;
    }
    if (bubble->handle == -1)
        bubble->handle = battle_scene_create(hud_res[5], &bubble->xf, -1, 0x00802000);
    if (pl->pl_flags & 1u) {
        u32 alpha = pl->pl_armour_alpha;

        col = (col & 0xFFFFFF00u) | (alpha < 0x30 ? 0x30 : alpha);
    }
    scene_node_color_set((s16)bubble->handle, &col);
}

/* Smoke-trail pass (the end of the frame update):
 *  1. trail segments: life counts down; when the owning particle is flagged 0x1000 the life clamps to 0.2; below 0.2 the segment fades: every 1/30 s (or every
 *     frame if the particle has flag 8) its alpha drops by 0x17, and it is freed when the alpha is below 0x17;
 *  2. particles: flag 0x1000 frees the particle; while the life is >= 0 it counts down and (flag 0x10, no 0x2000) re-centres its quad on its position; when it
 *     expires and flag 0x10 is set it emits one trail quad (colour / size by the type flag 1 / 2 / 4 / 8, the life halved with 3 or more players). */
void battle_smoke_trails(void)
{
    TrailSeg *seg = trail_pool.active;
    Particle *p;

    while (seg != NULL) {
        TrailSeg *next = seg->link;
        f32 f0;
        s32 dead = 0;

        seg->life = seg->life - tick_dt;
        f0 = seg->life;
        if (f0 <= 0.0f) {
            dead = 1;
        } else {
            if (seg->owner->flags & 0x1000u) {
                seg->life = 0.2f;
                f0 = seg->life;
            }
            if (f0 <= 0.2f) {
                seg->fade = seg->fade - tick_dt;
                if (seg->fade <= 0.0f) {
                    u32 alpha;

                    if (seg->owner->flags & 8u)
                        seg->fade = 0.0f;
                    else
                        seg->fade = 0.0333333f;
                    alpha = seg->color & 0xFFu;
                    if (alpha < 0x17) {
                        dead = 1;
                    } else {
                        seg->color = (seg->color & 0xFFFFFF00u) | (alpha - 0x17);
                        poly_record_set(battle_poly_index(seg->prim, "trail segment without a polygon record"), 0, NULL, 0, &seg->color, 0, 0);
                    }
                }
            }
        }
        if (dead) {
            poly_record_free(battle_poly_index(seg->prim, "trail segment without a polygon record"));
            host_pool_node_remove(HOST_POOL(trail_pool), seg);
        }
        seg = next;
    }

    p = particle_pool.active;
    while (p != NULL) {
        Particle *next = p->link;
        u32 flags = p->flags;
        f32 f0;

        if (flags & 0x1000u) {
            p->flags = flags & ~0x1000u;
            host_pool_node_remove(HOST_POOL(particle_pool), p);
            p = next;
            continue;
        }
        f0 = p->life;
        if (0.0f <= f0) {
            f32 rise;

            p->life = f0 - tick_dt;
            if ((flags & 0x2000u) || !(flags & 0x10u)) {
                p = next;
                continue;
            }
            p->quad_a[0] = p->pos[0];
            p->quad_b[0] = p->pos[0];
            p->quad_a[1] = p->pos[1];
            p->quad_b[1] = p->pos[1];
            p->quad_a[2] = p->pos[2];
            p->quad_b[2] = p->pos[2];
            if (flags & 1u)
                rise = 0.75f;
            else if (flags & 2u)
                rise = 0.5f;
            else if (flags & 4u)
                rise = 0.35f;
            else
                rise = 0.025f;
            p->quad_a[1] = p->quad_a[1] - rise;
            p->quad_b[1] = p->quad_b[1] + rise;
            p = next;
            continue;
        }
        if (!(flags & 0x10u)) {
            p = next;
            continue;
        }
        if (!(flags & 0x2000u))
            p->flags = flags | 0x2000u;
        if (race_local_humans() < 3)   /* the trail density of the views on this machine (race_seats.h) */
            p->life = 0.0333333f;
        else
            p->life = 0.1f;
        p->flags = p->flags & 0xFFFFFFEFu;
        {
            TrailSeg *s = host_pool_alloc(HOST_POOL(trail_pool));
            f32 q[12];
            f32 size;
            s32 row;
            PolyRecord *h;

            if (s == NULL) {
                p = next;
                continue;
            }
            flags = p->flags;
            if (flags & 1u) {
                s->life = 0.75f;
                size = 0.75f;
                row = 0;
            } else if (flags & 2u) {
                s->life = 0.5f;
                size = 0.5f;
                row = 1;
            } else if (flags & 4u) {
                s->life = 0.25f;
                size = 0.35f;
                row = 2;
            } else {
                s->life = 0.16f;
                size = 0.025f;
                row = 3;
            }
            s->color = battle_color_word(ARRAY_AT(battle_ovl_trail_colour, row).r, ARRAY_AT(battle_ovl_trail_colour, row).g,
                                         ARRAY_AT(battle_ovl_trail_colour, row).b, ARRAY_AT(battle_ovl_trail_colour, row).a);
            if (!(race_local_humans() < 3))
                s->life = s->life * 0.5f;
            if (p->flags & 8u)
                s->fade = 0.0f;
            else
                s->fade = 0.0333333f;
            s->owner = p;
            q[0] = p->quad_a[0]; q[1] = p->quad_a[1]; q[2] = p->quad_a[2];
            q[3] = p->quad_b[0]; q[4] = p->quad_b[1]; q[5] = p->quad_b[2];
            q[6] = p->pos[0]; q[7] = p->pos[1] + size; q[8] = p->pos[2];
            q[9] = p->pos[0]; q[10] = p->pos[1] - size; q[11] = p->pos[2];
            h = battle_poly_record(prim_alloc(4, (const Vec3 *)q, 0, &s->color, 0x120F, 0));
            s->prim = h;
            if (h != NULL) {
                p->quad_b[0] = q[6];
                p->quad_b[1] = q[7];
                p->quad_b[2] = q[8];
                p->quad_a[0] = q[9];
                p->quad_a[1] = q[10];
                p->last[0] = p->pos[0];
                p->last[1] = p->pos[1];
                p->last[2] = p->pos[2];
                p->quad_a[2] = q[11];
            } else {
                host_pool_node_remove(HOST_POOL(trail_pool), s);
            }
        }
        p = next;
    }
}
