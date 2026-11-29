/*
 * respawn — car reset and respawn.
 *
 * race_car_reset(action, index) resets one car (race_car_reset.c). Action 0 resets it in place, with the camera back to the slot's setting. Any other
 * value respawns it with the replay or attract camera. Action 2 takes the car out of the race when the elimination rule byte (elimination_rule) is
 * set. Otherwise the car's forces are cleared and it is re-placed with race_respawn_place; the sim run flag is then set. race_respawn_place puts the
 * car back on the road: it places it at its route point, orients it along the path and sets its checkpoint.
 *
 * ROM: 0x800D3B28 (4700 bytes)  race_respawn_place
 *
 * race_respawn_place puts a car back on the road. Called by race_car_reset with the car.
 *
 * Car fields: slot the slot; resurrect_velocity the time of the last placement (0 = first placement of the race); reset_requested "reset requested";
 * index; clock the car clock; respawn_pos_x / respawn_pos_y / respawn_pos_z the placement position; resurrect_uvs_00 the orientation block; grid_pos_x / y / z the grid
 * offset; speed the speed after placement; last_cp / next_cp the current and next checkpoint. The record game_car[slot] holds the route of the car
 * (the high half of its route word). The slot records slots[slot] (kind 6 = battle arena: places on the arena node graph).
 *
 * Native: the cars are cars[] (Car), the records game_car[] (CarData), the node graph road_graph.branches (RoadBranch records with their point runs),
 * the route lists routes[k].points and the point table route_pts: road_data_load's typed tables, read in place (native/track_b6.h). The
 * checkpoints are checkpoints[]: cp_first_point names a route's first point of a section, cp_node_window a road node's section window.
 * The converted callees (syminit, respawn_node_select, car_route_marker_init, matrix_heading, mat3_rot02, mat3_copy, make_quat_from_uvs,
 * vec3_mul_mat3) are called directly, as are trk_surface_probe_poly (on local copies of the position and matrix), car_orient_on_path,
 * path_nearest_point, path_dist_to_section, path_pos_advance, the ROM sin and cos and race_passed_checkpoint; the walkers take the branch records
 * as a view (road_view). The unsigned-byte -> float conversions of the route speed keep no +2^32 fix (a byte is never negative). The constants are the
 * ROM's rodata floats (attract_start_speed_scale .. route_start_speed_scale, respawn_far_distance, maxspd) under the names of their use, the lui immediates
 * (2.0, 3.0, 10.0, 20.0, 1.5) are literals.
 *
 */
#include <math.h>
#include <stdlib.h>
#include "pp_rt.h"
#include "native/types.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/track_b6.h"
#include "race/race.h"
#include "race/race_seats.h"
s32 viDeadlinePassed(void);   /* boot/boot_vi.c */

void race_respawn_place(Car *car);
void race_passed_checkpoint(Car *car, f32 t);
void pp_syminit(Car *car);
void pp_respawn_node_select(Car *car, s32 *out_path, s32 *out_node);
void car_route_marker_init(const Car *car, s16 point);
void pp_matrix_heading(const f32 *m, f32 *out);
void mat3_rot02(f32 sine, f32 cosine, f32 (*m)[3]);
void (mat3_copy)(const f32 *src, f32 *dst);
void make_quat_from_uvs(const f32 (*m)[3], f32 *q);
void vec3_mul_mat3(const f32 *vec, f32 *out, const f32 *mat);
void car_orient_on_path(s32 mode, s32 idx, s32 path, f32 (*m)[3]);
s16 path_nearest_point(const RoadPoint *pos, s16 set);
s32 path_dist_to_section(const RoadView *road, s32 mode, s32 path, s32 point, s32 sec);
void path_pos_advance(const RoadView *road, s32 mode, s32 segment, s32 distance, s32 increment, s32 *out_segment, s32 *out_distance);
const CollPoly *trk_surface_probe_poly(f32 pos[3], f32 out[3], f32 mat[9]);   /* camera/trk_surface_probe.c */
float lib_rom_sinf(float x);   /* libultra __sinf, __cosf (native/host.c) */
float lib_rom_cosf(float x);

_Static_assert(offsetof(Car, resurrect_uvs_22) == offsetof(Car, resurrect_uvs_00) + 8 * sizeof(f32) && offsetof(Car, resurrect_uvs_12) == offsetof(Car, resurrect_uvs_00) + 5 * sizeof(f32),
               "the orientation block is not nine consecutive floats");

