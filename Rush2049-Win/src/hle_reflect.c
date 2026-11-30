/* Rush2049-Win/src/hle_reflect.c — car paint reflections for the GL / WebGL 2 renderer (high quality, view only; port of
 * Rush2049-Mac/Sources/RenderHLE/RHLEReflections.swift and RHLERenderer.updateEnvironment).
 *
 * The N64 fakes the shine of a car with its SHEEN shell: the body's shape again, sphere-mapped with a fixed environment texture
 * and alpha-blended over the paint. With high quality the shell reflects the real surroundings instead:
 *  - Environment: a 128 x 128 cube map around the player's car, one face re-rendered per refresh (all six in 6 refreshes; an
 *    offscreen render does all six), from the frame's own draw list: the 3D draws of the player's view through the face's
 *    view-projection of each vertex's world position, combined as in the main pass, without the player's car and wheels and the
 *    HUD's 3D icons. A face is cleared to transparent black; every draw sets the stencil and a last pass writes alpha 1 there,
 *    so the mips are coverage-weighted and the shader reflects, where the frame drew nothing (behind and above the camera), the
 *    average of what was drawn (hle_shaders.c rhle_environment).
 *  - Camera: from the projection of the player's car call (its x / y / w columns: the eye is where they vanish).
 *  - Applied to the SHEEN shells of the N64 cars (mode 2) and to the GLB substitutes of car bodies (mode 1: paint, and glass a
 *    little more reflective and sharper); hle_render.c sets the refl uniforms.
 * Off (high quality off, or config.reflections 0): nothing of this runs; unit 8 holds a black cube no draw samples. */
#include "hle_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GL_DEPTH24_STENCIL8
#define GL_DEPTH24_STENCIL8 0x88F0
#endif
#ifndef GL_DEPTH_STENCIL_ATTACHMENT
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821A
#endif

#define ENV_NEAR 2.0f
#define ENV_FAR 60000.0f
#define OWN_CAR_RADIUS 200.0f   /* player car and wheel calls closer than this to the capture centre are left out of the cube */
#define ICON_MAX_W 48.0f        /* the HUD's 3D icons: every vertex nearer than this (hle_widescreen.c, RHLEWidescreenLayout.iconMaxW) */

static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void normalize3(float *a)
{
    float l = sqrtf(dot3(a, a));
    if (l > 0) { a[0] /= l; a[1] /= l; a[2] /= l; }
}

/* the camera of a call's projection P (N64 row-major, clip = world * P): clip x, y and w are the dot products of (world, 1)
 * with P's columns 0, 1 and 3. The eye is where all three vanish; the axes the directions along which they grow. 0: degenerate */
static int camera_from_projection(const float *P, HleCamera *c)
{
    float x[4] = { P[0], P[4], P[8], P[12] }, y[4] = { P[1], P[5], P[9], P[13] }, w[4] = { P[3], P[7], P[11], P[15] };
    /* solve [x.xyz; y.xyz; w.xyz] * eye = -(x.w, y.w, w.w) (Cramer) */
    float det = x[0] * (y[1] * w[2] - y[2] * w[1]) - x[1] * (y[0] * w[2] - y[2] * w[0]) + x[2] * (y[0] * w[1] - y[1] * w[0]);
    if (fabsf(det) <= 1e-12f) return 0;
    float bx = -x[3], by = -y[3], bw = -w[3];
    c->eye[0] = (bx * (y[1] * w[2] - y[2] * w[1]) - x[1] * (by * w[2] - y[2] * bw) + x[2] * (by * w[1] - y[1] * bw)) / det;
    c->eye[1] = (x[0] * (by * w[2] - y[2] * bw) - bx * (y[0] * w[2] - y[2] * w[0]) + x[2] * (y[0] * bw - by * w[0])) / det;
    c->eye[2] = (x[0] * (y[1] * bw - by * w[1]) - x[1] * (y[0] * bw - by * w[0]) + bx * (y[0] * w[1] - y[1] * w[0])) / det;
    float f[3] = { w[0], w[1], w[2] };
    normalize3(f);
    float r[3] = { x[0], x[1], x[2] }, u[3] = { y[0], y[1], y[2] };
    float k = dot3(r, f);
    for (int i = 0; i < 3; i++) r[i] -= k * f[i];
    k = dot3(u, f);
    for (int i = 0; i < 3; i++) u[i] -= k * f[i];
    if (sqrtf(dot3(r, r)) <= 1e-9f || sqrtf(dot3(u, u)) <= 1e-9f) return 0;
    normalize3(r);
    k = dot3(u, r);
    for (int i = 0; i < 3; i++) u[i] -= k * r[i];
    normalize3(u);
    memcpy(c->forward, f, sizeof f);
    memcpy(c->right, r, sizeof r);
    memcpy(c->up, u, sizeof u);
    return 1;
}

