/* Rush2049-Win/src/hle_render2.c — the seam to render2 (render2/, the remastered world's WebGPU renderer; web only for now).
 *
 * RUSH_RENDER=wgpu (high quality, a race on a track with a rebuilt stretch): while the camera is inside the stretch's corridor, the
 * look hands render2 the frame's view and cars and, when render2 drew it, draws only the HUD itself, over a transparent canvas
 * stacked on render2's (render2/web/r2_game.js). Elsewhere, and whenever render2 is not ready or the browser has no WebGPU, the look
 * draws as before. View only: everything here is read from the frame the game already built for the renderer.
 *   the camera   the frame space's eye (the refresh's interpolated eye, game feet) and the look's fitted view-projection
 *                (draw list -> clip): its last row is the view direction, its second row (made orthogonal to it) the up, and the
 *                ratio of their lengths the vertical field of view; all into render2's world (the stretch's glTF space:
 *                x = -(gx - ox) * ft, y = (gy - oy) * ft, z = (gz - oz) * ft, hle_rebuild.c)
 *   the cars     each car body call (CAR<n>FRAME1 / HOOD, the pack's repaintable model of the same name) with its paint colours and
 *                its model -> world transform: inverse(view-projection) * the call's projection * its model-view, then into glTF; its
 *                lights: the brake lights the game draws lit for the car nearest the body (gcb_view_cars), the headlights on at night
 *                (TRACK 4 and 6, where the game's light tables are its night ones)
 *   the wheels   each wheel call (WHEEL* / TIRE*): the game's own wheel geometry and textures, sent to render2 once per object and level of
 *                detail in the call's model space (the frame's triangles through the inverse of that transform), then placed each
 *                frame by its transform (the wheel's spin and steer are in it); and each car's four tyres as the physics has them
 *                (gcb_view_wheels: the contact point and its height over the road, 0 on the ground) */
#include "hle_internal.h"
#include "gcb.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>

EM_JS(int, r2bridge_ready, (void), { return globalThis.rushRender2 && globalThis.rushRender2.ready() ? 1 : 0; });
EM_JS(void, r2bridge_cars_begin, (void), { if (globalThis.rushRender2) globalThis.rushRender2.carsBegin(); });
EM_JS(int, r2bridge_car, (const char *name, int c1, int c2, int c3, float m0, float m1, float m2, float m3, float m4, float m5,
                          float m6, float m7, float m8, float m9, float m10, float m11, float m12, float m13, float m14, float m15,
                          float tr, float tg, float tb), {
    return globalThis.rushRender2 && globalThis.rushRender2.car(UTF8ToString(Number(name)), [c1, c2, c3], [m0, m1, m2, m3, m4, m5, m6, m7, m8, m9, m10, m11, m12, m13, m14, m15], [tr, tg, tb]) ? 1 : 0;
});
EM_JS(void, r2bridge_car_lights, (float brake, float headlights), {
    if (globalThis.rushRender2) globalThis.rushRender2.carLights(brake, headlights);
});
EM_JS(int, r2bridge_has_mesh, (const char *key, int triangles), {
    return globalThis.rushRender2 ? globalThis.rushRender2.hasMesh(UTF8ToString(Number(key)), triangles) | 0 : 1;
});
EM_JS(void, r2bridge_mesh, (const char *key, int triangles, const unsigned char *blob, int length, int kind), {
    if (globalThis.rushRender2) globalThis.rushRender2.mesh(UTF8ToString(Number(key)), triangles, HEAPU8.slice(Number(blob), Number(blob) + length), kind);
});
EM_JS(void, r2bridge_part, (const char *key, float m0, float m1, float m2, float m3, float m4, float m5, float m6, float m7, float m8, float m9,
                            float m10, float m11, float m12, float m13, float m14, float m15), {
    if (globalThis.rushRender2) globalThis.rushRender2.part(UTF8ToString(Number(key)), [m0, m1, m2, m3, m4, m5, m6, m7, m8, m9, m10, m11, m12, m13, m14, m15]);
});
EM_JS(int, r2bridge_frame, (float ex, float ey, float ez, float fx, float fy, float fz, float ux, float uy, float uz, float fovY, int player,
                            float aspect, float offX, float offY, int field), {
    return globalThis.rushRender2 ? globalThis.rushRender2.frame([ex, ey, ez], [fx, fy, fz], [ux, uy, uz], fovY, player, [aspect, offX, offY], field) | 0 : 0;
});
EM_JS(void, r2bridge_wheels, (const float *records, int count), {
    if (globalThis.rushRender2 && globalThis.rushRender2.wheels) globalThis.rushRender2.wheels(HEAPF32.subarray(Number(records) >> 2, (Number(records) >> 2) + count * 4), count);
});
EM_JS(void, r2bridge_game_frame, (void), { if (globalThis.rushRender2) globalThis.rushRender2.gameFrame(); });
#endif

static const float FT = 0.3048f;
static int r2stat_bad;   /* car calls whose transform was not finite */

void hle_render2_game_frame(void)
{
#ifdef __EMSCRIPTEN__
    r2bridge_game_frame();
#endif
}

int hle_render2_enabled(void)
{
#ifdef __EMSCRIPTEN__
    static int enabled = -1;
    if (enabled < 0) { const char *e = getenv("RUSH_RENDER"); enabled = e && !strcmp(e, "wgpu"); }
    return enabled && r2bridge_ready();
#else
    return 0;
#endif
}

static void m4_mul_cm(const float a[16], const float b[16], float out[16])
{
    float t[16];
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++)
            t[c * 4 + r] = a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] + a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
    memcpy(out, t, sizeof t);
}

static int m4_invert(const float m[16], float out[16])
{
    double inv[16], det;
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (fabs(det) < 1e-20) return 0;
    for (int i = 0; i < 16; i++) out[i] = (float)(inv[i] / det);
    return 1;
}

#ifdef __EMSCRIPTEN__
static float shift_factor(int sh)
{
    if (sh == 0) return 1;
    if (sh <= 10) return 1.0f / (float)(1 << sh);
    return (float)(1 << (16 - sh));
}

static void m4_point_cm(const float m[16], const float p[3], float out[3])
{
    float w = m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15];
    if (fabsf(w) < 1e-12f) w = 1;
    for (int k = 0; k < 3; k++) out[k] = (m[k] * p[0] + m[4 + k] * p[1] + m[8 + k] * p[2] + m[12 + k]) / w;
}

static void put32(unsigned char *p, uint32_t v) { memcpy(p, &v, 4); }

/* the colour the draw's combiner multiplies its texels by besides the shade (the game's light, which render2 does itself): the primitive
 * or environment colour where either cycle's C input is one (a car's tint: TEXEL0 x SHADE, then x PRIMITIVE), else white */
static void combiner_tint(const HleDraw *d, float out[3])
{
    unsigned c0 = (d->combW0 >> 15) & 31, c1 = d->combW0 & 31;
    out[0] = out[1] = out[2] = 1;
    for (int k = 0; k < 2; k++) {
        unsigned c = k ? c1 : c0;
        const uint8_t *col = c == 3 ? d->prim : c == 5 ? d->env : NULL;
        if (col) for (int i = 0; i < 3; i++) out[i] *= col[i] / 255.0f;
        if (k == 0 && c1 == c0) break;   /* one cycle: the same input twice */
    }
}

/* A wheel call's triangles as render2's mesh blob (render2.h render2_mesh): positions in the call's model space (frameToModel), welded
 * normals pointing away from the wheel's centre, uv from each draw's tile (the renderer's: st times the tile's shift, less uls / ult,
 * over the texture's size), one part per draw with its texture's RGBA8 texels. Returns the blob (malloc'd) and its triangle count. */
/* a car draw render2 leaves out: an additive glow or multiply pass, or an alpha-blended one whose texels have graded alpha (smoke, a
 * flame): render2 has no blended pass, and a cut-out of them is a white blot */
static int car_draw_skipped(const HleRenderer *r, const HleFrame *f, const HleDraw *d, int blended)
{
    HleDrawState st;
    hle_draw_state(r, d, 1, &st);
    if (st.blend >= 2) return 1;
    if (st.blend != 1 || blended) return 0;   /* a blended mesh (the sheen shell) keeps its graded alpha */
    for (uint32_t v = d->first; v < d->first + d->n && v < (uint32_t)f->nverts && !(d->geomBits & 0x10000u); v++)   /* fading by its vertices: an effect (the track's pass; G_FOG: the alpha is fog) */
        if (f->verts[(size_t)v * HLE_VERTEX_STRIDE + 39] < 250) return 1;
    int ti = d->texTile >= 0 && d->texTile < 8 ? d->tex[d->texTile] : -1;
    uint32_t bytes = 0;
    const uint8_t *px = ti >= 0 && ti < f->ntex ? hle_frame_pixels(f, ti, &bytes) : NULL;
    if (!px) return 0;
    uint32_t graded = 0, n = bytes / 4;
    for (uint32_t i = 0; i < n; i++) graded += px[i * 4 + 3] > 24 && px[i * 4 + 3] < 232;
    return graded * 5 > n;
}

