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

typedef struct { float worldTop, trackTop; int nworld, ntrack; float heights[16]; int decal[16]; int nh; } Column;

static void column_add(Column *c, float y, int decal)
{
    if (c->nh < 16) { c->heights[c->nh] = y; c->decal[c->nh] = decal; c->nh++; }
}

/* every visible up-facing surface over (x, z) at most `top` high */
static void column(const R2Renderer *r, float x, float z, float top, Column *col)
{
    memset(col, 0, sizeof *col);
    col->worldTop = col->trackTop = NAN;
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
                if (!decal && !(y <= col->worldTop)) col->worldTop = y;
            }
        }
    }
    /* the game's own track this frame: its opaque and cut-out batches (its decals are the cars' shadows and tyre marks; its blended
     * draws are glows) */
    for (int b = 0; b < r->ntrackBatches; b++) {
        const R2TrackBatch *tb = &r->trackBatches[b];
        if (tb->kind & ~1) continue;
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
            if (!(y <= col->trackTop)) col->trackTop = y;
        }
    }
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
        Column col;
        column(r, c[0], c[2], low + REACH, &col);
        float top = col.worldTop;
        int source = isnan(top) ? 0 : 1;
        if (!isnan(col.trackTop) && (isnan(top) || col.trackTop > top)) { top = col.trackTop; source = 2; }
        int near = 0;
        if (!isnan(top))
            for (int h = 0; h < col.nh; h++) if (!col.decal[h] && fabsf(col.heights[h] - top) < FIGHT) near++;
        /* (full on the ground, gone 25 cm over it: a wheel in the air casts none) */
        float strength = isnan(top) ? 0 : 1.0f - fminf(fmaxf((low - top - 0.02f) / 0.23f, 0.0f), 1.0f);
        o[1] = c[0]; o[2] = c[1]; o[3] = c[2]; o[4] = low; o[5] = col.worldTop; o[6] = col.trackTop; o[7] = (float)near;
        o[8] = (float)source; o[9] = halfWidth; o[10] = radius; o[11] = strength; o[12] = fx; o[13] = fz; o[14] = top;
        o[15] = (float)col.nworld + 100.0f * (float)col.ntrack;
        o[17] = 0; o[18] = -1; o[19] = 0;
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
 * its lowest tyre's gap while within the game's wheel offsets (-5 .. +16 cm), a car further up keeping the amount it had. View only: the
 * game's cars, their physics and the camera are untouched. Setting contact_settle 0 turns it off. */
static float air_of(const float *o) { return isnan(o[16]) ? 0.0f : o[16]; }

void r2_contact_settle(R2Renderer *r)
{
    float prevAt[R2_MAX_CARS][3], prevDrop[R2_MAX_CARS];
    int nprev = r->nsettle;
    memcpy(prevAt, r->settleAt, sizeof prevAt); memcpy(prevDrop, r->settleDrop, sizeof prevDrop);
    r->nsettle = 0;
    if (!(r->contactSettle > 0)) { r->nwheelDrop = 0; return; }
    int done[R2_MAX_CARS] = { 0 };
    for (int i = 0; i < r->ncars && r->nsettle < R2_MAX_CARS; i++) {
        if (done[i]) continue;
        const float *w = r->objectModel[1 + i];
        float c[3] = { w[12], w[13], w[14] };
        /* its group: the car records within 2.5 m (a body and its hood), its wheels (the records nearest one of them) */
        int group[R2_MAX_CARS], ng = 0;
        for (int j = 0; j < r->ncars; j++) {
            const float *v = r->objectModel[1 + j];
            if (!done[j] && (v[12] - c[0]) * (v[12] - c[0]) + (v[14] - c[2]) * (v[14] - c[2]) < 2.5f * 2.5f) { group[ng++] = j; done[j] = 1; }
        }
        float lowest = 1e30f, sum = 0;
        int known = 0;
        for (int q = 0; q < r->nwheels; q++) {
            const float *o = r->wheelRec[q];
            int mine = 0;
            for (int g = 0; g < ng; g++) mine |= (int)o[0] == group[g];
            if (!mine || isnan(o[14])) continue;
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
        if (drop == 0) continue;
        for (int g = 0; g < ng; g++) { r->objectModel[1 + group[g]][13] -= drop; r->carState[group[g]].world[13] -= drop; }
        for (int k = 0; k < r->nparts; k++) {   /* its parts: the wheels and anything else of it within 3 m */
            float *pw = r->objectModel[R2_OBJECT_PARTS + k];
            if ((pw[12] - c[0]) * (pw[12] - c[0]) + (pw[14] - c[2]) * (pw[14] - c[2]) < 3.0f * 3.0f) pw[13] -= drop;
        }
        for (int q = 0; q < r->nwheels; q++) {
            float *o = r->wheelRec[q];
            int mine = 0;
            for (int g = 0; g < ng; g++) mine |= (int)o[0] == group[g];
            if (mine) { o[2] -= drop; o[4] -= drop; }
        }
    }
    /* then each wheel: the game draws its four wheels fixed to the body (no suspension travel), so with the body rolled or pitched by the
     * physics one or two of them stood off the road (up to 60 cm on a kerb or a bump while the physics has the tyre on it). While the game
     * has the tyre on the ground the wheel is let down (or up) onto the surface under it; in the air, near the road, it is drawn the game's
     * height over that surface (the physics' own: it leaves and lands as the game has it), higher up it goes back to where the game draws
     * it on its body. The step at a takeoff or a landing (the physics' tyre and the drawn wheel stand a little apart, so the road under one
     * is not the surface under the other) eases out over a few frames: halved each frame (once on the ground at most 3 cm of it is left). Without the game's tyres: onto the
     * surface within 30 cm, further off the amount it had. */
    float pAt[R2_MAX_WHEELS][3], pDrop[R2_MAX_WHEELS];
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
                    /* on the ground at most 3 cm of it: a landing puts the tyre on the road (the game's own frame can show it sunk into the
                     * road there, dead-reckoned through it) */
                    if (ground) ease = fminf(fmaxf(ease, -0.03f), 0.03f);
                    if (fabsf(ease) < 0.002f) ease = 0;
                }
                st->stamp = r->settleFrame; st->target = target; st->ease = ease; st->air = air;
                st->drop = (target + ease) * r->contactSettle;
            }
        } else
            target = !isnan(g) && g >= -0.30f && g <= 0.30f ? g : (!isnan(held) ? held : 0.0f);
        float drop = (target + ease) * r->contactSettle;
        r->wheelAt[r->nwheelDrop][0] = o[1]; r->wheelAt[r->nwheelDrop][1] = o[2]; r->wheelAt[r->nwheelDrop][2] = o[3];
        r->wheelDrop[r->nwheelDrop++] = drop;
        int k = r->wheelPart[q];
        if (k >= 0 && k < r->nparts) r->objectModel[R2_OBJECT_PARTS + k][13] -= drop;
        o[2] -= drop; o[4] -= drop; o[17] = drop; o[19] = ease;
        o[11] = isnan(o[14]) ? 0 : 1.0f - fminf(fmaxf((o[4] - o[14] - 0.02f) / 0.23f, 0.0f), 1.0f);
    }
}
