/* render2/src/r2_contact.c — where the cars' tyres meet the ground render2 draws: each game wheel's contact with the visible surface
 * (the rebuilt world's up-facing triangles and this frame's game track triangles), for the contact check (render2_wheel_contacts,
 * tools/contact/gap.py) and the contact shadows (a soft dark ellipse on the ground under each tyre, scene.wgsl contact_occlusion).
 *
 * The wheels are the game's own: the parts it draws with the wheel shading (R2_SHADING_WHEEL), placed each frame by the game
 * (hle_render2.c). Per wheel: its centre, its lowest point (the wheel model's bounds through its placement), the highest visible
 * surface under its centre at most 1 m over its lowest point (the rebuilt world's; the game track's), how many surfaces that are not
 * decals lie within 1.5 cm of that top (2 or more: a depth fight), the tyre's radius and half width, and the contact shadow's strength
 * (full on the ground, gone 25 cm over it: a wheel in the air casts none); then the cars settled onto the road (r2_contact_settle). View only: nothing here moves a car. */
#include "r2_internal.h"
#include "r2_math.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { CONTACT_CELL = 2 };   /* = r2_cars.c GROUND_CELL: the ground grid's cells (metres) */
static const float REACH = 1.0f;      /* the ground looked for at most this far over the wheel's lowest point (an awning is not its road; a wheel the game's frame shows sunk into a ramp it lands on, dead-reckoned through it, still finds the ramp) */
static const float FIGHT = 0.015f;    /* two surfaces closer than this at one point: a depth fight */

/* the world's triangles that are decals (laid on another surface, depth biased: r2_scene.c), one byte per triangle */
static void decal_flags(R2Renderer *r)
{
    const R2Model *m = &r->world.model;
    r->contactDecalBuilt = 1;
    if (!m->nindices) return;
    r->contactDecal = calloc(m->nindices / 3 + 1, 1);
    if (!r->contactDecal) return;
    for (int p = 0; p < m->nprimitives; p++) {
        const R2Primitive *pr = &m->primitives[p];
        if (pr->material < 0 || pr->material >= m->nmaterials) continue;
        const R2Material *mt = &m->materials[pr->material];
        int decal = (mt->alphaMode == R2_ALPHA_MASK && (!strncmp(mt->name, "cut_", 4) || mt->road) && strcmp(mt->name, "cut_leaves") != 0) || mt->decal;
        if (decal) memset(r->contactDecal + pr->firstIndex / 3, 1, pr->indexCount / 3);
    }
}

/* the height of triangle (a, b, c) over (x, z); 0 when (x, z) is outside it */
static int tri_height(const float *a, const float *b, const float *c, float x, float z, float *y)
{
    float d = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2]);
    if (fabsf(d) < 1e-9f) return 0;
    float u = ((b[2] - c[2]) * (x - c[0]) + (c[0] - b[0]) * (z - c[2])) / d;
    float v = ((c[2] - a[2]) * (x - c[0]) + (a[0] - c[0]) * (z - c[2])) / d;
    if (u < -1e-6f || v < -1e-6f || u + v > 1 + 1e-6f) return 0;
    *y = u * a[1] + v * b[1] + (1 - u - v) * c[1];
    return 1;
}

typedef struct { float worldTop, trackTop; int nworld, ntrack; float heights[16]; int decal[16]; int nh; int worldId, trackId; } Column;   /* (ids: the world triangle, the track batch's texture of each top) */

static void column_add(Column *c, float y, int decal)
{
    if (c->nh < 16) { c->heights[c->nh] = y; c->decal[c->nh] = decal; c->nh++; }
}

/* every visible up-facing surface over (x, z) at most `top` high */
static void column(const R2Renderer *r, float x, float z, float top, Column *col)
{
    memset(col, 0, sizeof *col);
    col->worldTop = col->trackTop = NAN;
    col->worldId = col->trackId = -1;
    const R2Model *m = &r->world.model;
    if (r->groundStart) {
        int i = (int)floorf((x - r->groundX0) / CONTACT_CELL), j = (int)floorf((z - r->groundZ0) / CONTACT_CELL);
        if (i >= 0 && j >= 0 && i < r->groundW && j < r->groundH) {
            size_t cell = (size_t)j * r->groundW + i;
            for (uint32_t k = r->groundStart[cell]; k < r->groundStart[cell + 1]; k++) {
                uint32_t t = r->groundTris[k];
                float y;
                if (!tri_height(m->vertices[m->indices[3 * t]].position, m->vertices[m->indices[3 * t + 1]].position,
                                m->vertices[m->indices[3 * t + 2]].position, x, z, &y) || y > top) continue;
                int decal = r->contactDecal ? r->contactDecal[t] : 0;
                column_add(col, y, decal);
                col->nworld++;
                if (!decal && !(y <= col->worldTop)) { col->worldTop = y; col->worldId = (int)t; }
            }
        }
    }
    /* the game's own track this frame: its opaque and cut-out batches (its decals are the cars' shadows and tyre marks; its blended
     * draws are glows; its effects, sparks, smoke, coins, are never ground) */
    for (int b = 0; b < r->ntrackBatches; b++) {
        const R2TrackBatch *tb = &r->trackBatches[b];
        if ((tb->kind & ~1) || !tb->surface) continue;
        if (x < tb->lo[0] || x > tb->hi[0] || z < tb->lo[2] || z > tb->hi[2]) continue;
        for (uint32_t v = tb->first; v + 2 < tb->first + tb->count; v += 3) {
            const float *a = r->trackCpu[v].position, *bb = r->trackCpu[v + 1].position, *c = r->trackCpu[v + 2].position;
            float e1[3] = { bb[0] - a[0], bb[1] - a[1], bb[2] - a[2] }, e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] }, n[3];
            v3_cross(e1, e2, n);
            float l = v3_length(n);
            if (l < 1e-8f || fabsf(n[1]) / l < 0.5f) continue;
            float y;
            if (!tri_height(a, bb, c, x, z, &y) || y > top) continue;
            column_add(col, y, 0);
            col->ntrack++;
            if (!(y <= col->trackTop)) { col->trackTop = y; col->trackId = tb->texture; }
        }
    }
}