static const char *object_name(const HleFrame *f, int objectIndex)
{
    return objectIndex >= 0 && objectIndex < f->nobjs ? f->objects[objectIndex].name : "";
}
static int has_prefix(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }
static int has_suffix(const char *s, const char *p)
{
    size_t n = strlen(s), m = strlen(p);
    return n >= m && strcmp(s + n - m, p) == 0;
}
static int same_scissor(const HleDraw *a, const HleDraw *b) { return memcmp(a->scissor, b->scissor, sizeof a->scissor) == 0; }

int hle_env_reflecting(const HleRenderer *r) { return r->config.highQuality && r->config.reflections && !r->env.failed; }

const HleEnvScene *hle_env_scene(HleRenderer *r, const HleFrame *f, const uint8_t *verts)
{
    HleEnvScene *sc = &r->env.scene;
    if (sc->frame == f->serial) return sc->valid ? sc : NULL;
    sc->frame = f->serial;
    sc->valid = 0;
    sc->ndraws = 0;
    /* the first view: the scissor of the first 3D draw */
    const HleDraw *firstView = NULL;
    for (int i = 0; i < f->ndraws && !firstView; i++) if (f->draws[i].kind == 0 && f->draws[i].n > 0) firstView = &f->draws[i];
    if (!firstView) return NULL;
    if (sc->capcalls < f->ncalls) {
        unsigned char *ns = realloc(sc->sheenCall, (size_t)f->ncalls);
        if (!ns) return NULL;
        sc->sheenCall = ns;
        unsigned char *nb = realloc(sc->bodyCall, (size_t)f->ncalls);
        if (!nb) return NULL;
        sc->bodyCall = nb; sc->capcalls = f->ncalls;
    }
    /* the player's car: the CAR<n>FRAME / HOOD call of the first view nearest its camera */
    int best = -1;
    float bestDist = 0;
    HleCamera bestCam;
    for (int ci = 0; ci < f->ncalls; ci++) {
        const HleCall *c = &f->calls[ci];
        const char *name = object_name(f, c->objectIndex);
        sc->sheenCall[ci] = 0;
        sc->bodyCall[ci] = 0;
        if (!has_prefix(name, "CAR")) continue;
        if (has_suffix(name, "SHEEN")) { sc->sheenCall[ci] = 1; continue; }
        if (!strstr(name, "FRAME") && !has_suffix(name, "HOOD")) continue;
        sc->bodyCall[ci] = 1;
        HleCamera cam;
        if (c->drawCount <= 0 || c->firstDraw < 0 || c->firstDraw >= f->ndraws || !same_scissor(&f->draws[c->firstDraw], firstView) ||
            !camera_from_projection(c->proj, &cam))
            continue;
        float d[3] = { c->mv[12] - cam.eye[0], c->mv[13] - cam.eye[1], c->mv[14] - cam.eye[2] };
        float dist = sqrtf(dot3(d, d));
        if (best < 0 || dist < bestDist) { best = ci; bestDist = dist; bestCam = cam; }
    }
    if (best < 0) return NULL;
    const HleCall *pc = &f->calls[best];
    sc->centre[0] = pc->mv[12]; sc->centre[1] = pc->mv[13]; sc->centre[2] = pc->mv[14];
    sc->camera = bestCam;
    if (sc->capdraws < f->ndraws) {
        int *nd = realloc(sc->draws, sizeof *nd * (size_t)f->ndraws);
        if (!nd) return NULL;
        sc->draws = nd; sc->capdraws = f->ndraws;
    }
    for (int i = 0; i < f->ndraws; i++) {
        const HleDraw *d = &f->draws[i];
        if (d->kind != 0 || d->n == 0 || !same_scissor(d, firstView) || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
        if (d->call >= 0 && d->call < f->ncalls) {   /* the player's car and wheels */
            const HleCall *c = &f->calls[d->call];
            const char *name = object_name(f, c->objectIndex);
            if (has_prefix(name, "CAR") || has_prefix(name, "WHEEL")) {
                float dd[3] = { c->mv[12] - sc->centre[0], c->mv[13] - sc->centre[1], c->mv[14] - sc->centre[2] };
                if (sqrtf(dot3(dd, dd)) < OWN_CAR_RADIUS) continue;
            }
        }
        float wMax = -INFINITY;
        for (uint32_t v = d->first; v < d->first + d->n; v++) {
            float w;
            memcpy(&w, verts + (size_t)v * HLE_VERTEX_STRIDE + 12, sizeof w);
            if (w > wMax) wMax = w;
        }
        if (wMax < ICON_MAX_W) continue;   /* the HUD's 3D icons */
        sc->draws[sc->ndraws++] = i;
    }
    sc->valid = 1;
    return sc;
}

/* clip (Metal convention, z 0..w) from (world - centre) for cube face `face` (+X -X +Y -Y +Z -Z), column-major for GL */
static void face_view_projection(int face, const float *centre, float *m)
{
    static const float rows[6][3][3] = {   /* clip x, y and w rows over the direction */
        { { 0, 0, -1 }, { 0, 1, 0 }, { 1, 0, 0 } },
        { { 0, 0, 1 }, { 0, 1, 0 }, { -1, 0, 0 } },
        { { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } },
        { { 1, 0, 0 }, { 0, 0, 1 }, { 0, -1, 0 } },
        { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } },
        { { -1, 0, 0 }, { 0, 1, 0 }, { 0, 0, -1 } },
    };
    const float *rx = rows[face][0], *ry = rows[face][1], *rw = rows[face][2];
    float a = ENV_FAR / (ENV_FAR - ENV_NEAR), b = -ENV_FAR * ENV_NEAR / (ENV_FAR - ENV_NEAR);
    float R[4][4] = {
        { rx[0], rx[1], rx[2], -dot3(rx, centre) },
        { ry[0], ry[1], ry[2], -dot3(ry, centre) },
        { rw[0] * a, rw[1] * a, rw[2] * a, b - a * dot3(rw, centre) },
        { rw[0], rw[1], rw[2], -dot3(rw, centre) },
    };
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++) m[c * 4 + r] = R[r][c];
}

