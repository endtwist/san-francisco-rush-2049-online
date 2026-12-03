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
 *                its model -> world transform: inverse(view-projection) * the call's projection * its model-view, then into glTF */
#include "hle_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>

EM_JS(int, r2bridge_ready, (void), { return globalThis.rushRender2 && globalThis.rushRender2.ready() ? 1 : 0; });
EM_JS(void, r2bridge_cars_begin, (void), { if (globalThis.rushRender2) globalThis.rushRender2.carsBegin(); });
EM_JS(void, r2bridge_car, (const char *name, int c1, int c2, int c3, float m0, float m1, float m2, float m3, float m4, float m5,
                           float m6, float m7, float m8, float m9, float m10, float m11, float m12, float m13, float m14, float m15), {
    if (globalThis.rushRender2) globalThis.rushRender2.car(UTF8ToString(Number(name)), [c1, c2, c3], [m0, m1, m2, m3, m4, m5, m6, m7, m8, m9, m10, m11, m12, m13, m14, m15]);
});
EM_JS(int, r2bridge_frame, (float ex, float ey, float ez, float fx, float fy, float fz, float ux, float uy, float uz, float fovY), {
    return globalThis.rushRender2 ? globalThis.rushRender2.frame([ex, ey, ez], [fx, fy, fz], [ux, uy, uz], fovY) | 0 : 0;
});
#endif

static const float FT = 0.3048f;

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

int hle_render2_frame(HleRebuild *rebuild, const HleFrame *f, const unsigned char *carCall, const HleFrameSpace *space, const float vp[16])
{
#ifdef __EMSCRIPTEN__
    float origin[3];
    if (!rebuild || !space || !hle_rebuild_origin(rebuild, origin) || !hle_rebuild_covers(rebuild, space->eye[0], space->eye[2])) return 0;
    /* frame space (16 units a foot, x by xSign) -> glTF metres: a scale per axis and the eye's place */
    const float sx = -space->xSign * FT / HLE_FRAME_SPACE_SCALE, s = FT / HLE_FRAME_SPACE_SCALE;
    const float eye[3] = { -(space->eye[0] - origin[0]) * FT, (space->eye[1] - origin[1]) * FT, (space->eye[2] - origin[2]) * FT };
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
    static int logged;
    if (!logged || (getenv("RUSH_RENDER2_TRACE") && f->serial % 20 == 0)) {
        fprintf(stderr, "[render2] the game camera: vertical fov %.2f deg, eye %.2f %.2f %.2f m, forward %.3f %.3f %.3f\n", fovY * 57.29578f,
                eye[0], eye[1], eye[2], fwd[0], fwd[1], fwd[2]);
        logged = 1;
    }
    /* the cars: model -> frame = inverse(vp) * proj * mv; frame -> glTF = scale and the eye */
    float ivp[16];
    r2bridge_cars_begin();
    if (m4_invert(vp, ivp))
        for (int c = 0; c < f->ncalls; c++) {
            if (!carCall[c]) continue;
            const HleCall *call = &f->calls[c];
            if (call->objectIndex < 0 || call->objectIndex >= f->nobjs) continue;
            const char *name = f->objects[call->objectIndex].name;
            if (strncmp(name, "CAR", 3) || (!strstr(name, "FRAME1") && !strstr(name, "HOOD"))) continue;
            float pm[16], toFrame[16], world[16];
            m4_mul_cm(call->proj, call->mv, pm);
            m4_mul_cm(ivp, pm, toFrame);
            const float g[16] = { sx, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0, eye[0], eye[1], eye[2], 1 };
            m4_mul_cm(g, toFrame, world);
            r2bridge_car(name, call->paintColor[0], call->paintColor[1], call->paintColor[2], world[0], world[1], world[2], world[3], world[4],
                         world[5], world[6], world[7], world[8], world[9], world[10], world[11], world[12], world[13], world[14], world[15]);
        }
    return r2bridge_frame(eye[0], eye[1], eye[2], fwd[0], fwd[1], fwd[2], up[0], up[1], up[2], fovY);
#else
    (void)rebuild; (void)f; (void)carCall; (void)space; (void)vp;
    return 0;
#endif
}
