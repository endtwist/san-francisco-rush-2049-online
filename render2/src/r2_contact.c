/* render2/src/r2_contact.c — where the cars' tyres meet the ground render2 draws: each game wheel's contact with the visible surface
 * (the rebuilt world's up-facing triangles and this frame's game track triangles), for the contact check (render2_wheel_contacts,
 * tools/contact/gap.py) and the contact shadows (a soft dark ellipse on the ground under each tyre, scene.wgsl contact_occlusion).
 *
 * The wheels are the game's own: the parts it draws with the wheel shading (R2_SHADING_WHEEL), placed each frame by the game
 * (hle_render2.c). Per wheel: its centre, its lowest point (the wheel model's bounds through its placement), the highest visible
 * surface under its centre at most 0.6 m over its lowest point (the rebuilt world's; the game track's), how many surfaces that are not
 * decals lie within 1.5 cm of that top (2 or more: a depth fight), the tyre's radius and half width, and the contact shadow's strength
 * (full on the ground, gone 25 cm over it: a wheel in the air casts none); then the cars settled onto the road (r2_contact_settle). View only: nothing here moves a car. */
#include "r2_internal.h"
#include "r2_math.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { CONTACT_CELL = 2 };   /* = r2_cars.c GROUND_CELL: the ground grid's cells (metres) */
static const float REACH = 0.6f;      /* the ground looked for at most this far over the wheel's lowest point (an awning is not its road) */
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
        n++;
    }
    r->nwheels = n;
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
 * render2 draws (laid on the collision: tools/rebuild/contact_fit.py). The amount is each car's lowest tyre over the visible ground
 * while it is within the game's wheel offsets (-5 .. +16 cm); a car further up (a jump, a hop off a kerb) keeps the amount it had, so
 * it leaves and lands as the game moves it, the same few cm lower throughout. View only: the game's cars, their physics and the
 * camera are untouched. Setting contact_settle 0 turns it off. */
void r2_contact_settle(R2Renderer *r)
{
    float prevAt[R2_MAX_CARS][3], prevDrop[R2_MAX_CARS];
    int nprev = r->nsettle;
    memcpy(prevAt, r->settleAt, sizeof prevAt); memcpy(prevDrop, r->settleDrop, sizeof prevDrop);
    r->nsettle = 0;
    if (!(r->contactSettle > 0)) return;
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
        float lowest = 1e30f;
        for (int q = 0; q < r->nwheels; q++) {
            const float *o = r->wheelRec[q];
            int mine = 0;
            for (int g = 0; g < ng; g++) mine |= (int)o[0] == group[g];
            if (mine && !isnan(o[14]) && o[4] - o[14] < lowest) lowest = o[4] - o[14];
        }
        float held = NAN, bd = 3.0f * 3.0f;
        for (int p = 0; p < nprev; p++) {
            float d = (prevAt[p][0] - c[0]) * (prevAt[p][0] - c[0]) + (prevAt[p][2] - c[2]) * (prevAt[p][2] - c[2]);
            if (d < bd) { bd = d; held = prevDrop[p]; }
        }
        float drop = lowest >= -0.05f && lowest <= 0.16f ? lowest : (!isnan(held) ? held : 0.0f);
        if (!isnan(held) && fabsf(drop - held) > 0.002f) drop = held + (drop - held) * 0.5f;   /* (no pop where the ground under it steps) */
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
    /* then each wheel onto the road under it: the game draws its four wheels fixed to the body (no suspension travel), so with the body
     * rolled or pitched by the physics one or two of them stood off the road; each is let down (or up) by its own gap while that is within
     * the game's wheel offsets, else it keeps the amount it had (a wheel in the air) */
    float pAt[R2_MAX_WHEELS][3], pDrop[R2_MAX_WHEELS];
    int np = r->nwheelDrop;
    memcpy(pAt, r->wheelAt, sizeof pAt); memcpy(pDrop, r->wheelDrop, sizeof pDrop);
    r->nwheelDrop = 0;
    for (int q = 0; q < r->nwheels; q++) {
        float *o = r->wheelRec[q];
        float g = isnan(o[14]) ? NAN : o[4] - o[14], held = NAN, bd = 0.6f * 0.6f;
        for (int p = 0; p < np; p++) {
            float d = (pAt[p][0] - o[1]) * (pAt[p][0] - o[1]) + (pAt[p][2] - o[3]) * (pAt[p][2] - o[3]);
            if (d < bd) { bd = d; held = pDrop[p]; }
        }
        /* onto the surface under it within 30 cm (the game's body roll lifts a wheel up to 25 cm off its road while the physics has it
         * on the ground; a kerb's height out of a surface drawn over the collision); further off (a jump): the amount it had */
        float drop = !isnan(g) && g >= -0.30f && g <= 0.30f ? g : (!isnan(held) ? held : 0.0f);
        drop *= r->contactSettle;
        r->wheelAt[r->nwheelDrop][0] = o[1]; r->wheelAt[r->nwheelDrop][1] = o[2]; r->wheelAt[r->nwheelDrop][2] = o[3];
        r->wheelDrop[r->nwheelDrop++] = drop;
        int k = r->wheelPart[q];
        if (k >= 0 && k < r->nparts) r->objectModel[R2_OBJECT_PARTS + k][13] -= drop;
        o[2] -= drop; o[4] -= drop;
        o[11] = isnan(o[14]) ? 0 : 1.0f - fminf(fmaxf((o[4] - o[14] - 0.02f) / 0.23f, 0.0f), 1.0f);
    }
}
