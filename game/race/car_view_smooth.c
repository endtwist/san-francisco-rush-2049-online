/*
 * car_view_smooth.c -- the other cars eased onto their corrected path after a rollback (car_view_smooth.h). NEW, not original behaviour.
 *
 * Each tick this machine simulates for the first time (the frontier), every eased car is drawn at
 *     drawn = simulated + offset,   offset = fade(drawn at the previous frontier tick - simulated at that tick as the simulation knows it now)
 * Without a correction the simulated pose at the previous tick is the one that was drawn from, so the offset just fades. After a rollback
 * the re-simulated ticks overwrite the simulated poses kept per tick, and the difference picks up exactly the correction. The re-simulated
 * ticks themselves are never drawn (gcb.c: no frame is recorded while re-simulating); their passes only keep the simulated pose.
 *
 * Poses are a car model's transform as CheckCameraView placed it: a row-vector 3x3 matrix (world = model vertex x m + position, as
 * vec3_mul_mat3) and a position. The rotation offset R is applied in world space about the car's origin: drawn m = simulated m x R.
 */
#include "race/car_view_smooth.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native/types.h"
#include "native/array_bounds.h"
#include "race/race_seats.h"

#define SMOOTH_TAU_MS 100.0f         /* the offset's time constant */
#define SMOOTH_MAX_STEP_FT 1.5f      /* the most of the offset one tick removes (a 30 ft correction takes 20 ticks, never a jump) */
#define SMOOTH_SNAP_FT 30.0f         /* a larger offset is a respawn or a teleport: drawn where it is */
#define SMOOTH_TICK_MS (1000.0f / 60.0f)
#define SMOOTH_EPSILON_FT 0.001f     /* a smaller offset (and SMOOTH_EPSILON_RAD of turn) is no offset: the car is drawn exactly as simulated */
#define SMOOTH_EPSILON_RAD 0.0001f
#define SIM_POSES_KEPT 64            /* the simulated poses kept per car, by tick (deeper than the rollback window's 24) */
#define PLACEMENT_LIFT 0.25f         /* CheckCameraView places a car model this much above its record's position */

typedef struct Pose { f32 m[9]; f32 pos[3]; } Pose;

typedef struct CarSmooth {
    long sim_tick[SIM_POSES_KEPT];   /* the tick of each kept simulated pose (-1: none) */
    Pose sim[SIM_POSES_KEPT];
    long drawn_tick;                 /* the last frontier tick the car was placed in (-1: none) */
    Pose drawn;                      /* the pose it was drawn at then */
    /* this tick's offset, for car_view_smooth_point: valid only while eased is set */
    int eased;
    Pose sim_now;
    f32 turn[9];                     /* R */
    f32 shift[3];                    /* drawn position - simulated position */
} CarSmooth;

static struct {
    int enabled;
    int trace;                       /* RUSH_SMOOTH_TRACE=1 (development): every eased car's offset on stderr */
    long tick;
    int resimulating;
    CarSmooth car[RACE_SEATS];
    CarViewSmoothStats stats;
    f32 last_angle;                  /* the turn left by the last offset_now (the trace's) */
} smooth;

static void forget_all(void)
{
    memset(smooth.car, 0, sizeof smooth.car);
    for (int c = 0; c < RACE_SEATS; c++) {
        for (int k = 0; k < SIM_POSES_KEPT; k++) smooth.car[c].sim_tick[k] = -1;
        smooth.car[c].drawn_tick = -1;
    }
    memset(&smooth.stats, 0, sizeof smooth.stats);
    smooth.tick = -1;
}

void car_view_smooth_enable(int on)
{
    forget_all();
    smooth.enabled = on != 0;
    const char *trace = getenv("RUSH_SMOOTH_TRACE");
    smooth.trace = trace && trace[0] == '1';
}

void car_view_smooth_tick(long tick, int resimulating)
{
    smooth.tick = tick;
    smooth.resimulating = resimulating != 0;
}

/* ---- 3x3 rotations (row-major) ---- */

static void mat3_mul(const f32 a[9], const f32 b[9], f32 out[9])
{
    f32 r[9];
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++) r[i * 3 + k] = a[i * 3 + 0] * b[0 * 3 + k] + a[i * 3 + 1] * b[1 * 3 + k] + a[i * 3 + 2] * b[2 * 3 + k];
    memcpy(out, r, sizeof r);
}

static void mat3_transpose(const f32 a[9], f32 out[9])
{
    f32 r[9];
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++) r[k * 3 + i] = a[i * 3 + k];
    memcpy(out, r, sizeof r);   /* out may be a */
}