static unsigned char *wheel_mesh(const HleRenderer *r, const HleFrame *f, const HleCall *call, const float frameToModel[16], int blended,
                                 int wheel, size_t *length, int *triangles)
{
    int nv = 0, nparts = 0;
    size_t pixelBytes = 0;
    /* each draw's image as the game's look samples it: the pack's (or resources') replacement for its key, else its texels
     * (hle_tex_image; a replacement covers the same uv) */
    enum { MAX_DRAWS = 256 };
    unsigned char *imgs[MAX_DRAWS];
    int iw[MAX_DRAWS], ih[MAX_DRAWS];
    memset(imgs, 0, sizeof imgs);
    for (int k = call->firstDraw; k < call->firstDraw + call->drawCount && k < f->ndraws && k - call->firstDraw < MAX_DRAWS; k++) {
        const HleDraw *d = &f->draws[k];
        if (d->kind != 0 || d->n < 3 || (uint64_t)d->first + d->n > (uint64_t)f->nverts || car_draw_skipped(r, f, d, blended)) continue;
        int ti = d->texTile >= 0 && d->texTile < 8 ? d->tex[d->texTile] : -1, j = k - call->firstDraw;
        iw[j] = ih[j] = 1;
        if (ti >= 0 && ti < f->ntex) imgs[j] = hle_tex_image((HleTexCache *)&r->textures, ti, f, &iw[j], &ih[j]);
        if (ti >= 0 && !imgs[j]) {   /* a texture with no texels this frame: no mesh yet (it is kept: one drawn in a fallback colour stayed so) */
            for (int q = 0; q < MAX_DRAWS; q++) free(imgs[q]);
            return NULL;
        }
        if (!imgs[j]) iw[j] = ih[j] = 1;
        nv += (int)(d->n / 3) * 3; nparts++; pixelBytes += (size_t)iw[j] * ih[j] * 4;
    }
    if (nv == 0) return NULL;
    size_t len = 12 + (size_t)nv * 32 + (size_t)nparts * 20 + pixelBytes;
    unsigned char *blob = malloc(len);
    float *pos = malloc(sizeof(float) * 3 * (size_t)nv), *nrm = calloc((size_t)nv * 3, sizeof(float));
    if (!blob || !pos || !nrm) { free(blob); free(pos); free(nrm); return NULL; }
    memcpy(blob, "R2MS", 4); put32(blob + 4, (uint32_t)nv); put32(blob + 8, (uint32_t)nparts);
    unsigned char *vb = blob + 12, *pb = vb + (size_t)nv * 32, *px = pb + (size_t)nparts * 20;
    int at = 0, part = 0;
    float centre[3] = { 0, 0, 0 };
    for (int k = call->firstDraw; k < call->firstDraw + call->drawCount && k < f->ndraws && k - call->firstDraw < MAX_DRAWS; k++) {
        const HleDraw *d = &f->draws[k];
        if (d->kind != 0 || d->n < 3 || (uint64_t)d->first + d->n > (uint64_t)f->nverts || car_draw_skipped(r, f, d, blended)) continue;
        int ti = d->texTile >= 0 && d->texTile < 8 ? d->tex[d->texTile] : -1, j = k - call->firstDraw;
        const uint8_t *texels = imgs[j];
        int w = 1, h = 1, clampS = 0, clampT = 0;
        float tint[3];
        combiner_tint(d, tint);
        if (texels) {
            w = iw[j]; h = ih[j];
            memcpy(px, texels, (size_t)w * h * 4);
            /* a wheel's texels as they are: its combiner tint is the game's light at its car (0.39 grey in the dark, sodium orange
             * under the lamps), which render2's fill gives the wheel from its car (r2_passes.c: a part takes its car's tint). Baked in
             * too, the tyres took it twice (near black), and every change of the light was a new set of texels: the part library
             * gathered a copy of the wheel per light it passed, drawn over each other */
            for (int i = 0; i < w * h && !wheel; i++)
                for (int c = 0; c < 3; c++) px[i * 4 + c] = (unsigned char)(px[i * 4 + c] * tint[c] + 0.5f);
        } else {
            texels = NULL;
            for (int c = 0; c < 3; c++) px[c] = (unsigned char)(255.0f * tint[c] + 0.5f);   /* untextured: the combiner's tint (white without one) */
            px[3] = 255;
        }
        const HleTile *t = &d->tiles[d->texTile >= 0 && d->texTile < 8 ? d->texTile : 0];
        clampS = (t->cms & 2) != 0 || t->masks == 0;
        clampT = (t->cmt & 2) != 0 || t->maskt == 0;
        float fs = shift_factor(t->shifts), ft = shift_factor(t->shiftt), us = (float)t->uls / 4, ut = (float)t->ult / 4;
        int first = at, count = (int)(d->n / 3) * 3;
        for (int v = 0; v < count; v++) {
            const uint8_t *src = f->verts + (size_t)(d->first + (uint32_t)v) * HLE_VERTEX_STRIDE;
            float st[2], world[3], p[3];
            memcpy(st, src + 16, 8); memcpy(world, src + 24, 12);
            m4_point_cm(frameToModel, world, p);
            memcpy(pos + 3 * at, p, 12);
            for (int c = 0; c < 3; c++) centre[c] += p[c] / (float)nv;
            /* the uv in the game's texel space (a replacement covers the same uv at its own size) */
            float ow = ti >= 0 ? (float)f->tex[ti].w : 1, oh = ti >= 0 ? (float)f->tex[ti].h : 1;
            float uv[2] = { texels ? (st[0] * fs - us + 0.5f) / ow : 0.5f, texels ? (st[1] * ft - ut + 0.5f) / oh : 0.5f };
            memcpy(vb + (size_t)at * 32 + 24, uv, 8);
            at++;
        }
        put32(pb + part * 20, (uint32_t)first); put32(pb + part * 20 + 4, (uint32_t)count); put32(pb + part * 20 + 8, (uint32_t)w);
        put32(pb + part * 20 + 12, (uint32_t)h); put32(pb + part * 20 + 16, (uint32_t)(clampS | clampT << 1));
        px += (size_t)w * h * 4;
        part++;
    }
    for (int j = 0; j < MAX_DRAWS; j++) free(imgs[j]);
    /* face normals (away from the wheel's centre), summed over the faces that share a position and lie within 60 degrees */
    float *face = malloc(sizeof(float) * 3 * (size_t)(nv / 3));
    for (int tri = 0; face && tri < nv / 3; tri++) {
        const float *a = pos + 9 * tri, *b = a + 3, *c = a + 6;
        float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
        float n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
        float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (l < 1e-12f) { face[3 * tri] = face[3 * tri + 1] = face[3 * tri + 2] = 0; continue; }
        float out[3] = { (a[0] + b[0] + c[0]) / 3 - centre[0], (a[1] + b[1] + c[1]) / 3 - centre[1], (a[2] + b[2] + c[2]) / 3 - centre[2] };
        float sign = n[0] * out[0] + n[1] * out[1] + n[2] * out[2] < 0 ? -1.0f : 1.0f;
        for (int k = 0; k < 3; k++) face[3 * tri + k] = n[k] / l * sign;
    }
    for (int v = 0; face && v < nv; v++) {
        const float *fv = face + 3 * (v / 3);
        float sum[3] = { 0, 0, 0 };
        for (int u = 0; u < nv; u++) {
            const float *p = pos + 3 * u, *q = pos + 3 * v, *fu = face + 3 * (u / 3);
            if (fabsf(p[0] - q[0]) + fabsf(p[1] - q[1]) + fabsf(p[2] - q[2]) > 1e-3f) continue;
            if (fu[0] * fv[0] + fu[1] * fv[1] + fu[2] * fv[2] < 0.5f) continue;
            for (int k = 0; k < 3; k++) sum[k] += fu[k];
        }
        float l = sqrtf(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
        for (int k = 0; k < 3; k++) nrm[3 * v + k] = l > 0 ? sum[k] / l : fv[k];
    }
    for (int v = 0; v < nv; v++) { memcpy(vb + (size_t)v * 32, pos + 3 * v, 12); memcpy(vb + (size_t)v * 32 + 12, nrm + 3 * v, 12); }
    free(face); free(pos); free(nrm);
    *length = len;
    *triangles = nv / 3;
    return blob;
}

/* ---- a car part's whole mesh, gathered over frames ----
 * A frame holds only the triangles the game kept: the ones facing the camera and on screen (game/render rdl_interp.c emit_tri culls
 * the back faces and the ones off screen, as the N64's microcode does). A spinning wheel shows a different half of its tyre from one
 * frame to the next, so one frame's triangles drew render2 a slab of a tyre. Each mesh (by key) keeps every triangle it has been seen
 * with, in its model space, and its parts' texels; render2 gets the mesh again whenever it grows, until it has not grown for a while. */
enum { PART_LIBS = 512, LIB_PARTS = 32, LIB_STABLE = 90 };
typedef struct { int w, h, clamp; unsigned char *px; float *tri; int ntri, cap; } LibPart;   /* tri: 3 x (pos 3, uv 2) per triangle */
typedef struct { char key[64]; LibPart part[LIB_PARTS]; int nparts, ntris, sent, quiet; } PartLib;
static PartLib *g_libs; static int g_nlibs;

static PartLib *part_lib(const char *key)
{
    if (!g_libs) g_libs = calloc(PART_LIBS, sizeof *g_libs);
    if (!g_libs) return NULL;
    for (int i = 0; i < g_nlibs; i++) if (!strcmp(g_libs[i].key, key)) return &g_libs[i];
    if (g_nlibs >= PART_LIBS) return NULL;
    PartLib *l = &g_libs[g_nlibs++];
    snprintf(l->key, sizeof l->key, "%s", key);
    return l;
}

static int same_tri(const float *a, const float *b)
{
    for (int r = 0; r < 3; r++) {   /* the same three corners, in any rotation */
        int ok = 1;
        for (int k = 0; k < 3 && ok; k++)
            for (int c = 0; c < 3 && ok; c++) ok = fabsf(a[5 * k + c] - b[5 * ((k + r) % 3) + c]) < 2e-3f;
        if (ok) return 1;
    }
    return 0;
}

/* this frame's mesh blob (wheel_mesh's) into the library; 1 when the library grew */
static int part_lib_merge(PartLib *l, const unsigned char *blob)
{
    uint32_t nv, np;
    memcpy(&nv, blob + 4, 4); memcpy(&np, blob + 8, 4);
    const unsigned char *vb = blob + 12, *pb = vb + (size_t)nv * 32, *px = pb + (size_t)np * 20;
    int grew = 0;
    for (uint32_t p = 0; p < np; p++) {
        uint32_t first, count, w, h, clamp;
        memcpy(&first, pb + p * 20, 4); memcpy(&count, pb + p * 20 + 4, 4); memcpy(&w, pb + p * 20 + 8, 4); memcpy(&h, pb + p * 20 + 12, 4);
        memcpy(&clamp, pb + p * 20 + 16, 4);
        size_t bytes = (size_t)w * h * 4;
        LibPart *lp = NULL;
        for (int q = 0; q < l->nparts; q++)
            if (l->part[q].w == (int)w && l->part[q].h == (int)h && l->part[q].clamp == (int)clamp && !memcmp(l->part[q].px, px, bytes)) { lp = &l->part[q]; break; }
        if (!lp && l->nparts < LIB_PARTS) {
            lp = &l->part[l->nparts];
            memset(lp, 0, sizeof *lp);
            lp->w = (int)w; lp->h = (int)h; lp->clamp = (int)clamp;
            lp->px = malloc(bytes);
            if (lp->px) { memcpy(lp->px, px, bytes); l->nparts++; } else lp = NULL;
        }
        px += bytes;
        if (!lp) continue;
        for (uint32_t t = 0; t + 2 < count; t += 3) {
            float tri[15];
            for (int k = 0; k < 3; k++) { memcpy(tri + 5 * k, vb + (size_t)(first + t + k) * 32, 12); memcpy(tri + 5 * k + 3, vb + (size_t)(first + t + k) * 32 + 24, 8); }
            int dup = 0;
            for (int u = 0; u < lp->ntri && !dup; u++) dup = same_tri(lp->tri + 15 * u, tri);
            if (dup) continue;
            if (lp->ntri >= lp->cap) {
                int cap = lp->cap ? lp->cap * 2 : 64;
                float *nt = realloc(lp->tri, sizeof(float) * 15 * (size_t)cap);
                if (!nt) continue;
                lp->tri = nt; lp->cap = cap;
            }
            memcpy(lp->tri + 15 * lp->ntri++, tri, sizeof tri);
            l->ntris++;
            grew = 1;
        }
    }
    return grew;
}

/* the library as a mesh blob (render2.h render2_mesh), normals welded away from the centre as wheel_mesh makes them */
static unsigned char *part_lib_blob(const PartLib *l, size_t *length)
{
    int nv = 3 * l->ntris;
    size_t pixelBytes = 0;
    for (int q = 0; q < l->nparts; q++) pixelBytes += (size_t)l->part[q].w * l->part[q].h * 4;
    size_t len = 12 + (size_t)nv * 32 + (size_t)l->nparts * 20 + pixelBytes;
    unsigned char *blob = malloc(len);
    float *pos = malloc(sizeof(float) * 3 * (size_t)nv + 1), *face = malloc(sizeof(float) * (size_t)nv + 1);
    if (!blob || !pos || !face || nv == 0) { free(blob); free(pos); free(face); return NULL; }
    memcpy(blob, "R2MS", 4); put32(blob + 4, (uint32_t)nv); put32(blob + 8, (uint32_t)l->nparts);
    unsigned char *vb = blob + 12, *pb = vb + (size_t)nv * 32, *px = pb + (size_t)l->nparts * 20;
    float centre[3] = { 0, 0, 0 };
    int at = 0;
    for (int q = 0; q < l->nparts; q++) {
        const LibPart *lp = &l->part[q];
        put32(pb + q * 20, (uint32_t)at); put32(pb + q * 20 + 4, (uint32_t)(3 * lp->ntri)); put32(pb + q * 20 + 8, (uint32_t)lp->w);
        put32(pb + q * 20 + 12, (uint32_t)lp->h); put32(pb + q * 20 + 16, (uint32_t)lp->clamp);
        memcpy(px, lp->px, (size_t)lp->w * lp->h * 4);
        px += (size_t)lp->w * lp->h * 4;
        for (int u = 0; u < 3 * lp->ntri; u++, at++) {
            memcpy(pos + 3 * at, lp->tri + 5 * u, 12);
            memcpy(vb + (size_t)at * 32 + 24, lp->tri + 5 * u + 3, 8);
            for (int c = 0; c < 3; c++) centre[c] += lp->tri[5 * u + c] / (float)nv;
        }
    }
    for (int tri = 0; tri < nv / 3; tri++) {
        const float *a = pos + 9 * tri, *b = a + 3, *c = a + 6;
        float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
        float n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
        float ln = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        float out[3] = { (a[0] + b[0] + c[0]) / 3 - centre[0], (a[1] + b[1] + c[1]) / 3 - centre[1], (a[2] + b[2] + c[2]) / 3 - centre[2] };
        float sign = n[0] * out[0] + n[1] * out[1] + n[2] * out[2] < 0 ? -1.0f : 1.0f;
        for (int k = 0; k < 3; k++) face[3 * tri + k] = ln > 1e-12f ? n[k] / ln * sign : 0;
    }
    for (int v = 0; v < nv; v++) {
        const float *fv = face + 3 * (v / 3), *q = pos + 3 * v;
        float sum[3] = { 0, 0, 0 };
        for (int u = 0; u < nv; u++) {
            const float *pu = pos + 3 * u, *fu = face + 3 * (u / 3);
            if (fabsf(pu[0] - q[0]) + fabsf(pu[1] - q[1]) + fabsf(pu[2] - q[2]) > 1e-3f) continue;
            if (fu[0] * fv[0] + fu[1] * fv[1] + fu[2] * fv[2] < 0.5f) continue;
            for (int k = 0; k < 3; k++) sum[k] += fu[k];
        }
        float ln = sqrtf(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]), nrm[3];
        for (int k = 0; k < 3; k++) nrm[k] = ln > 0 ? sum[k] / ln : fv[k];
        memcpy(vb + (size_t)v * 32, q, 12); memcpy(vb + (size_t)v * 32 + 12, nrm, 12);
    }
    free(pos); free(face);
    *length = len;
    return blob;
}
#endif