/* the weighted least squares plane v = p[0] + p[1] x + p[2] z through n points; 0 when they do not span one */
static int plane_fit(int n, const float *x, const float *z, const float *v, const float *w, float p[3])
{
    double a[3][4] = { { 0 } };
    for (int i = 0; i < n; i++) {
        double row[3] = { 1, x[i], z[i] };
        for (int j = 0; j < 3; j++) {
            for (int k = 0; k < 3; k++) a[j][k] += w[i] * row[j] * row[k];
            a[j][3] += w[i] * row[j] * v[i];
        }
    }
    for (int c = 0; c < 3; c++) {   /* (Gauss-Jordan with partial pivoting: 3 x 3) */
        int piv = c;
        for (int j = c + 1; j < 3; j++) if (fabs(a[j][c]) > fabs(a[piv][c])) piv = j;
        if (fabs(a[piv][c]) < 1e-9) return 0;
        for (int k = 0; k < 4; k++) { double tmp = a[c][k]; a[c][k] = a[piv][k]; a[piv][k] = tmp; }
        for (int j = 0; j < 3; j++) {
            if (j == c) continue;
            double f = a[j][c] / a[c][c];
            for (int k = 0; k < 4; k++) a[j][k] -= f * a[c][k];
        }
    }
    for (int c = 0; c < 3; c++) p[c] = (float)(a[c][3] / a[c][c]);
    return 1;
}

/* the ground under wheel record o (its centre o[1], o[3], its lowest point o[4]): the highest visible surface no higher than top, whether
 * from the rebuilt world or the game's track, the surfaces within FIGHT of it, the contact shadow's strength; o[24] the top's id (a world
 * triangle; -2 - the texture of a game track batch; -1 none) */
static void ground_under(const R2Renderer *r, float *o, float limit)
{
    Column col;
    column(r, o[1], o[3], limit, &col);
    float top = col.worldTop, low = o[4];
    int source = isnan(top) ? 0 : 1, id = col.worldId;
    if (!isnan(col.trackTop) && (isnan(top) || col.trackTop > top)) { top = col.trackTop; source = 2; id = -2 - col.trackId; }
    int near = 0;
    if (!isnan(top))
        for (int h = 0; h < col.nh; h++) if (!col.decal[h] && fabsf(col.heights[h] - top) < FIGHT) near++;
    /* (full on the ground, gone 25 cm over it: a wheel in the air casts none) */
    o[11] = isnan(top) ? 0 : 1.0f - fminf(fmaxf((low - top - 0.02f) / 0.23f, 0.0f), 1.0f);
    o[5] = col.worldTop; o[6] = col.trackTop; o[7] = (float)near; o[8] = (float)source; o[14] = top;
    o[15] = (float)col.nworld + 100.0f * (float)col.ntrack;
    o[24] = isnan(top) ? -1.0f : (float)id;
}

