/*
 * track_b5.h -- the typed records of the road and collision data (the collision grid node, the road segment, the collision vertex) that the
 * collision code decodes from the road resource's big-endian bytes (physics/coll_native.c), and the member tables of the car particle pools and
 * the tire positions.
 */
#ifndef NATIVE_TRACK_B5_H
#define NATIVE_TRACK_B5_H
#include "native/array_idx.h"
#include "native/types.h"
#include "native/array_bounds.h"
#include "race/race_seats.h"

/* a node of the collision grid (20 bytes in the resource): next sibling index (-1 ends the chain), quadrant mask, rectangle
 * (upper bounds exclusive) and the four child indices */
typedef struct QNode {
    s16 next;                  /* +0 */
    u8 mask;                   /* +3 */
    s16 x0, x1, y0, y1;        /* +4 .. +10 */
    u16 child[4];              /* +12 */
} QNode;

#define QGRID_MAX 8192

/* node k of the kept decoded grid of the loaded road (physics/coll_native.c), count nodes long: a node index past the road's nodes names the
 * original's bytes at grid + k * 20 (original_bytes), decoded at each access */
const QNode *coll_grid_node(const QNode *grid, s32 count, s32 k);

/* one road segment (132 bytes in the resource, 33 words): origin, 3x3 basis, right vector, left and right forward vectors, the half
 * width and the length / skew / width / height coefficients */
typedef struct RoadSegV {
    f32 pos[3];                /* +0 */
    f32 uvs[9];                /* +12 */
    f32 right[3];              /* +48 */
    f32 fwdL[3];               /* +60 */
    f32 fwdR[3];               /* +72 */
    f32 half_width;            /* +84 */
    f32 len0;                  /* +88 */
    f32 skew0, skew1;          /* +92, +96 */
    f32 w_l0, w_l1;            /* +100, +104 */
    f32 w_r0, w_r1;            /* +108, +112 */
    f32 h_l, h_r;              /* +116, +120 */
    f32 pad[2];                /* +124, +128 */
} RoadSegV;

/* the kept decoded views of the loaded road's grid and segments (physics/coll_native.c) go: road_tables_init starts a new road */
void coll_road_loaded(void);

/* a vertex of the collision vertex table (8 bytes): three s16 with the fractional bits of the three coordinates packed in the w word
 * (x bits 10..14, y bits 5..9, z bits 0..4) */
typedef struct VertV {
    s16 x, y, z;
    u16 w;
} VertV;

/* the position of a vertex: 27 bit fixed point, 5 fractional bits */
static inline void vert_pos(const VertV *v, f32 out[3])
{
    out[0] = (f32)((v->x << 5) + ((v->w & 31744) >> 10)) * 0.03125f;
    out[1] = (f32)((v->y << 5) + ((v->w & 992) >> 5)) * 0.03125f;
    out[2] = (f32)((v->z << 5) + (v->w & 31)) * 0.03125f;
}

/* The particles of a car's explosion pool (car_particle_pools[car]): four CarParticle records (the arrays car_particles_<car>, 84 bytes
 * apart in the N64 pool) and their scene-node handles, which the pool holds as handle_0..3 (handle_4 is the glow node). A car past the six
 * names the four records its pool row's address names (overrun_row: the rows are 400 bytes apart, as the pools are). */
static inline CarParticle *car_particles_of(s32 car)
{
    CarParticle *const all[6] = { car_particles_0, car_particles_1, car_particles_2, car_particles_3, car_particles_4, car_particles_5 };

    if ((u32)car < 6)
        return all[car];
    if ((u32)car < RACE_SEATS)
        return car_particles_seat_row(car);   /* a seat of the online version's 16 (race_seats.h) */
    return (CarParticle *)overrun_row(car_particles_0, car_particles_1, sizeof car_particles_0, (u32)car, __LINE__);
}

static inline s32 *car_particle_handle(CarParticlePool *pool, s32 piece)
{
    s32 *const all[5] = { &pool->explosion_node, &pool->handle_1, &pool->handle_2, &pool->handle_3, &pool->handle_4 };

    return all[array_idx(piece, 5)];
}

/* The four tire positions of a game car record (CarData dr_tirepos, 12 bytes apart from +116): the model holds them as members of their own,
 * so this gives the three floats of tire `j` as pointers. */
static inline void car_tirepos(CarData *c, s32 j, f32 *out[3])
{
    f32 *const all[4][3] = {
        { &c->dr_tirepos_0_dr_tirepos[0], &c->dr_tirepos_0_dr_tirepos[1], &c->dr_tirepos_0_dr_tirepos[2] },
        { &c->dr_tirepos_1_x, &c->dr_tirepos_1_y, &c->dr_tirepos_1_z },
        { &c->dr_tirepos_2_x, &c->dr_tirepos_2_y, &c->dr_tirepos_2_z },
        { &c->dr_tirepos_3_x, &c->dr_tirepos_3_y, &c->dr_tirepos_3_z },
    };
    s32 k = (s32)array_idx(j, 4);

    out[0] = all[k][0];
    out[1] = all[k][1];
    out[2] = all[k][2];
}

#endif