#ifdef __EMSCRIPTEN__
/* ---- the game's own track through render2 ----
 * Every scene draw of the frame after the sky and backdrop (the draws before the first depth-writing one: render2 has its own sky), less
 * the cars and the draws the look hides (the rebuilt stretch's trees, blob shadows): its triangles (sceneVerts: the stretch's own N64
 * triangles collapsed to nothing, the vista's buildings too) into glTF space, its texture's uv (the renderer's tile mapping, with the
 * tile's wrap, mirror and clamp per axis), the vertex shade (the game's baked light) and the draw's kind: opaque, cut-out (alpha
 * blended or alpha compared: tested at half), a decal; additive glows and soft-alpha smoke drawn blended after the opaque (render2's
 * r2_track_draw_blended); multiply passes (the blob shadows) left out.
 * Textures go to render2 once, by key. Record per vertex: 10 f32 (position, uv, rgba shade 0..1, wrap flags); per batch: 4 i32 (first
 * vertex, count, texture id, kind: 1 cut-out, 2 decal, 16 additive, 32 soft alpha, 64 an effect: never a surface a wheel stands on). */
enum { TRACK_TEX_SLOTS = 8192 };
static struct { uint64_t key[TRACK_TEX_SLOTS]; int id[TRACK_TEX_SLOTS]; int used[TRACK_TEX_SLOTS]; unsigned char soft[TRACK_TEX_SLOTS], mat[TRACK_TEX_SLOTS], mean[TRACK_TEX_SLOTS][3], level[TRACK_TEX_SLOTS], hot[TRACK_TEX_SLOTS], bright[TRACK_TEX_SLOTS], hotCol[TRACK_TEX_SLOTS][3]; float hotUV[TRACK_TEX_SLOTS][2]; } g_trackTex;
static float g_glowLights[256][6]; static int g_nglowLights;
static float *g_trackVerts; static int g_trackVertCap;
static int32_t *g_trackBatches; static int g_trackBatchCap;

EM_JS(int, r2bridge_track_texture, (int w, int h, const unsigned char *rgba), {
    return globalThis.rushRender2 ? globalThis.rushRender2.trackTexture(w, h, HEAPU8.subarray(Number(rgba), Number(rgba) + w * h * 4)) | 0 : -1;
});
EM_JS(void, r2bridge_track_lights, (const float *records, int count), {
    if (globalThis.rushRender2 && globalThis.rushRender2.trackLights) globalThis.rushRender2.trackLights(HEAPF32.subarray(Number(records) >> 2, (Number(records) >> 2) + count * 6), count);
});
EM_JS(void, r2bridge_track, (const float *verts, int nverts, const int *batches, int nbatches), {
    if (globalThis.rushRender2)
        globalThis.rushRender2.track(HEAPF32.subarray(Number(verts) >> 2, (Number(verts) >> 2) + nverts * 10), nverts,
                                     HEAP32.subarray(Number(batches) >> 2, (Number(batches) >> 2) + nbatches * 4), nbatches);
});

/* a texture's id in render2 (-1: none); *soft: its alpha is graded (smoke, glows), not a cut-out's 0 / 1; *mat: the look's surface class
 * from the game's own texels (hle_material.c): 0 plain, 1 road, 2 + 15 x strength emissive */