/* the rotation nearest a pose matrix (its rows made orthonormal, Gram-Schmidt): a placement's matrix may carry the frame-scale cheat's squash */
static void mat3_orthonormal(const f32 a[9], f32 out[9])
{
    f32 r[9];
    memcpy(r, a, sizeof r);
    for (int i = 0; i < 3; i++) {
        f32 *row = &r[i * 3];
        for (int j = 0; j < i; j++) {
            const f32 *prev = &r[j * 3];
            f32 d = row[0] * prev[0] + row[1] * prev[1] + row[2] * prev[2];
            row[0] -= d * prev[0]; row[1] -= d * prev[1]; row[2] -= d * prev[2];
        }
        f32 len = sqrtf(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
        if (len < 1e-6f) { memset(out, 0, 9 * sizeof *out); out[0] = out[4] = out[8] = 1.0f; return; }
        row[0] /= len; row[1] /= len; row[2] /= len;
    }
    memcpy(out, r, sizeof r);
}

/* a rotation as a unit quaternion (w, x, y, z) and back; the two use one convention, so going there and back is the identity and scaling
 * the quaternion's angle by k gives the rotation's k-th power */
static void quat_from_mat3(const f32 m[9], f32 q[4])
{
    f32 trace = m[0] + m[4] + m[8];
    if (trace > 0.0f) {
        f32 s = sqrtf(trace + 1.0f) * 2.0f;
        q[0] = 0.25f * s; q[1] = (m[7] - m[5]) / s; q[2] = (m[2] - m[6]) / s; q[3] = (m[3] - m[1]) / s;
    } else if (m[0] > m[4] && m[0] > m[8]) {
        f32 s = sqrtf(1.0f + m[0] - m[4] - m[8]) * 2.0f;
        q[0] = (m[7] - m[5]) / s; q[1] = 0.25f * s; q[2] = (m[1] + m[3]) / s; q[3] = (m[2] + m[6]) / s;
    } else if (m[4] > m[8]) {
        f32 s = sqrtf(1.0f + m[4] - m[0] - m[8]) * 2.0f;
        q[0] = (m[2] - m[6]) / s; q[1] = (m[1] + m[3]) / s; q[2] = 0.25f * s; q[3] = (m[5] + m[7]) / s;
    } else {
        f32 s = sqrtf(1.0f + m[8] - m[0] - m[4]) * 2.0f;
        q[0] = (m[3] - m[1]) / s; q[1] = (m[2] + m[6]) / s; q[2] = (m[5] + m[7]) / s; q[3] = 0.25f * s;
    }
    if (q[0] < 0.0f) { q[0] = -q[0]; q[1] = -q[1]; q[2] = -q[2]; q[3] = -q[3]; }   /* the short way round */
}

static void mat3_from_quat(const f32 q[4], f32 m[9])
{
    f32 w = q[0], x = q[1], y = q[2], z = q[3];
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y - w * z);     m[2] = 2 * (x * z + w * y);
    m[3] = 2 * (x * y + w * z);     m[4] = 1 - 2 * (x * x + z * z); m[5] = 2 * (y * z - w * x);
    m[6] = 2 * (x * z - w * y);     m[7] = 2 * (y * z + w * x);     m[8] = 1 - 2 * (x * x + y * y);
}