/* the orientation of the car's block on point `idx` of path `path`: mode 0 reads the route list `path`, any other mode the road node `path`, path < 0 the point table */
static void orient_on_path(Car *car, s32 mode, s32 idx, s32 path)
{
    car_orient_on_path(mode, idx, path, (f32 (*)[3])&car->resurrect_uvs_00);
}

/* the point of route list 0 nearest to the point (x, y, z) */
static s16 nearest_route_point(s32 x, s32 y, s32 z)
{
    RoadPoint pos;

    pos.x = (s16)x;
    pos.y = (s16)y;
    pos.z = (s16)z;
    return path_nearest_point(&pos, 0);
}

static s32 dist_to_section(s32 mode, s32 path, s32 point, s32 sec)
{
    RoadView road = road_view();

    return path_dist_to_section(&road, mode, path, point, sec);
}

static void pos_advance(s32 mode, s32 segment, s32 distance, s32 increment, s32 *out_segment, s32 *out_distance)
{
    RoadView road = road_view();

    path_pos_advance(&road, mode, segment, distance, increment, out_segment, out_distance);
}

/* the rodata floats of the placement, by use */
#define ATTRACT_START_SPEED_SCALE  attract_start_speed_scale.value   /* attract: route speed * this / 2 */
#define DIST_SCALE_COLLIDABLE      respawn_dist_scale_collidable.value   /* travel distance scale of a car that had collisions on */
#define DIST_SCALE_PLAIN           respawn_dist_scale_plain            /* ... of a car that had none */
#define SETTLE_TIME_RACE           respawn_settle_time_race.value   /* settle time of the race modes (5, 0, 1, 3, 2) */
#define ARENA_START_SPEED_SCALE    arena_start_speed_scale.value   /* arena: route speed * this */
#define ROUTE_START_SPEED_SCALE    route_start_speed_scale.value   /* route: route speed * this */
#define ARENA_RELOCATE_MODE        cheat_resurrect_in_place            /* nonzero: a battle car is dropped where it is */
#define MAX_START_SPEED            maxspd
#define FAR_DISTANCE               respawn_far_distance

static int mode_is(s32 m, s32 a, s32 b, s32 c, s32 d) { return m == a || m == b || m == c || m == d; }
static int mode_is3(s32 m, s32 a, s32 b, s32 c) { return m == a || m == b || m == c; }

static void zero_grid(Car *car)
{
    car->grid_pos_x = 0.0f;
    car->grid_pos_y = 0.0f;
    car->grid_pos_z = 0.0f;
}

/* the grid offset of row `row` of the table grid_ofs */
static void set_grid(Car *car, s32 row)
{
    const grid_ofs_t *g = grid_row(row);   /* rows past the original's 12: the seats past 6 (race_seats.h) */

    car->grid_pos_x = g->x;
    car->grid_pos_y = g->y;
    car->grid_pos_z = g->z;
}

/* the placement position: x, y + 3.0, z */
static void place_at(Car *car, s32 x, s32 y, s32 z)
{
    car->respawn_pos_x = (f32)x;
    car->respawn_pos_y = (f32)y + 3.0f;
    car->respawn_pos_z = (f32)z;
}

/* the branch record of road node `node` */
static const RoadBranch *node_branch(s32 node)
{
    RoadView road = road_view();

    return road_branch(&road, node);
}

/* point idx of the run of road node `node` */
static void node_point(s32 node, s32 idx, s32 *x, s32 *y, s32 *z)
{
    const RoadPoint *p = branch_point(node_branch(node), idx);

    *x = p->x;
    *y = p->y;
    *z = p->z;
}

/* point idx of route list `route` */
static void set_point(s32 route, s32 idx, s32 *x, s32 *y, s32 *z)
{
    const NlRoutePt8 *p = route_list_point(route, idx);

    *x = p->x;
    *y = p->y;
    *z = p->z;
}

/* the speed byte of point idx of route list `route` */
static f32 route_speed(s32 route, s32 idx)
{
    return (f32)route_list_point(route, idx)->speed;
}

static void checkpoint(Car *car)
{
    if (viDeadlinePassed() == 0)
        race_passed_checkpoint(car, car->clock);
}