void r2_contact_frame(R2Renderer *r)
{
    if (!r->contactDecalBuilt && r->groundBuilt) decal_flags(r);
    float eye[3] = { r->invView[12], r->invView[13], r->invView[14] };
    int n = 0;
    for (int k = 0; k < r->nparts && n < R2_MAX_WHEELS; k++) {
        if (r->partState[k].mesh < 0 || r->partState[k].mesh >= r->nmeshes) continue;
        const R2Model *pm = &r->meshes[r->partState[k].mesh].model;
        if (!pm->nmaterials || pm->materials[0].shading != R2_SHADING_WHEEL) continue;
        const float *pw = r->objectModel[R2_OBJECT_PARTS + k];
        float dx = pw[12] - eye[0], dz = pw[14] - eye[2];
        if (dx * dx + dz * dz > 80.0f * 80.0f) continue;
        float *o = r->wheelRec[n];
        r->wheelPart[n] = k;
        for (int q = 0; q < R2_WHEEL_FLOATS; q++) o[q] = NAN;
        /* its car: the nearest car object within 3 m */
        float best = 9.0f;
        o[0] = -1;
        for (int i = 0; i < r->ncars; i++) {
            const float *w = r->objectModel[1 + i];
            float ex = pw[12] - w[12], ez = pw[14] - w[14], d = ex * ex + ez * ez;
            if (d < best) { best = d; o[0] = (float)i; }
        }
        /* the centre (its bounds' middle through its placement), its lowest point, the axle (the bounds' thinnest axis), radius, width */
        float mid[3], ext[3], c[3], low = 1e30f;
        for (int a = 0; a < 3; a++) { mid[a] = 0.5f * (pm->lo[a] + pm->hi[a]); ext[a] = 0.5f * (pm->hi[a] - pm->lo[a]); }
        m4_point(pw, mid, c);
        for (int q8 = 0; q8 < 8; q8++) {
            float p[3] = { q8 & 1 ? pm->hi[0] : pm->lo[0], q8 & 2 ? pm->hi[1] : pm->lo[1], q8 & 4 ? pm->hi[2] : pm->lo[2] }, q[3];
            m4_point(pw, p, q);
            low = fminf(low, q[1]);
        }
        int thin = ext[0] <= ext[1] && ext[0] <= ext[2] ? 0 : ext[1] <= ext[2] ? 1 : 2;
        float scale[3];
        for (int a = 0; a < 3; a++) scale[a] = sqrtf(pw[4 * a] * pw[4 * a] + pw[4 * a + 1] * pw[4 * a + 1] + pw[4 * a + 2] * pw[4 * a + 2]);
        float radius = 0, halfWidth = ext[thin] * scale[thin];
        for (int a = 0; a < 3; a++) if (a != thin) radius = fmaxf(radius, ext[a] * scale[a]);
        /* the wheel's own lowest point: the tyre's round bottom under the centre (the bounds' corners spin with the wheel) */
        low = fmaxf(low, c[1] - radius);
        float ax = pw[4 * thin], az = pw[4 * thin + 2], al = sqrtf(ax * ax + az * az);
        float fx = 1, fz = 0;
        if (al > 1e-6f) { fx = -az / al; fz = ax / al; }
        o[1] = c[0]; o[2] = c[1]; o[3] = c[2]; o[4] = low;
        o[9] = halfWidth; o[10] = radius; o[12] = fx; o[13] = fz;
        o[17] = 0; o[18] = -1; o[19] = 0;
        ground_under(r, o, low + REACH);
        o[20] = o[14]; o[21] = o[24];
        r->wheelGame[n] = -1;
        n++;
    }
    r->nwheels = n;
    /* each wheel's own tyre of the game's (render2_game_wheels: four a car). Its game car: the one whose nearest tyre is nearest the
     * wheel (within 2.5 m). Then per game car its drawn wheels (parts within 0.3 m of each other one wheel: a tyre and its rim) take its
     * four tyres one each, the way round that best matches the directions from the drawn wheels' middle to the tyres' middle (front or
     * back, left or right: the physics' wheelbase is not the drawn one, so the nearest tyre is not always a wheel's own) */
    int ng = r->ngameWheels / 4, gcar[R2_MAX_WHEELS];
    for (int q = 0; q < n; q++) {
        const float *o = r->wheelRec[q];
        float bd = 2.5f * 2.5f;
        gcar[q] = -1;
        for (int t = 0; t < 4 * ng; t++) {
            float dx = r->gameWheel[t][0] - o[1], dz = r->gameWheel[t][2] - o[3], d = dx * dx + dz * dz;
            if (d < bd) { bd = d; gcar[q] = t / 4; }
        }
    }
    for (int g = 0; g < ng; g++) {
        int cl[R2_MAX_WHEELS], ncl = 0;        /* each part's wheel (cluster) */
        float cx[8], cz[8]; int cn[8];
        for (int q = 0; q < n; q++) {
            cl[q] = -1;
            if (gcar[q] != g) continue;
            const float *o = r->wheelRec[q];
            int c = -1;
            for (int k = 0; k < ncl; k++)
                if ((cx[k] / cn[k] - o[1]) * (cx[k] / cn[k] - o[1]) + (cz[k] / cn[k] - o[3]) * (cz[k] / cn[k] - o[3]) < 0.3f * 0.3f) { c = k; break; }
            if (c < 0) { if (ncl == 8) continue; c = ncl++; cx[c] = cz[c] = 0; cn[c] = 0; }
            cx[c] += o[1]; cz[c] += o[3]; cn[c]++;
            cl[q] = c;
        }
        if (ncl < 2 || ncl > 4) continue;   /* (not a car's wheels as drawn) */
        float mx = 0, mz = 0, tx = 0, tz = 0;
        for (int k = 0; k < ncl; k++) { cx[k] /= cn[k]; cz[k] /= cn[k]; mx += cx[k] / ncl; mz += cz[k] / ncl; }
        for (int k = 0; k < 4; k++) { tx += 0.25f * r->gameWheel[4 * g + k][0]; tz += 0.25f * r->gameWheel[4 * g + k][2]; }
        float score[4][4];
        for (int a = 0; a < ncl; a++)
            for (int b = 0; b < 4; b++) {
                float vx = cx[a] - mx, vz = cz[a] - mz, ux = r->gameWheel[4 * g + b][0] - tx, uz = r->gameWheel[4 * g + b][2] - tz;
                float l = sqrtf((vx * vx + vz * vz) * (ux * ux + uz * uz));
                score[a][b] = l > 1e-6f ? (vx * ux + vz * uz) / l : -1.0f;
            }
        /* the best one-to-one assignment (at most 4 x 3 x 2 x 1 ways) */
        int perm[4] = { 0, 1, 2, 3 }, best[4] = { 0, 1, 2, 3 };
        float bs = -1e9f;
        for (int a = 0; a < 4; a++) for (int b = 0; b < 4; b++) for (int c = 0; c < 4; c++) for (int d = 0; d < 4; d++) {
            if (a == b || a == c || a == d || b == c || b == d || c == d) continue;
            perm[0] = a; perm[1] = b; perm[2] = c; perm[3] = d;
            float sc = 0;
            for (int k = 0; k < ncl; k++) sc += score[k][perm[k]];
            if (sc > bs) { bs = sc; memcpy(best, perm, sizeof best); }
        }
        for (int q = 0; q < n; q++) {
            if (cl[q] < 0) continue;
            int t = 4 * g + best[cl[q]];
            r->wheelRec[q][16] = r->gameWheel[t][3];
            r->wheelGame[q] = t;
        }
    }
    /* a wheel stands on nothing more than contact_reach over the game's road under it (the plane through its car's four tyres' roads:
     * the physics' tyre and the drawn wheel stand apart, on a hill some cm in height): scenery in its way, the game's own smoke drawn
     * with its track, is not its road ([20], [21]: the highest surface within REACH and its id, for the obstruction list) */
    for (int q = 0; q < n; q++) {
        float *o = r->wheelRec[q];
        o[22] = NAN;
        int t = r->wheelGame[q];
        if (t < 0) continue;
        int g = t / 4;
        float x[4], z[4], v[4], w[4] = { 1, 1, 1, 1 }, pl[3];
        for (int k = 0; k < 4; k++) {
            const float *gw = r->gameWheel[4 * g + k];
            x[k] = gw[0] - o[1]; z[k] = gw[2] - o[3]; v[k] = gw[1] - gw[3];
        }
        if (!plane_fit(4, x, z, v, w, pl)) continue;
        o[22] = pl[0];
        if (r->contactReach > 0 && !isnan(o[14]) && o[14] > pl[0] + r->contactReach) ground_under(r, o, pl[0] + r->contactReach);
    }
}

void render2_game_wheels(R2Renderer *r, const float *records, int count)
{
    if (!r) return;
    if (count > R2_MAX_WHEELS) count = R2_MAX_WHEELS;
    r->ngameWheels = count < 0 ? 0 : count;
    memcpy(r->gameWheel, records, sizeof(float) * 4 * (size_t)r->ngameWheels);
}

/* the highest visible surface over (x, z) no higher than `top` (NaN: none): the low review camera's floor (r2_game.js) */
float render2_surface_height(const R2Renderer *r, float x, float z, float top)
{
    if (!r) return NAN;
    Column col;
    column(r, x, z, top, &col);
    float y = col.worldTop;
    if (!isnan(col.trackTop) && (isnan(y) || col.trackTop > y)) y = col.trackTop;
    return y;
}

int render2_wheel_contacts(const R2Renderer *r, float *out, int max)
{
    int n = r->nwheels < max ? r->nwheels : max;
    memcpy(out, r->wheelRec, sizeof(float) * R2_WHEEL_FLOATS * (size_t)n);
    return n;
}

/* the contact shadows for the frame's uniforms: the wheels nearest the eye first, two vec4 each (centre x, ground y, centre z, strength;
 * forward x, forward z, half length, half width); info: count, darkness */