static int track_texture(const HleRenderer *r, const HleFrame *f, int ti, int *soft, int *mat, const unsigned char **mean, int *slot)
{
    static const unsigned char white[3] = { 255, 255, 255 };
    *soft = 0; *mat = 0; *mean = white; *slot = -1;
    if (ti < 0 || ti >= f->ntex) return -1;
    uint64_t key = f->tex[ti].key;
    uint32_t k = (uint32_t)(key ^ (key >> 29) ^ (key >> 41)) & (TRACK_TEX_SLOTS - 1);
    for (int n = 0; n < TRACK_TEX_SLOTS && g_trackTex.used[k]; n++, k = (k + 1) & (TRACK_TEX_SLOTS - 1))
        if (g_trackTex.key[k] == key) { *soft = g_trackTex.soft[k]; *mat = g_trackTex.mat[k]; *mean = g_trackTex.mean[k]; *slot = (int)k; return g_trackTex.id[k]; }
    if (g_trackTex.used[k]) return -1;   /* the table is full */
    /* the texture the game's look samples: the pack's (or resources') replacement for the key, else the frame's texels (hle_tex_image;
     * a replacement is sampled in the original texel space, so the uv stays the same) */
    int w = 0, h = 0;
    unsigned char *px = hle_tex_image((HleTexCache *)&r->textures, ti, f, &w, &h);
    if (!px) return -1;   /* no texels this frame: untextured, tried again later */
    int id = r2bridge_track_texture(w, h, px);
    uint32_t graded = 0, n = (uint32_t)(w * h);
    double sum[4] = { 0, 0, 0, 0 };   /* the texels' mean colour, by alpha (a glow's light colour) */
    for (uint32_t i = 0; i < n; i++) {
        graded += px[i * 4 + 3] > 24 && px[i * 4 + 3] < 232;
        double a = px[i * 4 + 3] / 255.0;
        for (int c = 0; c < 3; c++) sum[c] += px[i * 4 + c] * a;
        sum[3] += a;
    }
    for (int c = 0; c < 3; c++) g_trackTex.mean[k][c] = (unsigned char)(sum[3] > 0 ? sum[c] / sum[3] + 0.5 : 255);
    /* a lamp in a dark texture (a street lamp's head on its pole strip): its brightest texels when they are few and the texture is dark
     * (mean of the texels' brightest channel under 0.45, hot texels over 0.8 at most 15 %); their place (uv) and colour make a light */
    {
        double lvl = 0, opaque = 0, maxL = 0;
        for (uint32_t i = 0; i < n; i++) {
            if (px[i * 4 + 3] < 128) continue;
            int mx = px[i * 4] > px[i * 4 + 1] ? px[i * 4] : px[i * 4 + 1]; if (px[i * 4 + 2] > mx) mx = px[i * 4 + 2];
            lvl += mx / 255.0; opaque++;
            double L = 0.3 * px[i * 4] + 0.6 * px[i * 4 + 1] + 0.1 * px[i * 4 + 2];
            if (mx > 204 && L > maxL) maxL = L;
        }
        lvl = opaque > 0 ? lvl / opaque : 1;
        double nbright = 0;
        for (uint32_t i = 0; i < n; i++)
            nbright += px[i * 4 + 3] >= 128 && (px[i * 4] > 216 || px[i * 4 + 1] > 216 || px[i * 4 + 2] > 216);
        g_trackTex.bright[k] = opaque > 0 && nbright >= 0.02 * opaque;   /* a lit head, a white band: a lamp post's texture can light */
        g_trackTex.level[k] = (unsigned char)fmin(255.0, lvl * 255.0 + 0.5);
        double hu = 0, hv = 0, hc[3] = { 0, 0, 0 }, hn = 0, hotAll = 0;
        for (uint32_t i = 0; i < n && maxL > 0; i++) {
            if (px[i * 4 + 3] < 128) continue;
            int mx = px[i * 4] > px[i * 4 + 1] ? px[i * 4] : px[i * 4 + 1]; if (px[i * 4 + 2] > mx) mx = px[i * 4 + 2];
            if (mx <= 204) continue;
            hotAll++;
            double L = 0.3 * px[i * 4] + 0.6 * px[i * 4 + 1] + 0.1 * px[i * 4 + 2];
            if (L < 0.9 * maxL) continue;
            hu += (i % (uint32_t)w + 0.5) / w; hv += (i / (uint32_t)w + 0.5) / h; hn++;
            for (int c = 0; c < 3; c++) hc[c] += px[i * 4 + c];
        }
        g_trackTex.hot[k] = lvl < 0.45 && hn > 0 && hotAll <= 0.15 * opaque && hotAll >= 0.003 * opaque;
        if (hn > 0) { g_trackTex.hotUV[k][0] = (float)(hu / hn); g_trackTex.hotUV[k][1] = (float)(hv / hn); for (int c = 0; c < 3; c++) g_trackTex.hotCol[k][c] = (unsigned char)(hc[c] / hn); }
    }
    g_trackTex.used[k] = 1; g_trackTex.key[k] = key; g_trackTex.id[k] = id; g_trackTex.soft[k] = graded * 5 > n;   /* over a fifth graded */
    uint32_t nb = 0;
    const uint8_t *own = hle_frame_pixels(f, ti, &nb);
    const int ow = f->tex[ti].w, oh = f->tex[ti].h;
    /* from the game's own texels (as the GL look classifies), else the replacement's */
    const int haveOwn = own && ow > 0 && oh > 0 && nb >= (uint32_t)ow * (uint32_t)oh * 4u;
    float m = hle_material_classify(key, haveOwn ? own : px, haveOwn ? ow : w, haveOwn ? oh : h);
    free(px);
    if (getenv("RUSH_RENDER2_TRACE")) fprintf(stderr, "[render2] track texture %016llx: class %.2f (%s texels)\n", (unsigned long long)key, m, haveOwn ? "own" : "replacement");
    g_trackTex.mat[k] = (unsigned char)(m >= HLE_MATERIAL_EMISSIVE ? 2 + (int)lroundf(fminf(m - HLE_MATERIAL_EMISSIVE, 1.0f) * 15.0f) : m >= HLE_MATERIAL_ROAD ? 1 : 0);
    *soft = g_trackTex.soft[k]; *mat = g_trackTex.mat[k]; *mean = g_trackTex.mean[k]; *slot = (int)k;
    return id;
}

static uint64_t key_of(const HleFrame *f, int ti) { return ti >= 0 && ti < f->ntex ? f->tex[ti].key : 0; }

/* a blended draw that fades by its vertices' alpha (a fireball, a puff of smoke): any vertex under 250 */
static int draw_fades(const HleFrame *f, const HleDraw *d)
{
    if (d->geomBits & 0x10000u) return 0;   /* G_FOG: the vertex alpha is the fog amount */
    for (uint32_t v = d->first; v < d->first + d->n && v < (uint32_t)f->nverts; v++)
        if (f->verts[(size_t)v * HLE_VERTEX_STRIDE + 39] < 250) return 1;
    return 0;
}

/* a texture whose alpha is graded (over a fifth of its texels between 24 and 232): smoke, glows */
static int texture_soft(const HleFrame *f, int ti)
{
    uint32_t bytes = 0;
    const uint8_t *px = ti >= 0 && ti < f->ntex ? hle_frame_pixels(f, ti, &bytes) : NULL;
    if (!px) return 0;
    uint32_t graded = 0, n = bytes / 4;
    for (uint32_t i = 0; i < n; i++) graded += px[i * 4 + 3] > 24 && px[i * 4 + 3] < 232;
    return graded * 5 > n;
}

/* a draw of one of the game's effects or pickups, by its object's name: 2 its sparks (SPARK..), 1 smoke, fire, a rocket's flame, an
 * explosion, a glow, a coin; 0 anything else (the track, its scenery and props) */
static int effect_object(const HleFrame *f, const HleDraw *d)
{
    static const char *const effects[] = { "SMOKE", "EXP_", "FIRE", "NEXPLOSION", "ROKTFLAME", "COIN_GLOW", "GOLDCOIN", "SILVERCOIN", "BCOIN" };
    if (d->call < 0 || d->call >= f->ncalls) return 0;
    int o = f->calls[d->call].objectIndex;
    if (o < 0 || o >= f->nobjs) return 0;
    const char *n = f->objects[o].name;
    if (!strncmp(n, "SPARK", 5)) return 2;
    for (size_t k = 0; k < sizeof effects / sizeof effects[0]; k++) if (!strncmp(n, effects[k], strlen(effects[k]))) return 1;
    return 0;
}