void race_respawn_place(Car *car)
{
    f32 head;
    f32 head2;
    f32 probe[4];
    s32 node;
    s32 idx;
    s32 node2;
    s32 idx2;
    f32 vec[3];
    f32 save[3];
    s32 slot = car->slot;
    s32 arena;
    s32 relocate;
    f32 placed;
    CarData *rec;
    s32 settled = 0;   /* the car was placed by the arena relocation: only the tail runs */

    if (elimination_rule != 0 && car->resurrect_velocity != 0.0f && car->reset_requested == 0)
        return;
    car->reset_requested = 0;
    arena = ARRAY_AT(slots, slot).kind == 6;
    if (arena) {
        if (car->clock < ARRAY_AT(arena_last_placed, car->slot))
            ARRAY_AT(arena_last_placed, car->slot) = 0.0f;
    }
    relocate = 0;
    if (arena && car->index == 0 && ARENA_RELOCATE_MODE != 0) {
        f32 now = car->clock;

        if (ARRAY_AT(arena_last_placed, car->slot) + 2.0f < now && elimination_rule == 0) {
            relocate = 1;
            ARRAY_AT(arena_last_placed, car->slot) = now;
        }
    }
    placed = car->resurrect_velocity;
    car->index = 0;

    if (placed == 0.0f) {
        /* first placement of the race: keep the grid position */
        s32 mode;

        car->init_pos[0] = car->resurrect_pos_x;
        car->init_pos[1] = car->resurrect_pos_y;
        car->init_pos[2] = car->resurrect_pos_z;
        (mat3_copy)(&car->resurrect_uvs_00, &car->inituv_0);
        mode = game_mode;
        if (mode == 6 || mode == 4 || mode == 5 || (!arena && car->camera >= 6 && !grid_row_is_race_seat(car->camera)))
            zero_grid(car);
        else
            set_grid(car, car->camera);
        car->respawn = -1;
        pp_syminit(car);
        if (gstate & 8) {
            /* attract: start at the route's speed for the current section */
            s32 route = (s16)((u32)ARRAY_AT(game_car, slot).route >> 16);
            s32 sec = cp_first_point(&ARRAY_AT(checkpoints, car->last_cp), route);
            s32 v = pp_f2i_s32(route_speed(route, sec) * ATTRACT_START_SPEED_SCALE / 2.0f);
            f32 fv;

            car->speed = v;
            fv = (f32)v;
            car->TIREV_0_z = fv;
            car->V_z = fv;
            car->TIREV_1_z = (f32)v;
            car->tire0_angvel = car->TIREV_0_z / car->tire0_tradius;
            car->TIREV_2_z = (f32)v;
            car->tire1_angvel = car->TIREV_1_z / car->tire1_tradius;
            car->TIREV_3_z = (f32)v;
            car->tire2_angvel = car->TIREV_2_z / car->tire2_tradius;
            car->tire3_angvel = car->TIREV_3_z / car->tire3_tradius;
        }
        ARRAY_AT(cars, slot).selected = 1;
        return;
    }

    rec = &ARRAY_AT(game_car, slot);
    if (relocate) {
        /* arena: drop the car where it is, facing along the ground */
        const CollPoly *hit;
        s32 blocked;
        f32 s, c;
        f32 probe_pos[3];
        f32 probe_mat[9];

        car->speed = 0;
        car->respawn_pos_x = car->RWR[0];
        car->respawn_pos_y = car->RWR[1];
        car->respawn_pos_z = car->RWR[2];
        pp_matrix_heading(&car->reckon_UV_00, &head);
        head = -head;
        /* the probe moves its position through four tries and writes the road matrix: both go in and come back */
        memcpy(probe_pos, &car->respawn_pos_x, sizeof probe_pos);
        memcpy(probe_mat, &car->resurrect_uvs_00, sizeof probe_mat);
        hit = trk_surface_probe_poly(probe_pos, probe, probe_mat);
        memcpy(&car->respawn_pos_x, probe_pos, sizeof probe_pos);
        memcpy(&car->resurrect_uvs_00, probe_mat, sizeof probe_mat);
        if (hit != NULL) {
            if (hit->type & 0x2000) {
                blocked = 1;
            } else {
                pp_matrix_heading(&car->resurrect_uvs_00, &head2);
                s = lib_rom_sinf(head + head2);
                c = lib_rom_cosf(head + head2);
                mat3_rot02(-s, c, (f32 (*)[3])&car->resurrect_uvs_00);
                blocked = 0;
            }
        } else {
            s = lib_rom_sinf(head);
            c = lib_rom_cosf(head);
            /* the orientation block becomes the identity (c_identity) */
            car->resurrect_uvs_00 = 1.0f; car->resurrect_uvs_01 = 0.0f; car->resurrect_uvs_02 = 0.0f;
            car->resurrect_uvs_10 = 0.0f; car->resurrect_uvs_11 = 1.0f; car->resurrect_uvs_12 = 0.0f;
            car->resurrect_uvs_20 = 0.0f; car->resurrect_uvs_21 = 0.0f; car->resurrect_uvs_22 = 1.0f;
            mat3_rot02(-s, c, (f32 (*)[3])&car->resurrect_uvs_00);
            blocked = 0;
        }
        if (!blocked) {
            car->flags = car->flags & ~0x10u;
            car->enabled = 0;
            car->respawn_pos_y = car->respawn_pos_y + 10.0f;
            car->grid_pos_z = 0.0f;
            car->grid_pos_y = 0.0f;
            car->grid_pos_x = 0.0f;
            settled = 1;
        }
    }

    if (!settled) {
        f32 scale = rec->collidable ? DIST_SCALE_COLLIDABLE : DIST_SCALE_PLAIN;
        s32 mode;
        f32 gap;
        f32 spd;
        s32 dist;
        s32 nxc;
        s32 on_node = 0;   /* the arena node was a spawn node: placed, only the tail runs */

        car->done_a = 0;
        rec->pl_active = car->done_a;
        car->done_b = 0;
        rec->collidable = car->done_b;
        rec->collide_count = -1;
        rec->collide_state = -1;
        rec->collide_time = car->clock;
        car->hide_car = 1;

        if (arena) {
            pp_respawn_node_select(car, &node, &idx);
            if (node >= 0 && node_branch(node)->type == 2) {
                s32 x, y, z;

                node_point(node, idx, &x, &y, &z);
                place_at(car, x, y, z);
                car->speed = 0;
                orient_on_path(car, 1, idx, node);
                car->enabled = 0;
                car->grid_pos_z = 0.0f;
                car->flags = car->flags & ~0x10u;
                car->grid_pos_y = 0.0f;
                car->grid_pos_x = 0.0f;
                on_node = 1;
            }
        } else {
            /* nearest point of the car's AI route inside the current section */
            s32 route = (s16)((u32)ARRAY_AT(game_car, car->slot).route >> 16);
            f32 x = car->resurrect_pos_x, y = car->resurrect_pos_y, z = car->resurrect_pos_z;
            f32 best = FAR_DISTANCE;
            s32 bi = 0;
            s32 cp = car->last_cp, nx = car->next_cp;
            s32 end = nx < cp ? (s32)(u16)route_count(route) : cp_first_point(&ARRAY_AT(checkpoints, nx), route);
            s32 i = cp_first_point(&ARRAY_AT(checkpoints, cp), route);

            if (i < end) {
                for (; i < end; i++) {
                    s32 px, py, pz;
                    f32 dx, dy, dz, d;

                    set_point(route, i, &px, &py, &pz);
                    dx = (f32)px - x;
                    dy = (f32)py - y;
                    dz = (f32)pz - z;
                    d = dx * dx + dy * dy + dz * dz;
                    if (d < best) { best = d; bi = i; }
                }
            }
            node = route;
            idx = bi;
            car_route_marker_init(car, (s16)bi);
        }

        if (!on_node) {
            /* walk forward along the road from (node, idx) by the settle distance */
            car->resurrect_time = car->clock;
            mode = game_mode;
            respawn_settle_time = mode == 5 || mode == 0 || mode == 1 || mode == 3 || mode == 2 ? SETTLE_TIME_RACE : 1.5f;
            gap = car->resurrect_time - car->resurrect_velocity + respawn_settle_time;
            if (mode_is(mode, 1, 6, 4, 5) || ARENA_RELOCATE_MODE != 0) {
                car->speed = 0;
            } else if (car->speed < 0) {
                car->speed = 1;
            } else if (arena) {
                s32 px, py, pz;
                s32 sec;

                if (node >= 0) {
                    node_point(node, idx, &px, &py, &pz);
                } else {
                    const RoadPoint *rp = road_point(idx);

                    px = rp->x;
                    py = rp->y;
                    pz = rp->z;
                }
                sec = (u32)(s32)nearest_route_point(px, py, pz);
                car->speed = pp_f2i_s32(route_speed(0, sec) * ARENA_START_SPEED_SCALE);
            } else {
                car->speed = pp_f2i_s32(route_speed(node, idx) * ROUTE_START_SPEED_SCALE);
            }
            spd = (f32)car->speed;
            if (MAX_START_SPEED < spd) {
                car->speed = 146;
                spd = (f32)146;
            }
            dist = pp_f2i_s32(spd * scale * gap / 20.0f);
            nxc = car->next_cp;
            if (cp_hdr.finish_checkpoint == nxc && total_laps == car->laps + 1 && !mode_is(game_mode, 1, 4, 6, 5)) {
                s32 left = dist_to_section(arena, node, idx, nxc) / 2;

                if (left < dist) dist = left;        /* never past the finish line */
            }
            node2 = 0;
            idx2 = 0;
            pos_advance(arena, node, idx, dist, &node2, &idx2);
            if (node2 >= 0) {
                if (arena) {
                    s32 x, y, z;

                    node_point(node2, idx2, &x, &y, &z);
                    place_at(car, x, y, z);
                    if (!mode_is3(game_mode, 1, 6, 4)) {
                        s32 lim = cp_node_window(car->next_cp, node2);

                        if (lim >= 0 && !(idx2 < lim)) checkpoint(car);
                    }
                } else {
                    s32 cp = car->last_cp, nx = car->next_cp;
                    s32 x, y, z;

                    set_point(node2, idx2, &x, &y, &z);
                    place_at(car, x, y, z);
                    if ((nx < cp && idx2 < cp_first_point(&ARRAY_AT(checkpoints, cp), node2))
                        || (cp < nx && !(idx2 < cp_first_point(&ARRAY_AT(checkpoints, nx), node2))))
                        checkpoint(car);
                }
            } else {
                const RoadPoint *p = road_point(idx2);

                place_at(car, p->x, p->y, p->z);
                if (!mode_is3(game_mode, 1, 6, 4)) {
                    s32 cp = car->last_cp, nx = car->next_cp;

                    if ((nx < cp && idx2 < ARRAY_AT(checkpoints, cp).node)
                        || (cp < nx && !(idx2 < ARRAY_AT(checkpoints, nx).node)))
                        checkpoint(car);
                }
            }
            if (!mode_is(game_mode, 1, 6, 4, 5)) car->speed = 58;
            orient_on_path(car, arena, idx2, node2);
            if (arena) {
                s32 m;

                if (game_mode == 2) set_grid(car, 6);
                else set_grid(car, grid_row_arena(car->slot));
                m = game_mode;
                if (m != 6 && m != 4 && m != 5 && ARENA_RELOCATE_MODE == 0) {
                    vec3_mul_mat3(&car->grid_pos_x, vec, &car->resurrect_uvs_00);
                    car->respawn_pos_x = vec[0] + car->respawn_pos_x;
                    car->respawn_pos_y = vec[1] + car->respawn_pos_y;
                    car->respawn_pos_z = vec[2] + car->respawn_pos_z;
                } else {
                    zero_grid(car);
                }
            }
            zero_grid(car);
        }
    }

    make_quat_from_uvs((const f32 (*)[3])&car->UV_00, car->quat_start);
    make_quat_from_uvs((const f32 (*)[3])&car->resurrect_uvs_00, car->quat_end);
    {
        /* keep the new quaternion in the same hemisphere as the old one */
        f32 diff = 0.0f, sum = 0.0f;
        s16 k;

        for (k = 0; k < 4; k = (s16)(k + 1)) {
            f32 a = car->quat_end[k], b = car->quat_start[k];

            diff += fabsf(b - a);
            sum += fabsf(a + b);
        }
        if (sum < diff)
            for (k = 0; k < 4; k = (s16)(k + 1)) car->quat_end[k] = -car->quat_end[k];
    }
    car->respawn = 0;
    (mat3_copy)(&car->reckon_UV_00, &car->inituv_0);
    car->init_pos[0] = car->reckonRWR[0];
    car->init_pos[1] = car->reckonRWR[1];
    car->init_pos[2] = car->reckonRWR[2];
    save[0] = car->RWV_x;
    save[1] = car->RWV_y;
    save[2] = car->RWV_z;
    pp_syminit(car);
    car->suscomp_0 = 0.0f; car->BODYFORCE_0_x = 0.0f; car->sound_flags_0 = 0; rec->sound_flags_0 = 0;
    car->sound_flags_1 = 0; car->BODYFORCE_1_x = 0.0f; car->suscomp_1 = 0.0f; rec->sound_flags_1 = 0;
    car->sound_flags_2 = 0; car->BODYFORCE_2_x = 0.0f; car->suscomp_2 = 0.0f; rec->sound_flags_2 = 0;
    car->sound_flags_3 = 0; car->BODYFORCE_3_x = 0.0f; car->suscomp_3 = 0.0f; rec->sound_flags_3 = 0;
    car->thumpflag = 0;
    car->topscrape = 0;
    car->last_collision_kind = car->thumpflag;
    car->RWV_x = save[0];
    car->RWV_y = save[1];
    car->RWV_z = save[2];
    rec->respawn_event = 1;
}