int r2_contact_shadows(const R2Renderer *r, float info[4], float (*out)[4], int max)
{
    float eye[3] = { r->invView[12], r->invView[13], r->invView[14] };
    int order[R2_MAX_WHEELS], n = 0;
    for (int i = 0; i < r->nwheels; i++) {
        const float *o = r->wheelRec[i];
        if (!(o[11] > 0.01f) || isnan(o[14])) continue;
        order[n++] = i;
    }
    for (int i = 1; i < n; i++) {   /* nearest first (insertion: at most 64) */
        int v = order[i], j = i;
        float dv = (r->wheelRec[v][1] - eye[0]) * (r->wheelRec[v][1] - eye[0]) + (r->wheelRec[v][3] - eye[2]) * (r->wheelRec[v][3] - eye[2]);
        while (j > 0) {
            const float *u = r->wheelRec[order[j - 1]];
            float du = (u[1] - eye[0]) * (u[1] - eye[0]) + (u[3] - eye[2]) * (u[3] - eye[2]);
            if (du <= dv) break;
            order[j] = order[j - 1]; j--;
        }
        order[j] = v;
    }
    int m = n < max / 2 ? n : max / 2;
    for (int k = 0; k < m; k++) {
        const float *o = r->wheelRec[order[k]];
        out[2 * k][0] = o[1]; out[2 * k][1] = o[14]; out[2 * k][2] = o[3]; out[2 * k][3] = o[11];
        out[2 * k + 1][0] = o[12]; out[2 * k + 1][1] = o[13];
        out[2 * k + 1][2] = 0.55f * o[10] + 0.12f;   /* along the tyre: its patch and a little before and behind it */
        out[2 * k + 1][3] = o[9] + 0.07f;            /* across: its width and a little to each side */
    }
    info[0] = (float)m; info[1] = r->contactShadow; info[2] = 0; info[3] = 0;
    return m;
}

/* the cars down onto the road: the game draws its wheels with their centres 1.25 ft over the physics' tyre contact point, but most of
 * its wheel models are smaller than that (the shared WHEEL model's radius is 0.286 m: its tyres hover 9.5 cm over the road, in the
 * game's own renderer too); render2 draws each car (body, hood, wheels, parts) that much lower, so its lowest tyre stands on the road
 * render2 draws (laid on the collision: tools/rebuild/contact_fit.py). With the game's tyres (render2_game_wheels) the amount is the
 * mean of its wheels' gaps over the visible ground less the game's height of each tyre over its road (0 on the ground), within -1 m ..
 * +30 cm (so it stays the same few cm through a jump, and a car the game's frame shows sunk into a ramp comes out of it); without them,
 * its lowest tyre's gap while within the game's wheel offsets (-5 .. +16 cm), a car further up keeping the amount it had. Then the body
 * tilted onto its wheels and each wheel's travel against it (body_fit, body_ease). View only: the game's cars, their physics and the camera
 * are untouched. Setting contact_settle 0 turns it off. */
static float air_of(const float *o) { return isnan(o[16]) ? 0.0f : o[16]; }

/* m (an object's placement, column major) turned by rot about pivot, then down by down */
static void rigid_apply(float *m, const float rot[9], const float pivot[3], float down)
{
    for (int c = 0; c < 3; c++) {
        float v[3] = { m[4 * c], m[4 * c + 1], m[4 * c + 2] };
        for (int a = 0; a < 3; a++) m[4 * c + a] = rot[a] * v[0] + rot[3 + a] * v[1] + rot[6 + a] * v[2];
    }
    float p[3] = { m[12] - pivot[0], m[13] - pivot[1], m[14] - pivot[2] };
    for (int a = 0; a < 3; a++) m[12 + a] = rot[a] * p[0] + rot[3 + a] * p[1] + rot[6 + a] * p[2] + pivot[a];
    m[13] -= down;
}

static void rigid_point(const float rot[9], const float pivot[3], float down, const float in[3], float out[3])
{
    float p[3] = { in[0] - pivot[0], in[1] - pivot[1], in[2] - pivot[2] };
    for (int a = 0; a < 3; a++) out[a] = rot[a] * p[0] + rot[3 + a] * p[1] + rot[6 + a] * p[2] + pivot[a];
    out[1] -= down;
}

typedef struct { int rec[R2_MAX_CARS], n; float centre[3]; int game; } SettleGroup;   /* (game: its game car, -1 none known) */

/* wheel q is the group's: by its game tyre where it has one and the group its game car, else by its car record */
static int wheel_of(const R2Renderer *r, int q, const SettleGroup *sg)
{
    if (sg->game >= 0 && r->wheelGame[q] >= 0) return r->wheelGame[q] / 4 == sg->game;
    int mine = 0;
    for (int g = 0; g < sg->n; g++) mine |= (int)r->wheelRec[q][0] == sg->rec[g];
    return mine;
}

/* a tyre's travel against its body this frame: where it should be (need, + down out of the arch), within contact_travel_up / _down; down
 * at most contact_travel_rate a frame from where it was (prev, had: it was set last frame; on the ground, following its road down,
 * contact_travel_rate_ground); up into the arch at once on the ground (the road pushes a tyre up, never through it), at the rate in the
 * air */
static float travel_step(const R2Renderer *r, float need, float prev, int had, int ground)
{
    float t = fminf(fmaxf(need, -r->contactTravelUp), r->contactTravelDown), down = ground ? r->contactTravelRateGround : r->contactTravelRate;
    if (had) {
        if (t > prev + down) t = prev + down;
        if (!ground && t < prev - r->contactTravelRate) t = prev - r->contactTravelRate;
    }
    return t;
}

/* the turn onto slope (drop over x and z): about the horizontal axis (slope z, 0, -slope x) by atan |slope| (a point at (x, z) from the
 * middle goes down by slope . (x, z)); column major, rot[3 * col + row] */
static void slope_rotation(const float slope[2], float rot[9])
{
    for (int k = 0; k < 9; k++) rot[k] = k % 4 == 0 ? 1.0f : 0.0f;
    float s2 = sqrtf(slope[0] * slope[0] + slope[1] * slope[1]);
    if (s2 <= 1e-7f) return;
    float ux = slope[1] / s2, uz = -slope[0] / s2, th = atanf(s2), cs = cosf(th), sn = sinf(th), ic = 1 - cs;
    float R[3][3] = { { cs + ux * ux * ic, -uz * sn, ux * uz * ic }, { uz * sn, cs, -ux * sn }, { ux * uz * ic, ux * sn, cs + uz * uz * ic } };   /* (Rodrigues) */
    for (int row = 0; row < 3; row++) for (int col = 0; col < 3; col++) rot[3 * col + row] = R[row][col];
}

/* the body as drawn eased onto its aim (the game's orientation plus the slope aimed for): critically damped, about 90 % there after
 * contact_tilt_ease frames, its turning speed carried from frame to frame (so it starts and stops smoothly; the game's own swings of a
 * car's pitch on a landing, a step a game frame, come in eased with it). Out: the slope as eased (at most maxSlope over the game's) and
 * the speed after this frame */