static void send_track(const HleRenderer *r, const HleFrame *f, const uint8_t *verts, const uint8_t *allVerts, const unsigned char *scene,
                       const unsigned char *hidden, const unsigned char *carCall, float sx, float s, const float eye[3])
{
    int split = f->ndraws, nv = 0, nb = 0;
    /* RUSH_RENDER2_KEEP (a diagnostic bit mask): 1 the draws before the first depth-writing one, 2 the draws the look hides, 4 multiply */
    static int keep = -1;
    if (keep < 0) { const char *e = getenv("RUSH_RENDER2_KEEP"); keep = e ? atoi(e) : 0; }
    for (int i = 0; i < f->ndraws && !(keep & 1); i++) {
        const HleDraw *d = &f->draws[i];
        if (!scene[i] || d->kind != 0 || (d->call >= 0 && d->call < f->ncalls && carCall[d->call])) continue;
        HleDrawState st;
        hle_draw_state(r, d, 1, &st);
        if (st.zupd) { split = i; break; }
    }
    if (keep & 1) split = 0;
    g_nglowLights = 0;
    for (int pass = 0; pass < 2; pass++) {
        nv = nb = 0;
        for (int i = split; i < f->ndraws; i++) {
            const HleDraw *d = &f->draws[i];
            if (!scene[i] || (hidden[i] && !(keep & 2)) || d->kind != 0 || d->n < 3 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
            HleDrawState st;
            hle_draw_state(r, d, 1, &st);
            if (st.blend == 3 && !(keep & 4)) continue;   /* multiply (the blob shadows: render2 has its own) */
            int ti = d->texTile >= 0 && d->texTile < 8 ? d->tex[d->texTile] : -1;
            int fading = st.blend == 1 && draw_fades(f, d);
            /* a car's own draws are its meshes, but for its effects: a crash's fireball, its smoke, a flame (blended: they change every
             * frame, so they go with the track's per-frame draws) */
            int carDraw = d->call >= 0 && d->call < f->ncalls && carCall[d->call];
            if (carDraw && st.blend != 2 && !fading && !(st.blend == 1 && texture_soft(f, ti))) continue;
            int count = (int)(d->n / 3) * 3;
            if (pass == 0) { nv += count; nb++; continue; }
            int soft = 0, mat = 0;
            const unsigned char *texMean;
            int slot = -1;
            int tex = track_texture(r, f, ti, &soft, &mat, &texMean, &slot);
            if (ti >= 0 && tex < 0) {
                /* its texture has no texels this frame (nor a replacement): left out, tried again next frame. Drawn in its primitive colour
                 * it came out as magenta patches and a green line across the screen */
                static uint64_t warned[64];
                static int nwarned;
                uint64_t key = ti < f->ntex ? f->tex[ti].key : 0;
                int seen = 0;
                for (int k = 0; k < nwarned; k++) seen |= warned[k] == key;
                if (!seen && nwarned < 64) { warned[nwarned++] = key; fprintf(stderr, "[render2] track texture %016llx (%dx%d) has no texels: its draws left out\n", (unsigned long long)key, ti < f->ntex ? f->tex[ti].w : 0, ti < f->ntex ? f->tex[ti].h : 0); }
                continue;
            }
            /* additive glows; smoke, soft glows, fades, and an alpha-blended draw that writes no depth (an effect: the sparks and dust of a car
             * scraping a wall; drawn as a cut-out they were big opaque shapes): blended, as the game draws them */
            int blendKind = st.blend == 2 ? 16 : st.blend == 1 && (soft || fading || !st.zupd) ? 32 : 0;
            /* the game's effects and pickups (effect_object): never a surface a wheel stands on. Its sparks: the game draws them as a
             * texture-edge cut-out (opaque, coverage from the texel's alpha: dots of light); render2 adds them, by the texel's alpha
             * (as a cut-out they came out a solid glowing slab, the texture's colour under its clear texels) */
            const int effect = effect_object(f, d);
            if (effect == 2) blendKind = 16;
            const HleTile *t = &d->tiles[d->texTile >= 0 && d->texTile < 8 ? d->texTile : 0];
            float fs = shift_factor(t->shifts), ft = shift_factor(t->shiftt), us = (float)t->uls / 4, ut = (float)t->ult / 4;
            float w = tex >= 0 ? (float)f->tex[ti].w : 1, h = tex >= 0 ? (float)f->tex[ti].h : 1;
            int clampS = (t->cms & 2) != 0 || t->masks == 0, clampT = (t->cmt & 2) != 0 || t->maskt == 0;
            int mirrorS = !clampS && (t->cms & 1), mirrorT = !clampT && (t->cmt & 1);
            int forestShape = 0;
            const int forest = hle_forest_kind(f, d, &forestShape) != HLE_FOREST_NONE;   /* the game's tree cards and forest-wall strips */
            const int level = slot >= 0 ? g_trackTex.level[slot] >> 4 : 15;          /* the texture's mean brightness, 0..15 */
            /* bits: 0-3 wrap, 4-8 the surface class, 9-12 the texture's mean brightness, 13 foliage (scene.wgsl) */
            float wrap = (float)(mirrorS | mirrorT << 1 | clampS << 2 | clampT << 3 | mat << 4 | level << 9 | forest << 13);
            float tint[3];
            combiner_tint(d, tint);
            int first = nv;
            const int fogged = (d->geomBits & 0x10000u) != 0;   /* G_FOG */
            /* the effects (blended: a crash's fireball, smoke, glows) from all the frame's vertices: the stretch's hiding collapses
             * the N64 triangles inside its corridor, effects included */
            const uint8_t *vsrc = blendKind && allVerts ? allVerts : verts;
            for (int v = 0; v < count; v++) {
                const uint8_t *src = vsrc + (size_t)(d->first + (uint32_t)v) * HLE_VERTEX_STRIDE;
                float st2[2], p[3];
                memcpy(st2, src + 16, 8); memcpy(p, src + 24, 12);
                float *o = g_trackVerts + (size_t)nv * 10;
                o[0] = sx * p[0] + eye[0]; o[1] = s * p[1] + eye[1]; o[2] = s * p[2] + eye[2];
                o[3] = tex >= 0 ? (st2[0] * fs - us + 0.5f) / w : 0.5f; o[4] = tex >= 0 ? (st2[1] * ft - ut + 0.5f) / h : 0.5f;
                for (int c = 0; c < 4; c++) o[5 + c] = src[36 + c] / 255.0f;
                for (int c = 0; c < 3; c++) o[5 + c] *= tint[c];   /* untextured: the shade times the combiner's tint */
                if (fogged) o[8] = 1.0f;   /* a fogged draw's shade alpha is its fog amount, not an alpha (it cut lamp posts, fences, trees) */
                o[9] = wrap;
                nv++;
            }
            /* a glow of the track (additive: a lamp head's flare, a light's halo): a point light at its middle, of its colour (the
             * texture's mean times the shade); glows within 1.5 m are one lamp */
            if (getenv("RUSH_RENDER2_DRAWS") && !carDraw) {
                float c[3] = { 0, 0, 0 }, ext = 0;
                for (int v = first; v < nv; v++) for (int k = 0; k < 3; k++) c[k] += g_trackVerts[(size_t)v * 10 + k] / (float)count;
                for (int v = first; v < nv; v++) { float dx = g_trackVerts[(size_t)v * 10] - c[0], dy = g_trackVerts[(size_t)v * 10 + 1] - c[1], dz = g_trackVerts[(size_t)v * 10 + 2] - c[2]; ext = fmaxf(ext, sqrtf(dx * dx + dy * dy + dz * dz)); }
                float dx = c[0] - eye[0], dz = c[2] - eye[2];
                if (dx * dx + dz * dz < 60.0f * 60.0f && ext < 14.0f && c[1] > eye[1] + 1.0f)
                    fprintf(stderr, "[render2] s%u draw %d: tex %016llx %dx%d class %d blend %d omL %08x geom %08x extent %.2f at %.1f %.1f %.1f mean %d %d %d shade %.2f %.2f %.2f\n", (unsigned)f->serial, i,
                            (unsigned long long)(ti >= 0 && ti < f->ntex ? f->tex[ti].key : 0), ti >= 0 ? f->tex[ti].w : 0, ti >= 0 ? f->tex[ti].h : 0, mat, st.blend, d->omL, d->geomBits, ext, c[0], c[1], c[2],
                            texMean[0], texMean[1], texMean[2], g_trackVerts[(size_t)first * 10 + 5], g_trackVerts[(size_t)first * 10 + 6], g_trackVerts[(size_t)first * 10 + 7]);
            }
            /* a lamp post: a tall thin upright draw (over 5 m high, under 1.2 m across; not a tree): a light at its head (its lit head is often a
             * draw of its own) */
            if (slot >= 0 && !forest && !carDraw && blendKind == 0 && g_nglowLights < 256) {
                float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
                for (int q = first; q < nv; q++) for (int k = 0; k < 3; k++) { lo[k] = fminf(lo[k], g_trackVerts[(size_t)q * 10 + k]); hi[k] = fmaxf(hi[k], g_trackVerts[(size_t)q * 10 + k]); }
                float across = fmaxf(hi[0] - lo[0], hi[2] - lo[2]);
                if (getenv("RUSH_RENDER2_POSTS") && hi[1] - lo[1] > 2.0f && across < 4.0f) {
                    float dx = (lo[0] + hi[0]) * 0.5f - eye[0], dz = (lo[2] + hi[2]) * 0.5f - eye[2];
                    if (dx * dx + dz * dz < 50.0f * 50.0f) fprintf(stderr, "[render2] post? bright %d %016llx %.1f m high, %.2f across, at %.1f %.1f %.1f, %d verts\n", g_trackTex.bright[slot], (unsigned long long)key_of(f, ti), hi[1] - lo[1], across, (lo[0] + hi[0]) * 0.5f, hi[1], (lo[2] + hi[2]) * 0.5f, count);
                }
                if (hi[1] - lo[1] > 5.0f && across < 1.2f) {
                    float p[3] = { (lo[0] + hi[0]) * 0.5f, hi[1] - 0.6f, (lo[2] + hi[2]) * 0.5f };
                    int merged = 0;
                    for (int g = 0; g < g_nglowLights && !merged; g++) {
                        float dx = g_glowLights[g][0] - p[0], dy = g_glowLights[g][1] - p[1], dz = g_glowLights[g][2] - p[2];
                        merged = dx * dx + dy * dy + dz * dz < 2.5f * 2.5f;
                    }
                    if (!merged) {
                        float *L = g_glowLights[g_nglowLights++];
                        const float lamp[3] = { 1.0f, 0.78f, 0.52f };   /* a warm white street lamp */
                        for (int k = 0; k < 3; k++) { L[k] = p[k]; L[3 + k] = 30.0f * lamp[k]; }
                        if (getenv("RUSH_RENDER2_TRACE") && f->serial % 30 == 0)
                            fprintf(stderr, "[render2] post light at %.1f %.1f %.1f (eye %.1f %.1f %.1f) from %016llx, %.1f m high\n", p[0], p[1], p[2], eye[0], eye[1], eye[2], (unsigned long long)key_of(f, ti), hi[1] - lo[1]);
                    }
                }
            }
            /* a lamp in the texture (its hot spot, track_texture): a light where the draw's triangles put that uv, warm white */
            if (slot >= 0 && g_trackTex.hot[slot] && !carDraw && blendKind == 0 && g_nglowLights < 256) {
                const float hu = g_trackTex.hotUV[slot][0], hv = g_trackTex.hotUV[slot][1];
                for (int v = first; v + 2 < nv; v += 3) {
                    const float *A = g_trackVerts + (size_t)v * 10, *B = A + 10, *C = A + 20;
                    /* uv wraps: the triangle's uv against the hot spot's, both in the same whole texture period as A's */
                    float ox = floorf(A[3]), oy = floorf(A[4]);
                    float px2 = hu + ox, py2 = hv + oy;
                    float x0 = A[3], y0 = A[4], x1 = B[3], y1 = B[4], x2 = C[3], y2 = C[4];
                    float den = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2);
                    if (fabsf(den) < 1e-9f) continue;
                    float l0 = ((y1 - y2) * (px2 - x2) + (x2 - x1) * (py2 - y2)) / den, l1 = ((y2 - y0) * (px2 - x2) + (x0 - x2) * (py2 - y2)) / den, l2 = 1 - l0 - l1;
                    if (l0 < -0.01f || l1 < -0.01f || l2 < -0.01f) continue;
                    {   /* a lamp stands on a pole: a ground triangle's bright texels are paint (a road line, a kerb), not a lamp */
                        float e1[3] = { B[0] - A[0], B[1] - A[1], B[2] - A[2] }, e2[3] = { C[0] - A[0], C[1] - A[1], C[2] - A[2] };
                        float nx = e1[1] * e2[2] - e1[2] * e2[1], ny = e1[2] * e2[0] - e1[0] * e2[2], nz = e1[0] * e2[1] - e1[1] * e2[0];
                        float nl = sqrtf(nx * nx + ny * ny + nz * nz);
                        /* (a lamp head's underside is level too: one above the eye is a lamp) */
                        float py = A[1] * l0 + B[1] * l1 + C[1] * l2;
                        if (nl <= 0 || (fabsf(ny) / nl > 0.5f && py < eye[1] + 2.0f)) break;
                    }
                    float p[3];
                    for (int k = 0; k < 3; k++) p[k] = A[k] * l0 + B[k] * l1 + C[k] * l2;
                    int merged = 0;
                    for (int g = 0; g < g_nglowLights && !merged; g++) {
                        float dx = g_glowLights[g][0] - p[0], dy = g_glowLights[g][1] - p[1], dz = g_glowLights[g][2] - p[2];
                        merged = dx * dx + dy * dy + dz * dz < 2.0f * 2.0f;
                    }
                    if (!merged) {
                        float *L = g_glowLights[g_nglowLights++];
                        const float sodium[3] = { 1.0f, 0.72f, 0.42f };
                        float col[3], pk = 0;
                        for (int k = 0; k < 3; k++) { col[k] = powf(g_trackTex.hotCol[slot][k] / 255.0f, 2.2f); pk = fmaxf(pk, col[k]); }
                        for (int k = 0; k < 3; k++) { L[k] = p[k]; L[3 + k] = 30.0f * (0.5f * col[k] / fmaxf(pk, 1e-3f) + 0.5f * sodium[k]); }
                        /* the lamp's light hangs at the head: a tall pole strip's hot band is its lit glass partway up, its head at the top */
                        float top = -1e30f, bottom = 1e30f;
                        for (int q = first; q < nv; q++) { top = fmaxf(top, g_trackVerts[(size_t)q * 10 + 1]); bottom = fminf(bottom, g_trackVerts[(size_t)q * 10 + 1]); }
                        L[1] = top - bottom > 4.0f ? top - 0.6f : p[1] - 0.3f;
                        if (getenv("RUSH_RENDER2_TRACE") && f->serial % 30 == 0)
                            fprintf(stderr, "[render2] lamp light at %.1f %.1f %.1f (eye %.1f %.1f %.1f) from %016llx\n", p[0], p[1], p[2], eye[0], eye[1], eye[2], (unsigned long long)key_of(f, ti));
                    }
                    break;
                }
            }
            if ((blendKind == 16 || mat >= 2) && !carDraw && effect != 2 && count >= 3) {   /* (the sparks light nothing, as in the game) */
                float c[3] = { 0, 0, 0 }, col[3] = { 0, 0, 0 }, extent = 0;
                for (int v = first; v < nv; v++)
                    for (int k = 0; k < 3; k++) { c[k] += g_trackVerts[(size_t)v * 10 + k] / (float)count; col[k] += g_trackVerts[(size_t)v * 10 + 5 + k] / (float)count; }
                for (int v = first; v < nv; v++) {
                    float dx = g_trackVerts[(size_t)v * 10] - c[0], dy = g_trackVerts[(size_t)v * 10 + 1] - c[1], dz = g_trackVerts[(size_t)v * 10 + 2] - c[2];
                    extent = fmaxf(extent, sqrtf(dx * dx + dy * dy + dz * dz));
                }
                /* an emissive texture's draw is a lamp when it is small (a lamp head, a lit pole band; not a window wall, not a sign) */
                if (blendKind != 16 && extent > 2.5f) goto no_light;
                float lin[3], peak = 0;
                for (int k = 0; k < 3; k++) { lin[k] = powf(fminf(col[k] * texMean[k] / 255.0f, 1.0f), 2.2f); peak = fmaxf(peak, lin[k]); }
                int merged = 0;
                for (int g = 0; g < g_nglowLights && !merged; g++) {
                    float dx = g_glowLights[g][0] - c[0], dy = g_glowLights[g][1] - c[1], dz = g_glowLights[g][2] - c[2];
                    merged = dx * dx + dy * dy + dz * dz < 1.5f * 1.5f;
                }
                if (getenv("RUSH_RENDER2_TRACE") && f->serial % 30 == 0)
                    fprintf(stderr, "[render2] light source: tex %016llx class %d blend %d extent %.2f at %.1f %.1f %.1f (eye %.1f %.1f %.1f) colour %.2f %.2f %.2f%s\n",
                            (unsigned long long)(ti >= 0 && ti < f->ntex ? f->tex[ti].key : 0), mat, blendKind, extent, c[0], c[1], c[2], eye[0], eye[1], eye[2],
                            lin[0], lin[1], lin[2], merged ? " (merged)" : "");
                if (!merged && peak > 0.02f && g_nglowLights < 256) {
                    float *L = g_glowLights[g_nglowLights++];
                    for (int k = 0; k < 3; k++) { L[k] = c[k]; L[3 + k] = 30.0f * lin[k] / peak * fminf(1.0f, peak * 3.0f); }
                }
            }
        no_light:;
            int32_t *b = g_trackBatches + (size_t)nb * 4;
            b[0] = first; b[1] = count; b[2] = tex; b[3] = blendKind ? blendKind : (st.blend == 1 || (d->omL & 3) != 0 || forest ? 1 : 0) | (st.decal ? 2 : 0);   /* cut out: alpha blended, or alpha compared (a road line's stripe, a fence) */
            if (effect) b[3] |= 64;
            nb++;
        }
        if (pass == 0) {
            if (nv > g_trackVertCap) { free(g_trackVerts); g_trackVertCap = nv + nv / 2; g_trackVerts = malloc(sizeof(float) * 10 * (size_t)g_trackVertCap); }
            if (nb > g_trackBatchCap) { free(g_trackBatches); g_trackBatchCap = nb + nb / 2; g_trackBatches = malloc(sizeof(int32_t) * 4 * (size_t)g_trackBatchCap); }
            if (!g_trackVerts || !g_trackBatches) { g_trackVertCap = g_trackBatchCap = 0; return; }
        }
    }
    r2bridge_track(g_trackVerts, nv, g_trackBatches, nb);
    r2bridge_track_lights(&g_glowLights[0][0], g_nglowLights);
    if (getenv("RUSH_RENDER2_TRACE") && f->serial % 30 == 0) fprintf(stderr, "[render2] track lights: %d from the game's glows\n", g_nglowLights);
}
#endif