static const char *coverage_vs =
"void main() {\n"
"    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
"    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
"}\n";
static const char *coverage_fs =
"layout(location = 0) out vec4 o_color;\n"
"void main() { o_color = vec4(0.0, 0.0, 0.0, 1.0); }\n";

static int env_setup(HleRenderer *r)
{
    HleEnvMap *e = &r->env;
    if (e->cube) return 1;
    if (e->failed) return 0;
    int n = HLE_ENV_FACE;
    e->levels = 1;
    while ((n >> e->levels) > 0) e->levels++;
    glGenTextures(1, &e->cube);
    glBindTexture(GL_TEXTURE_CUBE_MAP, e->cube);
    for (int face = 0; face < 6; face++)
        for (int l = 0; l < e->levels; l++) {
            int s = n >> l;
            glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, l, GL_RGBA8, s, s, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        }
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    glGenRenderbuffers(1, &e->depthStencil);
    glBindRenderbuffer(GL_RENDERBUFFER, e->depthStencil);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, n, n);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    GLint prev = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev);
    glGenFramebuffers(1, &e->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, e->fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, e->depthStencil);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X, e->cube, 0);
    int ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev);
    e->coverageProg = ok ? gl_program("hle environment coverage", coverage_vs, coverage_fs) : 0;
    if (!e->coverageProg) {
        fprintf(stderr, "[hle] car reflections unavailable (environment framebuffer %s)\n", ok ? "ok, coverage shader failed" : "incomplete");
        hle_env_free(r);
        e->failed = 1;
        return 0;
    }
    glGenVertexArrays(1, &e->coverageVao);
    return 1;
}