static void body_ease(const R2Renderer *r, const R2BodyTilt *bt, const float game[2], const float aim[2], float maxSlope, float out[2], float vel[2])
{
    if (!(r->contactTiltEase > 0)) return;   /* (0: at once) */
    float om = 3.89f / r->contactTiltEase, e = expf(-om);
    for (int a = 0; a < 2; a++) {
        float target = game[a] + aim[a], x0 = bt->world[a] - target, v0 = bt->vel[a];
        out[a] = target + (x0 + (v0 + om * x0)) * e - game[a];
        vel[a] = (v0 - om * (v0 + om * x0)) * e;
    }
    float l = sqrtf(out[0] * out[0] + out[1] * out[1]);
    if (l > maxSlope) { out[0] *= maxSlope / l; out[1] *= maxSlope / l; }
}

/* a body's place at slope s: its turn and drop (where its wheels best stand: x, z from its middle, v how far each should go down, w its
 * weight), each lead tyre's travel (tb its rest position, prev / had its travel last frame, ground: the game has it on the road), and
 * the lift: the body up by what the travel of a tyre on the ground cannot take up into the arch (never a tyre into the road); what that
 * leaves the tyres on the ground floating over their road (the most) */
typedef struct { float rot[9], down, lift, floating, travel[4]; } BodyFit;

static void body_fit(const R2Renderer *r, const float s[2], int nt, const float *x, const float *z, const float *v, const float *w,
                     const float (*tb)[3], const float *centre, const float gup[3], const float *prev, const int *had, const int *ground, BodyFit *bf)
{
    slope_rotation(s, bf->rot);
    /* (the travel runs along the turned body's up axis: a tyre goes that much less far up or down, uy of it; a body whose model's up is
     * not near the world's travels straight up and down, as r2_contact_settle moves its wheels) */
    const float *m = bf->rot;
    float uy = m[1] * gup[0] + m[4] * gup[1] + m[7] * gup[2];
    if (!(uy >= 0.5f)) uy = 1.0f;
    float sw = 0, down = 0, need[4], lift = 0;
    for (int k = 0; k < nt; k++) { sw += w[k]; down += w[k] * (v[k] - s[0] * x[k] - s[1] * z[k]); }
    down /= sw;
    for (int k = 0; k < nt; k++) {
        float p[3];
        rigid_point(bf->rot, centre, down, tb[k], p);
        need[k] = v[k] - (tb[k][1] - p[1]);
        if (ground[k]) lift = fmaxf(lift, (-r->contactTravelUp - need[k] / uy) * uy);   /* (up into the arch is at once: only past it is a tyre left in the road) */
    }
    bf->down = down - lift; bf->lift = lift; bf->floating = 0;
    for (int k = 0; k < nt; k++) {
        float n = (need[k] + lift) / uy;   /* (the body up by the lift: each tyre that much further to go down) */
        bf->travel[k] = travel_step(r, n, prev[k], had[k], ground[k]);
        if (ground[k]) bf->floating = fmaxf(bf->floating, (n - bf->travel[k]) * uy);
    }
}