int hle_render2_frame(HleRebuild *rebuild, const HleRenderer *r, const HleFrame *f, const uint8_t *cur, const uint8_t *sceneVerts,
                      const unsigned char *scene, const unsigned char *hidden, const unsigned char *carCall, const HleFrameSpace *space,
                      const float vp[16], int venue)
{
#ifdef __EMSCRIPTEN__
    float origin[3];
    /* RUSH_RENDER2_TRACK=1: render2 draws the whole track (the game's own track through it, send_track); otherwise only inside the
     * rebuilt corridor, the game's look everywhere else (the default until render2's track matches the look) */
    static int wholeTrack = -1;
    if (wholeTrack < 0) { const char *e = getenv("RUSH_RENDER2_TRACK"); wholeTrack = e && *e == '1'; }
    /* no rebuild (RUSH_REBUILD=0): the game's own track in place, the whole track, game space about the origin */
    if (!space || !scene || !hidden) return 0;
    if (rebuild) { if (!hle_rebuild_origin(rebuild, origin)) return 0; }
    else { origin[0] = origin[1] = origin[2] = 0; }
    const int whole = wholeTrack || !rebuild;
    if (!whole && !hle_rebuild_in_corridor(rebuild, space->eye[0], space->eye[2])) return 0;
    /* frame space (16 units a foot, x by xSign) -> glTF metres: a scale per axis and the eye's place */
    const float sx = -space->xSign * FT / HLE_FRAME_SPACE_SCALE, s = FT / HLE_FRAME_SPACE_SCALE;
    const float eye[3] = { -(space->eye[0] - origin[0]) * FT, (space->eye[1] - origin[1]) * FT, (space->eye[2] - origin[2]) * FT };
    /* the camera: where the view-projection's x, y and w rows are all zero (the frame's own eye; frame space is relative to the view's
     * eye the game recorded, which is not the camera in the game's crash and replay views: the camera stood metres off, under the
     * rebuilt street) */
    float cam[3] = { eye[0], eye[1], eye[2] };
    {
        const double a[3][3] = { { vp[0], vp[4], vp[8] }, { vp[1], vp[5], vp[9] }, { vp[3], vp[7], vp[11] } };
        const double bv[3] = { -vp[12], -vp[13], -vp[15] };
        double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                     a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
        if (fabs(det) > 1e-12) {
            double c[3];
            for (int k = 0; k < 3; k++) {
                double m[3][3];
                memcpy(m, a, sizeof m);
                for (int r = 0; r < 3; r++) m[r][k] = bv[r];
                c[k] = (m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                        m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0])) / det;
            }
            float cs[3] = { (float)c[0] * (-space->xSign * FT / HLE_FRAME_SPACE_SCALE), (float)c[1] * (FT / HLE_FRAME_SPACE_SCALE),
                            (float)c[2] * (FT / HLE_FRAME_SPACE_SCALE) };
            if (isfinite(cs[0]) && isfinite(cs[1]) && isfinite(cs[2]) && fabsf(cs[0]) + fabsf(cs[1]) + fabsf(cs[2]) < 500.0f)
                for (int k = 0; k < 3; k++) cam[k] = eye[k] + cs[k];
        }
    }
    if (getenv("RUSH_RENDER2_TRACE") && f->serial % 15 == 0)
        fprintf(stderr, "[render2] eyes: space %.1f %.1f %.1f, frame %.1f %.1f %.1f (%d views), camera offset %.2f %.2f %.2f m\n", space->eye[0], space->eye[1],
                space->eye[2], f->viewEyes[0][0], f->viewEyes[0][1], f->viewEyes[0][2], f->nviewEyes, cam[0] - eye[0], cam[1] - eye[1], cam[2] - eye[2]);
    /* the camera itself inside the corridor (outside it the game's look draws, render2 has no world there) */
    if (!whole && !hle_rebuild_in_corridor(rebuild, origin[0] - cam[0] / FT, origin[2] + cam[2] / FT)) return 0;
    float row1[3] = { vp[1], vp[5], vp[9] }, row3[3] = { vp[3], vp[7], vp[11] };
    float fwd[3] = { row3[0] * (sx < 0 ? -1.0f : 1.0f), row3[1], row3[2] };
    float up[3] = { row1[0] * (sx < 0 ? -1.0f : 1.0f), row1[1], row1[2] };
    float lf = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
    if (lf <= 0) return 0;
    for (int k = 0; k < 3; k++) fwd[k] /= lf;
    float d = up[0] * fwd[0] + up[1] * fwd[1] + up[2] * fwd[2];
    for (int k = 0; k < 3; k++) up[k] -= fwd[k] * d;
    float lu = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
    if (lu <= 0) return 0;
    for (int k = 0; k < 3; k++) up[k] /= lu;
    float fovY = 2.0f * atanf(lf / lu);   /* tan(fov / 2) = 1 / P11 = |w row| / |y row (orthogonal)| */
    /* the rest of the game's projection: its x row's length (the horizontal field, as an aspect against the vertical) and both rows'
     * parts along the view direction (an off-centre projection: the NDC offset of the view's centre) */
    float row0[3] = { vp[0] * (sx < 0 ? -1.0f : 1.0f), vp[4], vp[8] };
    float dx0 = row0[0] * fwd[0] + row0[1] * fwd[1] + row0[2] * fwd[2];
    float rx[3] = { row0[0] - fwd[0] * dx0, row0[1] - fwd[1] * dx0, row0[2] - fwd[2] * dx0 };
    float lr = sqrtf(rx[0] * rx[0] + rx[1] * rx[1] + rx[2] * rx[2]);
    /* tan(fovX / 2) / tan(fovY / 2) of the N64 clip: logged only; the screen's horizontal field is the output's aspect (the game's
     * renderer widens the N64 clip to the window the same way: hle_widescreen.c), render2 takes 0 (its output's) */
    float aspect = lr > 0 ? lr / lu : 0;
    float offX = dx0 / lf * (sx < 0 ? -1.0f : 1.0f), offY = d / lf;
    static int logged;
    if (!logged || (getenv("RUSH_RENDER2_TRACE") && f->serial % 20 == 0)) {
        fprintf(stderr, "[render2] the game camera: vertical fov %.2f deg, aspect %.4f, centre offset %.4f %.4f (NDC), eye %.2f %.2f %.2f m, forward %.3f %.3f %.3f\n",
                fovY * 57.29578f, aspect, offX, offY, eye[0], eye[1], eye[2], fwd[0], fwd[1], fwd[2]);
        logged = 1;
    }
    /* the game's own track draws the look keeps (inside the corridor: its signs, banners, arrows, the start gantry; the stretch's own N64
     * triangles collapsed) */
    send_track(r, f, sceneVerts ? sceneVerts : (cur ? cur : f->verts), cur ? cur : f->verts, scene, hidden, carCall, sx, s, eye);
    /* the cars: model -> frame = inverse(vp) * proj * mv; frame -> glTF = scale and the eye */
    float ivp[16];
    float carPos[16][3];
    uint32_t brakeLit = 0;
    int ncars = gcb_view_cars(carPos, &brakeLit);
    for (int i = 0; i < ncars; i++) {
        float gx = carPos[i][0], gy = carPos[i][1], gz = carPos[i][2];
        carPos[i][0] = -(gx - origin[0]) * FT; carPos[i][1] = (gy - origin[1]) * FT; carPos[i][2] = (gz - origin[2]) * FT;
    }
    const float night = venue == 3 || venue == 5 ? 1.0f : 0.0f;   /* TRACK 4 and 6: the game's night light tables */
    /* the player's car: the shown car nearest the eye; drawn when a car call of its (not a wheel) lies within 3 m of it (player -1: no
     * car within 25 m of the eye, 0 not drawn, 1 drawn) */
    int player = -1;
    float nearestCar = 25.0f * 25.0f, pc[3] = { 0, 0, 0 };
    for (int i = 0; i < ncars; i++) {
        float dx = carPos[i][0] - eye[0], dy = carPos[i][1] - eye[1], dz = carPos[i][2] - eye[2], d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < nearestCar) { nearestCar = d2; memcpy(pc, carPos[i], sizeof pc); player = 0; }
    }
    r2bridge_cars_begin();
    float nearestShown = 60.0f * 60.0f;   /* the chase camera's car: on the game's screen, within 60 m */
    int playerAgree = -1, why = -1;   /* why no car is the player's: -1 no car calls, -2 none within 60 m, -3 none on the game's screen */
    if (m4_invert(vp, ivp))
        for (int c = 0; c < f->ncalls; c++) {
            if (!carCall[c]) continue;
            const HleCall *call = &f->calls[c];
            if (call->objectIndex < 0 || call->objectIndex >= f->nobjs) continue;
            const char *name = f->objects[call->objectIndex].name;
            static int packCars = -1;
            if (packCars < 0) { const char *e = getenv("RUSH_RENDER2_PACKCARS"); packCars = !(e && *e == '0'); }   /* the look draws the pack's bodies */
            /* the bodies' translucent sheen shell (the paint's colour and gloss over the body, as the game's look blends it): with the
             * game's own bodies drawn blended over them; the pack's bodies have their own paint */
            int sheen = strstr(name, "SHEEN") != NULL;
            if (sheen && packCars) continue;
            int body = !strncmp(name, "CAR", 3) && (strstr(name, "FRAME1") || strstr(name, "HOOD"));
            int wheel = !strncmp(name, "WHEEL", 5) || !strncmp(name, "TIRE", 4);
            /* model -> the refresh's space: the call's model-view (model -> the frame's space: its vertices' positions are the model's
             * times mv) moved by how far this refresh's vertex records moved the call's vertices (the interpolation between built
             * frames; the camera is this refresh's) */
            float toFrame[16], world[16], moved[3] = { 0, 0, 0 };
            memcpy(toFrame, call->mv, sizeof toFrame);
            toFrame[3] = toFrame[7] = toFrame[11] = 0; toFrame[15] = 1;
            if (cur && cur != f->verts) {
                int nmv = 0;
                for (int k = call->firstDraw; k < call->firstDraw + call->drawCount && k < f->ndraws; k++) {
                    const HleDraw *d = &f->draws[k];
                    if (d->kind != 0 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
                    for (uint32_t v = d->first; v < d->first + d->n; v++) {
                        float a[3], b[3];
                        memcpy(a, cur + (size_t)v * HLE_VERTEX_STRIDE + 24, 12); memcpy(b, f->verts + (size_t)v * HLE_VERTEX_STRIDE + 24, 12);
                        for (int q = 0; q < 3; q++) moved[q] += a[q] - b[q];
                        nmv++;
                    }
                }
                if (nmv) for (int q = 0; q < 3; q++) toFrame[12 + q] += moved[q] / (float)nmv;
            }
            const float g[16] = { sx, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0, eye[0], eye[1], eye[2], 1 };
            m4_mul_cm(g, toFrame, world);
            int finite = 1;
            for (int k = 0; k < 16; k++) finite &= isfinite(world[k]) != 0;
            if (!finite) { r2stat_bad++; continue; }
            /* a body render2 has the pack's model of (loaded): drawn with its paint and lights, as the game's look draws it (the pack's
             * repaintable body); RUSH_RENDER2_PACKCARS=0: the game's own geometry and texels (below) */
            if (body && getenv("RUSH_RENDER2_TRACE")) {
                static int lt;
                if (lt++ < 6) fprintf(stderr, "[render2] %s lights %d: %.0f %.0f %.0f | %.0f %.0f %.0f | %.0f %.0f %.0f geom %08X\n", name, call->nlights,
                                      call->lightCol[0][0], call->lightCol[0][1], call->lightCol[0][2], call->lightCol[1][0], call->lightCol[1][1],
                                      call->lightCol[1][2], call->lightCol[2][0], call->lightCol[2][1], call->lightCol[2][2], call->geom);
            }
            float bodyTint[3] = { 1, 1, 1 };   /* the combiner tint of the call's first textured draw */
            if (body && call->drawCount > 0 && call->firstDraw >= 0 && call->firstDraw < f->ndraws) combiner_tint(&f->draws[call->firstDraw], bodyTint);
            if (body && getenv("RUSH_RENDER2_TRACE") && f->serial % 30 == 0)
                fprintf(stderr, "[render2] %s tint %.2f %.2f %.2f paint %04x %04x %04x\n", name, bodyTint[0], bodyTint[1], bodyTint[2], call->paintColor[0], call->paintColor[1], call->paintColor[2]);
            if (body && packCars && r2bridge_car(name, call->paintColor[0], call->paintColor[1], call->paintColor[2], world[0], world[1], world[2], world[3],
                                     world[4], world[5], world[6], world[7], world[8], world[9], world[10], world[11], world[12], world[13],
                                     world[14], world[15], bodyTint[0], bodyTint[1], bodyTint[2])) {
                float brake = 0, best = 16.0f;   /* the body's car: the nearest shown car (within 4 m) */
                for (int i = 0; i < ncars; i++) {
                    float dx = carPos[i][0] - world[12], dy = carPos[i][1] - world[13], dz = carPos[i][2] - world[14], d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 < best) { best = d2; brake = (brakeLit >> i) & 1u ? 1.0f : 0.0f; }
                }
                r2bridge_car_lights(brake, night);
            } else {
                /* everything else of a car (the wheels, a body whose model is not loaded yet or that the pack has none of, the wings,
                 * a wreck's parts): the game's own geometry, sent once per object and level of detail */
                char key[64];   /* a body's texels carry its car's paint (the palette at the call): one mesh per paint */
                snprintf(key, sizeof key, "%s#%d#%u-%u-%u", name, call->lod, call->paintColor[0], call->paintColor[1], call->paintColor[2]);
                int tris = 0;
                for (int k = call->firstDraw; k < call->firstDraw + call->drawCount && k < f->ndraws; k++)
                    if (f->draws[k].kind == 0) tris += (int)(f->draws[k].n / 3);
                if (tris == 0) continue;
                float toModel[16];
                PartLib *lib = part_lib(key);
                /* (gathered over frames: every frame while it grows, then every 8th until it has stopped growing for LIB_STABLE looks) */
                int look = !lib ? !r2bridge_has_mesh(key, tris) : (lib->quiet < LIB_STABLE && (lib->quiet < 8 || (f->serial & 7) == 0));
                if (look && m4_invert(call->mv, toModel)) {   /* the frame's positions are the model's times mv */
                    size_t len = 0;
                    int triangles = 0;
                    unsigned char *blob = wheel_mesh(r, f, call, toModel, sheen || wheel, wheel, &len, &triangles);   /* (a wheel's tyre is alpha blended with soft edges: kept, not taken for smoke) */
                    if (blob && lib) {
                        if (part_lib_merge(lib, blob)) lib->quiet = 0; else lib->quiet++;
                        if (lib->ntris > lib->sent) {
                            size_t ll = 0;
                            unsigned char *lb = part_lib_blob(lib, &ll);
                            if (lb) { r2bridge_mesh(key, lib->ntris, lb, (int)ll, wheel ? 2 : sheen ? 7 : 0); lib->sent = lib->ntris; free(lb); }
                        }
                    } else if (blob) r2bridge_mesh(key, tris, blob, (int)len, wheel ? 2 : sheen ? 7 : 0);
                    free(blob);
                }
                r2bridge_part(key, world[0], world[1], world[2], world[3], world[4], world[5], world[6], world[7], world[8], world[9], world[10],
                              world[11], world[12], world[13], world[14], world[15]);
                if (!strncmp(name, "CAR", 3) && strstr(name, "FRAME1")) {   /* the game's own body stands for its car: its lights */
                    float brake = 0, best = 16.0f;
                    for (int i = 0; i < ncars; i++) {
                        float dx = carPos[i][0] - world[12], dy = carPos[i][1] - world[13], dz = carPos[i][2] - world[14], d2 = dx * dx + dy * dy + dz * dz;
                        if (d2 < best) { best = d2; brake = (brakeLit >> i) & 1u ? 1.0f : 0.0f; }
                    }
                    r2bridge_car_lights(brake, night);
                }
            }
            if (!wheel) {
                /* the check: where the game's own frame puts this car on screen (its projection times mv) against where render2's camera
                 * (vp, the refresh's) sees the placement; the nearest such car to the eye is the player's */
                float cg[4], cr[4], pm[16];
                m4_mul_cm(call->proj, call->mv, pm);
                for (int q = 0; q < 4; q++) { cg[q] = pm[12 + q]; cr[q] = vp[q] * toFrame[12] + vp[4 + q] * toFrame[13] + vp[8 + q] * toFrame[14] + vp[12 + q]; }
                float dx = world[12] - eye[0], dy = world[13] - eye[1], dz = world[14] - eye[2], d2 = dx * dx + dy * dy + dz * dz;
                if (why > -2) why = -2;
                if (d2 < nearestShown && why > -3) why = -3;
                if (cg[3] > 0.1f && fabsf(cg[0]) < cg[3] && fabsf(cg[1]) < cg[3] && d2 < nearestShown) {
                    nearestShown = d2;
                    float ex = cr[3] > 0.1f ? cr[0] / cr[3] - cg[0] / cg[3] : 9, ey = cr[3] > 0.1f ? cr[1] / cr[3] - cg[1] / cg[3] : 9;
                    playerAgree = fabsf(ex) < 0.1f && fabsf(ey) < 0.1f;
                }
            }
        }
    /* player: the nearest car on the game's screen within 60 m is on render2's at the same place (1), elsewhere (0); -1 none */
    player = playerAgree >= 0 ? playerAgree : why;
    GcbBootInfo boot;
    gcb_boot_info(&boot);
    int field = (int)boot.field;   /* the game field this frame shows (RUSH_SHOT's numbering: render2's own captures, r2_game.js) */
    if (player == 0 && getenv("RUSH_RENDER2_TRACE")) {   /* what the frame had of cars, against where the player's is shown */
        static int traced;
        if (traced++ < 40) {
            fprintf(stderr, "[render2] player car not drawn: shown at %.1f %.1f %.1f (eye %.1f %.1f %.1f), %d cars; calls:", pc[0], pc[1], pc[2], eye[0], eye[1], eye[2], ncars);
            for (int c = 0; c < f->ncalls; c++) {
                if (!carCall[c]) continue;
                const HleCall *call = &f->calls[c];
                const char *name = call->objectIndex >= 0 && call->objectIndex < f->nobjs ? f->objects[call->objectIndex].name : "?";
                float pm[16], tf[16];
                m4_mul_cm(call->proj, call->mv, pm);
                m4_mul_cm(ivp, pm, tf);
                float w[3] = { sx * tf[12] + eye[0], s * tf[13] + eye[1], s * tf[14] + eye[2] };
                float dx = w[0] - pc[0], dy = w[1] - pc[1], dz = w[2] - pc[2];
                fprintf(stderr, " %s(%.1f m)", name, sqrtf(dx * dx + dy * dy + dz * dz));
            }
            fprintf(stderr, "\n");
        }
    }
    {   /* the cars' tyres as the game has them (gcb_view_wheels): the physics' contact point and its height over the road (0: on the
         * ground), into glTF metres: render2 lets a wheel onto the surface it draws only while the game has it on the ground */
        float wheels[16][4][4], recs[64][4];
        int nw = gcb_view_wheels(wheels), n = 0;
        for (int i = 0; i < nw && i < 16; i++)
            for (int k = 0; k < 4; k++) {
                const float *w = wheels[i][k];
                if (w[0] == 0 && w[1] == 0 && w[2] == 0) continue;   /* no such car */
                recs[n][0] = -(w[0] - origin[0]) * FT; recs[n][1] = (w[1] - origin[1]) * FT; recs[n][2] = (w[2] - origin[2]) * FT;
                recs[n][3] = w[3] * FT;
                n++;
            }
        r2bridge_wheels(&recs[0][0], n);
    }
    return r2bridge_frame(cam[0], cam[1], cam[2], fwd[0], fwd[1], fwd[2], up[0], up[1], up[2], fovY, player, 0.0f, offX, offY, field);
#else
    (void)rebuild; (void)r; (void)f; (void)cur; (void)sceneVerts; (void)scene; (void)hidden; (void)carCall; (void)space; (void)vp; (void)venue;
    return 0;
#endif
}