void hle_env_free(HleRenderer *r)
{
    HleEnvMap *e = &r->env;
    if (e->cube) glDeleteTextures(1, &e->cube);
    if (e->black) glDeleteTextures(1, &e->black);
    if (e->fbo) glDeleteFramebuffers(1, &e->fbo);
    if (e->depthStencil) glDeleteRenderbuffers(1, &e->depthStencil);
    if (e->coverageProg) glDeleteProgram(e->coverageProg);
    if (e->coverageVao) glDeleteVertexArrays(1, &e->coverageVao);
    free(e->scene.draws);
    free(e->scene.sheenCall);
    free(e->scene.bodyCall);
    memset(e, 0, sizeof *e);
}

int hle_env_ready(const HleRenderer *r) { return r->env.cube && r->env.facesRendered >= 6; }

void hle_env_update(HleRenderer *r, HleFrame *f, const uint8_t *verts, int faces)
{
    if (!f || !hle_env_reflecting(r)) return;
    const uint8_t *vdata = verts ? verts : f->verts;
    const HleEnvScene *sc = hle_env_scene(r, f, vdata);
    if (!sc || !env_setup(r)) return;
    HleEnvMap *e = &r->env;
    int n = HLE_ENV_FACE;
    float sx = (float)n / (float)(f->fbW > 0 ? f->fbW : 1);

    /* the caller's state, put back at the end */
    GLint prevFbo = 0, vp[4] = { 0 };
    GLfloat cc[4] = { 0 };
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, cc);
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST), cull = glIsEnabled(GL_CULL_FACE);

    glBindFramebuffer(GL_FRAMEBUFFER, e->fbo);
    glViewport(0, 0, n, n);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_CLAMP);
    glUseProgram(r->prog);
    glUniform1i(r->envPassLoc, 1);
    glBindVertexArray(r->vao);
    glBindBuffer(GL_ARRAY_BUFFER, r->vbo);
    size_t vbytes = (size_t)f->nverts * HLE_VERTEX_STRIDE;
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(vbytes > 16 ? vbytes : 16), NULL, GL_STREAM_DRAW);
    if (vbytes) glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)vbytes, vdata);
    /* one uniform block per draw of the scene (a face draws them all) */
    size_t need = (size_t)(sc->ndraws ? sc->ndraws : 1) * r->ubo_stride;
    if (r->ustage_cap < need) {
        uint8_t *ns = realloc(r->ustage, need);
        if (!ns) goto restore;
        r->ustage = ns; r->ustage_cap = need;
    }
    if (r->prep_cap < sc->ndraws) {
        HlePrepared *np = realloc(r->prep, sizeof *np * (size_t)sc->ndraws);
        if (!np) goto restore;
        r->prep = np; r->prep_cap = sc->ndraws;
    }
    hle_tex_begin_frame(&r->textures);
    for (int j = 0; j < sc->ndraws; j++) {
        const HleDraw *d = &f->draws[sc->draws[j]];
        HleDrawState s;
        hle_draw_state(r, d, sx, &s);
        s.alphaToCoverage = 0; s.u.lod[2] = 0;
        HlePrepared *p = &r->prep[j];
        hle_bind_tiles(r, f, d, &s, p);
        s.u.xf[0] = 1; s.u.xf[1] = 0;
        p->first = d->first; p->n = d->n;
        p->blend = s.blend; p->zcmp = s.zcmp; p->zupd = s.zupd;
        memcpy(r->ustage + (size_t)j * r->ubo_stride, &s.u, sizeof s.u);
    }
    hle_tex_end_frame(&r->textures);
    glBindBuffer(GL_UNIFORM_BUFFER, r->ubo);
    glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)need, NULL, GL_STREAM_DRAW);
    if (sc->ndraws) glBufferSubData(GL_UNIFORM_BUFFER, 0, (GLsizeiptr)((size_t)sc->ndraws * r->ubo_stride), r->ustage);
    if (!e->black) {
        static const unsigned char black[4] = { 0, 0, 0, 255 };
        glGenTextures(1, &e->black);
        glBindTexture(GL_TEXTURE_CUBE_MAP, e->black);
        for (int face = 0; face < 6; face++)
            glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, black);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glActiveTexture(GL_TEXTURE0 + HLE_ENV_TEXTURE_UNIT);
    glBindTexture(GL_TEXTURE_CUBE_MAP, e->black);   /* the cube being drawn is never sampled while it is a render target */
    glEnable(GL_STENCIL_TEST);
    for (int k = 0; k < faces && k < 6; k++) {
        int face = e->nextFace;
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, e->cube, 0);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        glStencilMask(0xFF);
        glClearColor(0, 0, 0, 0);   /* nothing drawn: no coverage */
        glClearDepth(1.0);
        glClearStencil(0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        float m[16];
        face_view_projection(face, sc->centre, m);
        glUseProgram(r->prog);
        glBindVertexArray(r->vao);
        glUniformMatrix4fv(r->envFaceVPLoc, 1, GL_FALSE, m);
        glEnable(GL_DEPTH_TEST);
        glStencilFunc(GL_ALWAYS, 1, 0xFF);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);   /* every fragment drawn sets the coverage stencil */
        int curBlend = -1, curZc = -1, curZu = -1;
        for (int j = 0; j < sc->ndraws; j++) {
            const HlePrepared *p = &r->prep[j];
            if (p->blend != curBlend) { hle_set_blend(p->blend); curBlend = p->blend; }
            if (p->zcmp != curZc) { glDepthFunc(p->zcmp ? GL_LEQUAL : GL_ALWAYS); curZc = p->zcmp; }
            if (p->zupd != curZu) { glDepthMask(p->zupd ? GL_TRUE : GL_FALSE); curZu = p->zupd; }
            for (int t = 0; t < 8; t++) {
                glActiveTexture(GL_TEXTURE0 + t);
                glBindTexture(GL_TEXTURE_2D, p->tex[t]);
                glBindSampler((GLuint)t, p->samp[t]);
            }
            hle_bind_uniform_range(r->ubo, (GLintptr)((size_t)j * r->ubo_stride), (GLsizeiptr)sizeof(HleDrawU));
            glDrawArrays(GL_TRIANGLES, (GLint)p->first, (GLsizei)p->n);
        }
        /* coverage: alpha 1 where the stencil was set */
        hle_set_blend(0);
        glDisable(GL_DEPTH_TEST);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
        glStencilFunc(GL_EQUAL, 1, 0xFF);
        glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
        glUseProgram(e->coverageProg);
        glBindVertexArray(e->coverageVao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        e->nextFace = (e->nextFace + 1) % 6;
        e->facesRendered++;
    }
    glDisable(GL_STENCIL_TEST);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    glActiveTexture(GL_TEXTURE0 + HLE_ENV_TEXTURE_UNIT);
    glBindTexture(GL_TEXTURE_CUBE_MAP, e->cube);
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    for (int t = 7; t >= 0; t--) {
        glActiveTexture(GL_TEXTURE0 + t);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindSampler((GLuint)t, 0);
    }
restore:
    glUseProgram(r->prog);
    glUniform1i(r->envPassLoc, 0);
    glUseProgram(0);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, 0);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    glDisable(GL_BLEND);
    glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);
    glDisable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glDisable(GL_DEPTH_CLAMP);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glClearColor(cc[0], cc[1], cc[2], cc[3]);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (cull) glEnable(GL_CULL_FACE);
}