void r2_contact_settle(R2Renderer *r)
{
    float prevAt[R2_MAX_CARS][3], prevDrop[R2_MAX_CARS];
    int nprev = r->nsettle;
    memcpy(prevAt, r->settleAt, sizeof prevAt); memcpy(prevDrop, r->settleDrop, sizeof prevDrop);
    r->nsettle = 0;
    if (!(r->contactSettle > 0)) { r->nwheelDrop = 0; return; }
    int done[R2_MAX_CARS] = { 0 };
    SettleGroup groups[R2_MAX_CARS];
    int ngroups = 0;
    /* each car record's game car: the one whose four tyres' middle is nearest it (within 2.5 m); two cars side by side are told apart
     * by the game's own, not by distance */
    int recGame[R2_MAX_CARS], ngame = r->ngameWheels / 4;
    for (int i = 0; i < r->ncars; i++) {
        const float *w = r->objectModel[1 + i];
        float best = 2.5f * 2.5f;
        recGame[i] = -1;
        for (int g = 0; g < ngame; g++) {
            float mx = 0, mz = 0;
            for (int k = 0; k < 4; k++) { mx += 0.25f * r->gameWheel[4 * g + k][0]; mz += 0.25f * r->gameWheel[4 * g + k][2]; }
            float d = (mx - w[12]) * (mx - w[12]) + (mz - w[14]) * (mz - w[14]);
            if (d < best) { best = d; recGame[i] = g; }
        }
    }
    for (int i = 0; i < r->ncars && r->nsettle < R2_MAX_CARS; i++) {
        if (done[i]) continue;
        const float *w = r->objectModel[1 + i];
        float c[3] = { w[12], w[13], w[14] };
        /* its group: the car records of its game car (a body and its hood), else the records within 2.5 m that have none; its wheels
         * (wheel_of) */
        int group[R2_MAX_CARS], ng = 0;
        for (int j = 0; j < r->ncars; j++) {
            const float *v = r->objectModel[1 + j];
            int same = recGame[i] >= 0 ? recGame[j] == recGame[i]
                                       : recGame[j] < 0 && (v[12] - c[0]) * (v[12] - c[0]) + (v[14] - c[2]) * (v[14] - c[2]) < 2.5f * 2.5f;
            if (!done[j] && same) { group[ng++] = j; done[j] = 1; }
        }
        SettleGroup *sg = &groups[ngroups];
        memcpy(sg->rec, group, sizeof(int) * (size_t)ng); sg->n = ng; sg->game = recGame[i];
        float lowest = 1e30f, sum = 0;
        int known = 0;
        for (int q = 0; q < r->nwheels; q++) {
            const float *o = r->wheelRec[q];
            if (!wheel_of(r, q, sg) || isnan(o[14])) continue;
            if (o[4] - o[14] - air_of(o) < lowest) lowest = o[4] - o[14] - air_of(o);
            if (!isnan(o[16]) && r->wheelGame[q] >= 0) { sum += o[4] - o[14] - o[16]; known++; }
        }
        /* with the game's tyres: the car by its wheels' mean gap over where the physics has them (the game's draw offset, and where the
         * game's frame shows the car sunk into a ramp it lands on, dead-reckoned through it, out of it: the wheels then move less against
         * the body) */
        if (known >= 2 && sum / known >= -1.0f && sum / known <= 0.3f) lowest = sum / known;
        else if (known >= 2) lowest = NAN;
        float held = NAN, bd = 3.0f * 3.0f;
        for (int p = 0; p < nprev; p++) {
            float d = (prevAt[p][0] - c[0]) * (prevAt[p][0] - c[0]) + (prevAt[p][2] - c[2]) * (prevAt[p][2] - c[2]);
            if (d < bd) { bd = d; held = prevDrop[p]; }
        }
        float drop = (known >= 2 && !isnan(lowest)) || (lowest >= -0.05f && lowest <= 0.16f) ? lowest : (!isnan(held) ? held : 0.0f);
        /* (no pop where the ground under it steps; with the game's tyres the car follows them at once: the game's frame has the car
         * where the physics has its tyres, so a lag here only left the wheels to make it up against the body) */
        if (known < 2 && !isnan(held) && fabsf(drop - held) > 0.002f) drop = held + (drop - held) * 0.5f;
        drop *= r->contactSettle;
        r->settleAt[r->nsettle][0] = c[0]; r->settleAt[r->nsettle][1] = c[1]; r->settleAt[r->nsettle][2] = c[2];
        r->settleDrop[r->nsettle++] = drop;
        ngroups++;
        sg->centre[0] = c[0]; sg->centre[1] = c[1] - drop; sg->centre[2] = c[2];
        if (drop == 0) continue;
        for (int g = 0; g < ng; g++) { r->objectModel[1 + group[g]][13] -= drop; r->carState[group[g]].world[13] -= drop; }
    }
    /* each part's car: a wheel's by its game tyre (wheel_of), anything else the nearest car record within 3 m; then each car's drop */
    int partGroup[R2_MAX_PARTS];
    for (int k = 0; k < r->nparts && k < R2_MAX_PARTS; k++) {
        const float *pw = r->objectModel[R2_OBJECT_PARTS + k];
        float best = 3.0f * 3.0f;
        partGroup[k] = -1;
        for (int gi = 0; gi < ngroups; gi++)
            for (int j = 0; j < groups[gi].n; j++) {
                const float *v = r->objectModel[1 + groups[gi].rec[j]];
                float d = (pw[12] - v[12]) * (pw[12] - v[12]) + (pw[14] - v[14]) * (pw[14] - v[14]);
                if (d < best) { best = d; partGroup[k] = gi; }
            }
    }
    for (int q = 0; q < r->nwheels; q++) {
        int k = r->wheelPart[q];
        if (k < 0 || k >= r->nparts || k >= R2_MAX_PARTS) continue;
        for (int gi = 0; gi < ngroups; gi++) if (wheel_of(r, q, &groups[gi])) { partGroup[k] = gi; break; }
    }
    for (int k = 0; k < r->nparts && k < R2_MAX_PARTS; k++)
        if (partGroup[k] >= 0) r->objectModel[R2_OBJECT_PARTS + k][13] -= r->settleDrop[partGroup[k]];
    for (int q = 0; q < r->nwheels; q++) {
        int k = r->wheelPart[q];
        if (k < 0 || k >= r->nparts || k >= R2_MAX_PARTS || partGroup[k] < 0) continue;
        r->wheelRec[q][2] -= r->settleDrop[partGroup[k]]; r->wheelRec[q][4] -= r->settleDrop[partGroup[k]];
    }
    /* then each wheel: where it should stand. The game draws its four wheels fixed to the body, so with the body rolled or pitched by the
     * physics one or two of them stood off the road (up to 60 cm on a kerb, a bump, a ramp it lands on, while the physics has the tyre on
     * it). While the game has the tyre on the ground the wheel belongs on the surface under it; in the air, near the road, the game's height
     * over that surface (the physics' own: it leaves and lands as the game has it), higher up where the game draws it on its body. The
     * step at a takeoff or a landing (the physics' tyre and the drawn wheel stand a little apart, so the road under one is not the surface
     * under the other) eases out over a few frames: halved each frame (once on the ground at most 3 cm of it is left). Without the game's
     * tyres: onto the surface within 30 cm, further off the amount it had. Where each should stand is how far below where the game has
     * it: want[] (the body then takes what it can of that, body_fit below; a wheel of a car it cannot tilt is moved by it all) */
    float pAt[R2_MAX_WHEELS][3], pDrop[R2_MAX_WHEELS], want[R2_MAX_WHEELS];
    int np = r->nwheelDrop;
    memcpy(pAt, r->wheelAt, sizeof pAt); memcpy(pDrop, r->wheelDrop, sizeof pDrop);
    r->nwheelDrop = 0;
    r->settleFrame++;
    /* the parts drawn for one game tyre (a tyre and its rim, a second piece) move together, by the gap of the lowest of them: the one
     * that meets the road */
    int lead[R2_MAX_WHEELS];
    for (int q = 0; q < r->nwheels; q++) {
        lead[q] = q;
        for (int p = 0; p < r->nwheels; p++)
            if (r->wheelGame[p] >= 0 && r->wheelGame[p] == r->wheelGame[q] && r->wheelRec[p][4] < r->wheelRec[lead[q]][4]) lead[q] = p;
    }
    float leadGap[R2_MAX_WHEELS];
    for (int q = 0; q < r->nwheels; q++) {
        const float *o = r->wheelRec[lead[q]];
        leadGap[q] = isnan(o[14]) ? NAN : o[4] - o[14];
    }
    for (int q = 0; q < r->nwheels; q++) {
        float *o = r->wheelRec[q];
        float g = leadGap[q], air = o[16];
        o[18] = r->wheelGame[q] < 0 ? -1.0f : (float)r->wheelGame[q] + (lead[q] == q ? 0.0f : 1000.0f);
        int prev = -1;
        float bd = 1.0f * 1.0f;   /* (this wheel last frame: a car's wheels stand 1.4 m and more apart; at 60 m/s a wheel moves 1 m a field) */
        for (int p = 0; p < np; p++) {
            float d = (pAt[p][0] - o[1]) * (pAt[p][0] - o[1]) + (pAt[p][2] - o[3]) * (pAt[p][2] - o[3]);
            if (d < bd) { bd = d; prev = p; }
        }
        float held = prev >= 0 ? pDrop[prev] : NAN, target, ease = 0;
        int id = r->wheelGame[q];
        if (id >= 0 && !isnan(air)) {
            /* the game's tyre: this wheel last frame is that tyre's (a car moves a metre a frame at speed: its wheels are told apart by
             * the game's own, not by where they were); on the ground (air 0) onto the surface, in the air its height over it */
            R2TyreSettle *st = &r->gameWheelState[id];
            if (st->stamp == r->settleFrame) {   /* (its second part: rim and tyre drawn apart) as the first */
                target = st->target; ease = st->ease;
            } else {
                int had = st->stamp == r->settleFrame - 1;
                held = had ? st->drop : NAN;
                target = !isnan(g) && g - air >= -1.0f && g - air <= 1.0f ? g - air : (!isnan(held) ? held : 0.0f);
                /* in the air: near the road (under 10 cm) as the physics' tyre, from 50 cm up as the game draws the wheel on its body
                 * (the physics lets a tyre in the air hang its suspension's whole travel under the body: drawn so the wheels dangled),
                 * smoothly between: a wheel leaves and lands as the physics has it and flies with its car */
                if (!isnan(g) && air >= 0.02f) {
                    float u = fminf(fmaxf((air - 0.10f) / 0.40f, 0.0f), 1.0f);
                    target *= 1.0f - u * u * (3.0f - 2.0f * u);
                }
                if (had) {
                    /* a takeoff or a landing (the road under the physics' tyre is not the surface under the drawn wheel: they stand apart
                     * by the wheelbases' difference, on a crest or a ramp some cm in height): the jump eases out */
                    /* (a tyre less than 2 cm over its road counts as on it: the physics marks a wheel off the ground the field it leaves,
                     * and the frame's dead reckoning can bring a falling one down to the road before the physics lands it) */
                    int ground = air < 0.02f, flip = ground != (st->air < 0.02f);
                    ease = st->ease * 0.5f;
                    if (flip) ease = held - target;
                    /* on the ground at most 3 cm of it, and only over the road, never into it: a landing puts the tyre on the road (the
                     * game's own frame can show it sunk into the road there, dead-reckoned through it) */
                    if (ground) ease = fminf(fmaxf(ease, -0.03f), 0.0f);
                    if (fabsf(ease) < 0.002f) ease = 0;
                }
                st->stamp = r->settleFrame; st->target = target; st->ease = ease; st->air = air;
                st->drop = (target + ease) * r->contactSettle;
            }
        } else
            target = !isnan(g) && g >= -0.30f && g <= 0.30f ? g : (!isnan(held) ? held : 0.0f);
        want[q] = (target + ease) * r->contactSettle;
        r->wheelAt[r->nwheelDrop][0] = o[1]; r->wheelAt[r->nwheelDrop][1] = o[2]; r->wheelAt[r->nwheelDrop][2] = o[3];
        r->wheelDrop[r->nwheelDrop++] = want[q];
        o[19] = ease;
        for (int k = 20; k < R2_WHEEL_FLOATS; k++) if (k != 20 && k != 21 && k != 22) o[k] = NAN;
    }
    /* the body onto its wheels: the game draws a car rigid, its wheels fixed to the body, while the physics has each tyre on its own road
     * (on a ramp it lands on the game's frame shows the nose sunk 60 cm into the ramp and the tail as far over it, for a few frames; over
     * bumps a wheel each way). The body takes what a rigid car can: the plane through where its wheels should stand (a drop and a tilt: a
     * small turn about its middle on top of the game's own orientation, at most contact_tilt degrees; the wheels on the ground count fully,
     * those in the air a quarter); each wheel then travels along its body's up axis for the rest (travel_step: up into the arch at once on
     * the ground, down out of it at most contact_travel_rate a frame). The body as drawn eases onto its new tilt (body_ease: over about
     * contact_tilt_ease frames, eased in and out), and where its wheels' travel cannot take what that leaves a wheel on the ground the body
     * rises (body_fit): a tyre is never drawn into the surface it stands on. The tilt comes in sooner where easing would leave a wheel on
     * the ground floating over its road (the body cannot rise off one wheel to clear another) or the body lifted more than contact_lift.
     * What is left: [26]; the lift: [28]; how much sooner the tilt came in (0 eased .. 1 at once): [29] */
    int moved[R2_MAX_WHEELS] = { 0 };
    float maxSlope = tanf(fmaxf(r->contactTilt, 0.0f) * 3.14159265f / 180.0f);
    for (int gi = 0; gi < ngroups && r->contactTilt > 0; gi++) {
        SettleGroup *sg = &groups[gi];
        /* its wheels: one per game tyre (the lead part), of one game car */
        int tw[4], nt = 0, gcar = -1;
        for (int q = 0; q < r->nwheels; q++) {
            const float *o = r->wheelRec[q];
            if (!wheel_of(r, q, sg) || lead[q] != q || r->wheelGame[q] < 0 || isnan(o[16])) continue;
            int dup = 0;
            for (int k = 0; k < nt; k++) dup |= r->wheelGame[tw[k]] == r->wheelGame[q];
            if (dup || nt == 4) continue;
            if (gcar < 0) gcar = r->wheelGame[q] / 4;
            if (r->wheelGame[q] / 4 != gcar) continue;
            tw[nt++] = q;
        }
        if (nt < 3) continue;
        const float *c = sg->centre;
        float x[4], z[4], v[4], w[4], pl[3], tb[4][3], prev[4];
        int had[4], ground[4];
        for (int k = 0; k < nt; k++) {
            const float *o = r->wheelRec[tw[k]];
            /* (on the ground: the game has it there and render2 found a surface under it; with none found its aim is only held from before) */
            x[k] = o[1] - c[0]; z[k] = o[3] - c[2]; v[k] = want[tw[k]]; ground[k] = o[16] < 0.02f && !isnan(leadGap[tw[k]]); w[k] = ground[k] ? 1.0f : 0.25f;
            tb[k][0] = o[1]; tb[k][1] = o[2]; tb[k][2] = o[3];
            const R2TyreSettle *st = &r->gameWheelState[r->wheelGame[tw[k]]];
            had[k] = st->travelStamp == r->settleFrame - 1; prev[k] = had[k] ? st->travel : 0;
        }
        if (!plane_fit(nt, x, z, v, w, pl)) continue;
        float sl = sqrtf(pl[1] * pl[1] + pl[2] * pl[2]), aim[2] = { pl[1], pl[2] };
        if (sl > maxSlope) { aim[0] *= maxSlope / sl; aim[1] *= maxSlope / sl; }
        /* the game's own orientation (the drawn body's tilt is this plus the slope) */
        const float *gb = r->objectModel[1 + sg->rec[0]];
        float gup[3] = { gb[4], gb[5], gb[6] }, game[2] = { 0, 0 };
        v3_normalize(gup);
        if (gup[1] > 0.5f) { game[0] = gup[0] / gup[1]; game[1] = gup[2] / gup[1]; }
        R2BodyTilt *bt = &r->bodyTilt[gcar];
        float eased[2] = { aim[0], aim[1] }, vel[2] = { 0, 0 };
        if (bt->stamp == r->settleFrame - 1) body_ease(r, bt, game, aim, maxSlope, eased, vel);
        BodyFit fit, best;
        float slope[2] = { eased[0], eased[1] }, sooner = 0, bestCost = 1e30f;
        for (int i = 0; i <= 8; i++) {
            float a = (float)i / 8.0f, s2[2] = { eased[0] + a * (aim[0] - eased[0]), eased[1] + a * (aim[1] - eased[1]) };
            body_fit(r, s2, nt, x, z, v, w, tb, c, gup, prev, had, ground, &fit);
            float cost = fmaxf(fit.floating - 0.015f, 0.0f) + fmaxf(fit.lift - r->contactLift, 0.0f);
            if (cost < bestCost - 1e-5f) { bestCost = cost; best = fit; sooner = a; slope[0] = s2[0]; slope[1] = s2[1]; }
            if (cost <= 0) break;
        }
        bt->world[0] = game[0] + slope[0]; bt->world[1] = game[1] + slope[1];
        bt->vel[0] = vel[0] * (1 - sooner); bt->vel[1] = vel[1] * (1 - sooner); bt->stamp = r->settleFrame;
        for (int k = 0; k < nt; k++) {
            R2TyreSettle *st = &r->gameWheelState[r->wheelGame[tw[k]]];
            st->travel = best.travel[k]; st->travelStamp = r->settleFrame;
        }
        const float *rot = best.rot, down = best.down;
        /* the wheels' rest positions on the turned body (before it moves), then the body and its parts */
        float before[R2_MAX_WHEELS][3];
        for (int q = 0; q < r->nwheels; q++) { before[q][0] = r->wheelRec[q][1]; before[q][1] = r->wheelRec[q][2]; before[q][2] = r->wheelRec[q][3]; }
        for (int j = 0; j < sg->n; j++) { rigid_apply(r->objectModel[1 + sg->rec[j]], rot, c, down); rigid_apply(r->carState[sg->rec[j]].world, rot, c, down); }
        for (int k = 0; k < r->nparts && k < R2_MAX_PARTS; k++) if (partGroup[k] == gi) rigid_apply(r->objectModel[R2_OBJECT_PARTS + k], rot, c, down);
        const float *bw = r->objectModel[1 + sg->rec[0]];
        float up[3] = { bw[4], bw[5], bw[6] };
        v3_normalize(up);
        if (up[1] < 0.5f) { up[0] = 0; up[1] = 1; up[2] = 0; }
        float s2 = sqrtf(slope[0] * slope[0] + slope[1] * slope[1]);
        float tiltDeg = atanf(s2) * 180.0f / 3.14159265f, fitDeg = atanf(sl) * 180.0f / 3.14159265f;
        for (int q = 0; q < r->nwheels; q++) {
            float *o = r->wheelRec[q];
            int k = r->wheelPart[q];
            if (k < 0 || k >= r->nparts || partGroup[k] != gi) continue;
            float p[3];
            rigid_point(rot, c, down, before[q], p);
            float bodyDrop = before[q][1] - p[1];   /* how far the body took this wheel down */
            /* its travel: its tyre's (set above for the car's lead parts; a second part as its first) */
            int t = r->wheelGame[q];
            float travel;
            if (t >= 0 && r->gameWheelState[t].travelStamp == r->settleFrame) travel = r->gameWheelState[t].travel;
            else if (t >= 0) {
                R2TyreSettle *st = &r->gameWheelState[t];
                travel = travel_step(r, (want[lead[q]] - bodyDrop) / up[1], st->travel, st->travelStamp == r->settleFrame - 1, !isnan(o[16]) && o[16] < 0.02f);
                st->travel = travel; st->travelStamp = r->settleFrame;
            } else
                travel = fminf(fmaxf((want[q] - bodyDrop) / up[1], -r->contactTravelUp), r->contactTravelDown);
            float *pw = r->objectModel[R2_OBJECT_PARTS + k];
            for (int a = 0; a < 3; a++) pw[12 + a] -= travel * up[a];
            float nc[3] = { p[0] - travel * up[0], p[1] - travel * up[1], p[2] - travel * up[2] };
            float dy = o[2] - nc[1];
            o[1] = nc[0]; o[2] = nc[1]; o[3] = nc[2]; o[4] -= dy;
            o[17] = travel; o[23] = dy; o[24] = tiltDeg; o[25] = fitDeg; o[26] = want[q] - dy; o[27] = down; o[28] = best.lift; o[29] = sooner;
            moved[q] = 1;
        }
    }
    /* the wheels of a car not tilted (fewer than three of its game tyres seen: a car at the edge of the view; no game tyres): each moved
     * by all of it; a game tyre's wheel down out of the arch no faster than contact_travel_rate (on the ground _rate_ground) a frame from
     * where it was, up at once on the ground (travel_step without its limits) */
    for (int q = 0; q < r->nwheels; q++) {
        if (moved[q]) continue;
        float *o = r->wheelRec[q], m = want[q];
        int t = r->wheelGame[q];
        if (t >= 0) {
            R2TyreSettle *st = &r->gameWheelState[t];
            if (st->travelStamp == r->settleFrame) m = st->travel;
            else {
                if (st->travelStamp == r->settleFrame - 1) {
                    int ground = !isnan(o[16]) && o[16] < 0.02f;
                    float down = ground ? r->contactTravelRateGround : r->contactTravelRate;
                    if (m > st->travel + down) m = st->travel + down;
                    if (!ground && m < st->travel - r->contactTravelRate) m = st->travel - r->contactTravelRate;
                }
                st->travel = m; st->travelStamp = r->settleFrame;
            }
        }
        int k = r->wheelPart[q];
        if (k >= 0 && k < r->nparts) r->objectModel[R2_OBJECT_PARTS + k][13] -= m;
        o[2] -= m; o[4] -= m; o[17] = m; o[23] = m; o[26] = want[q] - m;
    }
    for (int q = 0; q < r->nwheels; q++) {   /* the contact shadows by where the wheels now are */
        float *o = r->wheelRec[q];
        o[11] = isnan(o[14]) ? 0 : 1.0f - fminf(fmaxf((o[4] - o[14] - 0.02f) / 0.23f, 0.0f), 1.0f);
    }
}