/* the rotation `turn` with its angle scaled by k (0..1); returns the scaled angle (radians) */
static f32 turn_scale(const f32 turn[9], f32 k, f32 out[9])
{
    f32 q[4];
    quat_from_mat3(turn, q);
    f32 axis = sqrtf(q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    f32 half = atan2f(axis, q[0]);   /* not acos(w): near no turn at all acos turns a float's rounding into a visible angle */
    if (axis < 1e-9f || half * k < SMOOTH_EPSILON_RAD * 0.5f) {
        memset(out, 0, 9 * sizeof *out); out[0] = out[4] = out[8] = 1.0f;
        return 0.0f;
    }
    f32 h = half * k, s = sinf(h) / axis;
    f32 scaled[4] = { cosf(h), q[1] * s, q[2] * s, q[3] * s };
    mat3_from_quat(scaled, out);
    return 2.0f * h;
}

/* ---- the cars ---- */

static Xform *car_model(int c)
{
    s32 model = ARRAY_AT(game_car, c).objnum;
    return model >= 0 ? ARRAY_AT(models, (s16)model).obj : NULL;
}

/* a car CheckCameraView placed this tick and no view of this machine follows: a remote human's or a drone's */
static int easable(int c)
{
    const Car *car = &ARRAY_AT(cars, c);
    const CarData *rec = &ARRAY_AT(game_car, c);
    return car->in_game != 0 && car->hide_car == 0 && rec->objnum >= 0 && rec->view_slot < 0 && car_model(c) != NULL;
}

static void pose_read(const Xform *x, Pose *p)
{
    memcpy(p->m, x->m, sizeof p->m);
    p->pos[0] = x->pos_x; p->pos[1] = x->pos_y; p->pos[2] = x->pos_z;
}

static void pose_write(const Pose *p, Xform *x)
{
    memcpy(x->m, p->m, sizeof p->m);
    x->pos_x = p->pos[0]; x->pos_y = p->pos[1]; x->pos_z = p->pos[2];
}

/* the offset at this frontier tick from the one drawn at the previous: faded over the ticks between, at most SMOOTH_MAX_STEP_FT a tick
 * removed; 0 when there is none (no earlier drawing, a gap past the kept poses, a snap) */
static int offset_now(CarSmooth *s)
{
    long gap = smooth.tick - s->drawn_tick;
    if (s->drawn_tick < 0 || gap <= 0 || gap >= SIM_POSES_KEPT) return 0;
    int k = (int)(s->drawn_tick % SIM_POSES_KEPT);
    if (s->sim_tick[k] != s->drawn_tick) return 0;
    const Pose *then = &s->sim[k];   /* the previous tick's simulated pose as the simulation knows it now */
    f32 shift[3] = { s->drawn.pos[0] - then->pos[0], s->drawn.pos[1] - then->pos[1], s->drawn.pos[2] - then->pos[2] };
    f32 dist = sqrtf(shift[0] * shift[0] + shift[1] * shift[1] + shift[2] * shift[2]);
    if (dist > SMOOTH_SNAP_FT) { smooth.stats.snaps++; return 0; }
    f32 fade = expf(-(f32)gap * SMOOTH_TICK_MS / SMOOTH_TAU_MS);
    f32 removed = dist * (1.0f - fade), most = SMOOTH_MAX_STEP_FT * (f32)gap;
    if (removed > most) fade = 1.0f - most / dist;
    f32 then_rot[9], drawn_rot[9], turn[9];
    mat3_orthonormal(then->m, then_rot);
    mat3_orthonormal(s->drawn.m, drawn_rot);
    mat3_transpose(then_rot, then_rot);
    mat3_mul(then_rot, drawn_rot, turn);   /* then x R = drawn */
    f32 angle = turn_scale(turn, expf(-(f32)gap * SMOOTH_TICK_MS / SMOOTH_TAU_MS), s->turn);
    for (int i = 0; i < 3; i++) s->shift[i] = shift[i] * fade;
    smooth.last_angle = angle;
    f32 left = dist * fade;
    if (left < SMOOTH_EPSILON_FT && angle < SMOOTH_EPSILON_RAD) return 0;
    if (left > smooth.stats.max_offset_ft) smooth.stats.max_offset_ft = left;
    return 1;
}

void car_view_smooth_apply(void)
{
    if (!smooth.enabled || smooth.tick < 0) return;
    for (int c = 0; c < race_car_slots() && c < RACE_SEATS; c++) {
        CarSmooth *s = &smooth.car[c];
        s->eased = 0;
        if (!easable(c)) { s->drawn_tick = -1; continue; }
        Xform *model = car_model(c);
        Pose sim;
        pose_read(model, &sim);
        int k = (int)(smooth.tick % SIM_POSES_KEPT);
        s->sim[k] = sim;
        s->sim_tick[k] = smooth.tick;
        if (smooth.resimulating) continue;   /* never drawn: only the corrected pose is kept */
        Pose drawn = sim;
        if (offset_now(s)) {
            mat3_mul(sim.m, s->turn, drawn.m);
            for (int i = 0; i < 3; i++) drawn.pos[i] = sim.pos[i] + s->shift[i];
            pose_write(&drawn, model);
            s->sim_now = sim;
            s->eased = 1;
            smooth.stats.eased_car_ticks++;
            if (smooth.trace)
                fprintf(stderr, "[smooth] tick %ld car %d offset %.3f ft turn %.5f rad\n", smooth.tick, c,
                        sqrtf(s->shift[0] * s->shift[0] + s->shift[1] * s->shift[1] + s->shift[2] * s->shift[2]), smooth.last_angle);
        }
        s->drawn = drawn;
        s->drawn_tick = smooth.tick;
    }
}

void car_view_smooth_point(int car, const float in[3], float out[3])
{
    if (car < 0 || car >= RACE_SEATS || !smooth.enabled || !smooth.car[car].eased) {
        if (out != in) memcpy(out, in, 3 * sizeof *out);
        return;
    }
    const CarSmooth *s = &smooth.car[car];
    f32 d[3] = { in[0] - s->sim_now.pos[0], in[1] - s->sim_now.pos[1], in[2] - s->sim_now.pos[2] };
    for (int k = 0; k < 3; k++)
        out[k] = d[0] * s->turn[0 * 3 + k] + d[1] * s->turn[1 * 3 + k] + d[2] * s->turn[2 * 3 + k] + s->sim_now.pos[k] + s->shift[k];
}

int car_view_smooth_drawn_pos(int car, float out[3])
{
    if (car < 0 || car >= RACE_SEATS || !smooth.enabled || !smooth.car[car].eased) return 0;
    const CarSmooth *s = &smooth.car[car];
    for (int k = 0; k < 3; k++) out[k] = s->drawn.pos[k];
    out[1] -= PLACEMENT_LIFT;
    return 1;
}

void car_view_smooth_stats(CarViewSmoothStats *out) { *out = smooth.stats; }

void car_view_smooth_region(const void **p, size_t *n)
{
    *p = &smooth;
    *n = sizeof smooth;
}
