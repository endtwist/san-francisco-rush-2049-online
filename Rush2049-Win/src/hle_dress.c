/* Rush2049-Win/src/hle_dress.c — scenery dressing for the high-quality look (GL / WebGL 2; view only: drawn by the renderer into the
 * look's scene targets, never seen by the game, its collision or its state).
 *
 * Data: <resources>/dress/track<N>.json per race track (N = venue + 1), written by tools/dress/plan.py and edited by hand:
 *   neon     [ { "points": [[x,y,z], ...], "colour": [r,g,b], "radius": r, "intensity": i }, ... ]  emissive tubes along a polyline
 *   signs    [ { "centre": [x,y,z], "normal": [x,y,z], "size": [w,h], "art": "name", "intensity": i }, ... ]  a lit panel showing
 *            <resources>/dress/art/<name>.png, facing along its normal
 *   road     [ { "from": [x,z], "to": [x,z], "width": w }, ... ]  the road surface along that segment gets the wet asphalt material
 *            (<resources>/dress/road.png, hle_look.c POST_LIGHT / POST_SSR)
 * The art and the material are not in the repository (Rush2049-Mac/Resources/dress/manifest.json lists their sources and licences;
 * tools/dress/prepare_assets.py makes them). Without them the tubes still draw and the signs and the road material are left out.
 *
 * Coordinates: the game's world (feet), as the track paths and the wall trees use it: the draw list's world is (game - eye) * 16 with
 * x negated unless the track is mirrored (HleFrameSpace, hle_forest.c). */
#include "hle_internal.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_SIGNS = 32, TUBE_SIDES = 6 };

typedef struct { float centre[3], normal[3], size[2], intensity, mean[3]; GLuint tex; } Sign;

struct HleDress {
    char *resources;
    int venue;                     /* loaded for (-1: none) */
    GLuint tubeVao, tubeVbo; int tubeVerts;
    GLuint signVao, signVbo;
    Sign signs[MAX_SIGNS]; int nsigns;
    float road[HLE_DRESS_MAX_ROAD][4]; int nroad;   /* centre x, z, half length, half width */
    float roadDir[HLE_DRESS_MAX_ROAD][2];
    GLuint roadTex;
    GLuint prog; GLint locMvp, locPrev, locJitter, locMirror, locMode, locColour, locArt;
    float prevMvp[16]; int hasPrev;
    float mvp[16]; int active;
};

static const char *dress_vs =
"layout(location = 0) in vec3 a_pos;\n"      /* dressing coordinates */
"layout(location = 1) in vec3 a_normal;\n"
"layout(location = 2) in vec4 a_colour;\n"   /* tubes: colour * intensity; signs: uv in xy */
"uniform mat4 u_mvp, u_prev;\n"              /* dressing -> the look's clip (N64 clip: z' = (z + w) / 2), now and 1/60 s earlier */
"uniform vec2 u_jitter;\n"
"out vec4 v_colour; out vec3 v_normal; out vec4 v_cur, v_prev; out float v_z, v_w;\n"
"void main() {\n"
"    vec4 p = u_mvp * vec4(a_pos, 1.0);\n"
"    v_cur = p; v_prev = u_prev * vec4(a_pos, 1.0);\n"
"    v_colour = a_colour; v_normal = a_normal;\n"
"    v_z = p.z; v_w = p.w;\n"
"    p.xy += u_jitter * p.w;\n"
"    p.z = 0.0;\n"                            /* depth from the fragment (z'/w), as the scene's draws write it */
"    gl_Position = p;\n"
"}\n";

static const char *dress_fs =
"in vec4 v_colour; in vec3 v_normal; in vec4 v_cur, v_prev; in float v_z, v_w;\n"
"uniform int u_mode;\n"                      /* 0 tube, 1 sign */
"uniform float u_mirror;\n"                  /* -1: the track's space is mirrored (flip the art's u) */
"uniform vec4 u_colour;\n"                   /* a sign: intensity in x */
"uniform sampler2D u_art;\n"
"layout(location = 0) out vec4 o_color;\n"
"layout(location = 1) out vec4 o_normal;\n"
"layout(location = 2) out vec4 o_motion;\n"
"void main() {\n"
"    gl_FragDepth = clamp(v_z / v_w, 0.0, 1.0);\n"
"    vec3 c; float glow;\n"
"    if (u_mode == 0) { c = v_colour.rgb; glow = 1.0; }\n"
"    else {\n"
"        vec2 uv = v_colour.xy; if (u_mirror < 0.0) uv.x = 1.0 - uv.x;\n"
"        vec3 a = texture(u_art, uv).rgb;\n"
"        c = a * u_colour.x + vec3(0.012);\n"   /* the panel behind the art: near black */
"        glow = smoothstep(0.15, 0.6, max(a.r, max(a.g, a.b)));\n"
"    }\n"
"    vec3 n = normalize(v_normal);\n"
"    vec2 motion = (v_cur.xy / v_cur.w - v_prev.xy / v_prev.w) * 0.5;\n"
"    o_color = vec4(c, 1.0);\n"
"    o_normal = vec4(n * 0.5 + 0.5, 1.0);\n"
"    o_motion = vec4(motion, glow > 0.02 ? 2.1 + 0.35 * glow : 2.0, 1.0);\n"   /* the look's emissive material (hle_look.c look_glow) */
"}\n";

static void v3sub(const float *a, const float *b, float *o) { o[0] = a[0] - b[0]; o[1] = a[1] - b[1]; o[2] = a[2] - b[2]; }
static void v3cross(const float *a, const float *b, float *o) { o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0]; }
static float v3len(const float *a) { return sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }
static void v3norm(float *a) { float l = v3len(a); if (l > 0) { a[0] /= l; a[1] /= l; a[2] /= l; } }

static int js_vec(const Js *a, float *out, int n)
{
    if (!a || a->type != JS_ARR || a->n < n) return 0;
    for (int k = 0; k < n; k++) out[k] = (float)json_num(&a->kids[k], 0);
    return 1;
}

static char *read_text(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    char *s = n >= 0 ? malloc((size_t)n + 1) : NULL;
    if (s && fread(s, 1, (size_t)n, fp) != (size_t)n) { free(s); s = NULL; }
    if (s) s[n] = 0;
    fclose(fp);
    return s;
}

static GLuint load_texture(const char *path, int repeat, float mean[3])
{
    int w = 0, h = 0;
    unsigned char *px = png_load(path, &w, &h);
    if (!px) return 0;
    if (mean) {   /* the image's mean colour, linear: the light it casts */
        double acc[3] = { 0, 0, 0 };
        for (int i = 0; i < w * h; i++) for (int k = 0; k < 3; k++) acc[k] += powf(px[(size_t)i * 4 + k] / 255.0f, 2.2f);
        for (int k = 0; k < 3; k++) mean[k] = (float)(acc[k] / (double)(w * h));
    }
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    free(px);
    return t;
}

/* a tube of TUBE_SIDES sides around segment a-b: 6 * TUBE_SIDES vertices of pos, normal, colour (10 floats) */
static int tube(float *out, const float *a, const float *b, float r, const float *col)
{
    float d[3], u[3], v[3], up[3] = { 0, 1, 0 };
    v3sub(b, a, d);
    if (v3len(d) < 1e-3f) return 0;
    v3norm(d);
    v3cross(d, up, u);
    if (v3len(u) < 1e-3f) { float x[3] = { 1, 0, 0 }; v3cross(d, x, u); }
    v3norm(u);
    v3cross(d, u, v);
    int n = 0;
    for (int s = 0; s < TUBE_SIDES; s++) {
        float a0 = 6.2831853f * (float)s / TUBE_SIDES, a1 = 6.2831853f * (float)(s + 1) / TUBE_SIDES;
        float n0[3], n1[3];
        for (int k = 0; k < 3; k++) { n0[k] = cosf(a0) * u[k] + sinf(a0) * v[k]; n1[k] = cosf(a1) * u[k] + sinf(a1) * v[k]; }
        const float *ends[6] = { a, b, b, a, b, a };
        const float *nrm[6] = { n0, n0, n1, n0, n1, n1 };
        for (int k = 0; k < 6; k++) {
            float *o = out + (size_t)n * 10;
            for (int j = 0; j < 3; j++) { o[j] = ends[k][j] + nrm[k][j] * r; o[3 + j] = nrm[k][j]; o[6 + j] = col[j]; }
            o[9] = 1;
            n++;
        }
    }
    return n;
}

static void unload(HleDress *d)
{
    for (int i = 0; i < d->nsigns; i++) if (d->signs[i].tex) glDeleteTextures(1, &d->signs[i].tex);
    d->nsigns = 0; d->tubeVerts = 0; d->nroad = 0;
    if (d->roadTex) glDeleteTextures(1, &d->roadTex);
    d->roadTex = 0;
    d->hasPrev = 0;
}

static void load(HleDress *d, int venue)
{
    unload(d);
    d->venue = venue;
    if (!d->resources) return;
    char path[1200];
    snprintf(path, sizeof path, "%s/dress/track%d.json", d->resources, venue + 1);
    char *text = read_text(path);
    if (!text) return;
    Js *j = json_parse(text);
    free(text);
    if (!j) { fprintf(stderr, "[dress] %s: not JSON\n", path); return; }
    const Js *ne = json_get(j, "neon");
    int segs = 0;
    for (int i = 0; ne && ne->type == JS_ARR && i < ne->n; i++) {
        const Js *pts = json_get(&ne->kids[i], "points");
        if (pts && pts->type == JS_ARR && pts->n > 1) segs += pts->n - 1;
    }
    float *buf = segs ? malloc(sizeof(float) * 10 * 6 * TUBE_SIDES * (size_t)segs) : NULL;
    int nv = 0;
    for (int i = 0; buf && i < ne->n; i++) {
        const Js *t = &ne->kids[i], *pts = json_get(t, "points");
        float col[3] = { 0.1f, 0.9f, 1.0f };
        js_vec(json_get(t, "colour"), col, 3);
        float r = (float)json_num(json_get(t, "radius"), 3), in = (float)json_num(json_get(t, "intensity"), 1);
        for (int k = 0; k < 3; k++) col[k] *= in;
        for (int k = 0; pts && pts->type == JS_ARR && k + 1 < pts->n; k++) {
            float a[3], b[3];
            if (js_vec(&pts->kids[k], a, 3) && js_vec(&pts->kids[k + 1], b, 3)) nv += tube(buf + (size_t)nv * 10, a, b, r, col);
        }
    }
    if (nv) {
        glBindVertexArray(d->tubeVao);
        glBindBuffer(GL_ARRAY_BUFFER, d->tubeVbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(float) * 10 * (size_t)nv), buf, GL_STATIC_DRAW);
        glBindVertexArray(0);
    }
    free(buf);
    d->tubeVerts = nv;
    const Js *si = json_get(j, "signs");
    for (int i = 0; si && si->type == JS_ARR && i < si->n && d->nsigns < MAX_SIGNS; i++) {
        const Js *t = &si->kids[i], *art = json_get(t, "art");
        Sign *s = &d->signs[d->nsigns];
        memset(s, 0, sizeof *s);
        if (!art || art->type != JS_STR || !js_vec(json_get(t, "centre"), s->centre, 3) || !js_vec(json_get(t, "normal"), s->normal, 3) ||
            !js_vec(json_get(t, "size"), s->size, 2)) continue;
        s->intensity = (float)json_num(json_get(t, "intensity"), 1.6);
        snprintf(path, sizeof path, "%s/dress/art/%s.png", d->resources, art->str);
        s->tex = load_texture(path, 0, s->mean);
        if (s->tex) d->nsigns++;
    }
    const Js *ro = json_get(j, "road");
    for (int i = 0; ro && ro->type == JS_ARR && i < ro->n && d->nroad < HLE_DRESS_MAX_ROAD; i++) {
        float a[2], b[2];
        if (!js_vec(json_get(&ro->kids[i], "from"), a, 2) || !js_vec(json_get(&ro->kids[i], "to"), b, 2)) continue;
        float dx = b[0] - a[0], dz = b[1] - a[1], l = sqrtf(dx * dx + dz * dz);
        if (l < 1) continue;
        float *r = d->road[d->nroad];
        r[0] = (a[0] + b[0]) / 2; r[1] = (a[1] + b[1]) / 2; r[2] = l / 2; r[3] = (float)json_num(json_get(&ro->kids[i], "width"), 600) / 2;
        d->roadDir[d->nroad][0] = dx / l; d->roadDir[d->nroad][1] = dz / l;
        d->nroad++;
    }
    if (d->nroad) {
        snprintf(path, sizeof path, "%s/dress/road.png", d->resources);
        d->roadTex = load_texture(path, 1, NULL);
        if (!d->roadTex) d->nroad = 0;
    }
    json_free(j);
    fprintf(stderr, "[dress] track %d: %d tube vertices, %d signs, %d road segments\n", venue + 1, nv, d->nsigns, d->nroad);
}

HleDress *hle_dress_new(const char *resources)
{
    HleDress *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->resources = resources ? strdup(resources) : NULL;
    d->venue = -1;
    d->prog = gl_program("hle dress", dress_vs, dress_fs);
    if (!d->prog) { free(d->resources); free(d); return NULL; }
    d->locMvp = glGetUniformLocation(d->prog, "u_mvp"); d->locPrev = glGetUniformLocation(d->prog, "u_prev");
    d->locJitter = glGetUniformLocation(d->prog, "u_jitter"); d->locMirror = glGetUniformLocation(d->prog, "u_mirror");
    d->locMode = glGetUniformLocation(d->prog, "u_mode"); d->locColour = glGetUniformLocation(d->prog, "u_colour");
    d->locArt = glGetUniformLocation(d->prog, "u_art");
    GLuint vaos[2], vbos[2];
    glGenVertexArrays(2, vaos); glGenBuffers(2, vbos);
    d->tubeVao = vaos[0]; d->signVao = vaos[1]; d->tubeVbo = vbos[0]; d->signVbo = vbos[1];
    for (int k = 0; k < 2; k++) {
        glBindVertexArray(vaos[k]);
        glBindBuffer(GL_ARRAY_BUFFER, vbos[k]);
        glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 40, (const void *)0);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 40, (const void *)12);
        glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 40, (const void *)24);
    }
    glBindVertexArray(0);
    return d;
}

void hle_dress_free(HleDress *d)
{
    if (!d) return;
    unload(d);
    if (d->prog) glDeleteProgram(d->prog);
    GLuint vaos[2] = { d->tubeVao, d->signVao }, vbos[2] = { d->tubeVbo, d->signVbo };
    glDeleteVertexArrays(2, vaos); glDeleteBuffers(2, vbos);
    free(d->resources);
    free(d);
}

/* the dressing (game world) -> draw list transform of a frame space (column-major 4x4) */
static void track_to_frame(const HleFrameSpace *sp, float m[16], float *det)
{
    const float S = HLE_FRAME_SPACE_SCALE;
    memset(m, 0, sizeof(float) * 16);
    m[0] = S * sp->xSign; m[5] = S; m[10] = S; m[15] = 1;
    m[12] = -sp->eye[0] * S * sp->xSign; m[13] = -sp->eye[1] * S; m[14] = -sp->eye[2] * S;
    *det = sp->xSign;
}

static void m4mul(const float a[16], const float b[16], float out[16])
{
    float t[16];
    for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) {
        float s = 0;
        for (int k = 0; k < 4; k++) s += a[k * 4 + r] * b[c * 4 + k];
        t[c * 4 + r] = s;
    }
    memcpy(out, t, sizeof t);
}

int hle_dress_draw(HleDress *d, const HleFrameSpace *space, int venue, const float vp[16], const float jitter[2], HleDressRoad *road)
{
    if (road) memset(road, 0, sizeof *road);
    if (!d) return 0;
    if (venue != d->venue) load(d, venue);
    float tr[16], det = 1;
    if (!space || (!d->tubeVerts && !d->nsigns && !d->nroad)) { d->hasPrev = 0; return 0; }
    track_to_frame(space, tr, &det);
    float mvp[16];
    m4mul(vp, tr, mvp);
    if (!d->hasPrev) memcpy(d->prevMvp, mvp, sizeof mvp);
    if (d->tubeVerts || d->nsigns) {
        glUseProgram(d->prog);
        glUniformMatrix4fv(d->locMvp, 1, GL_FALSE, mvp);
        glUniformMatrix4fv(d->locPrev, 1, GL_FALSE, d->prevMvp);
        glUniform2f(d->locJitter, jitter[0], jitter[1]);
        glUniform1f(d->locMirror, det < 0 ? -1.0f : 1.0f);
        glUniform1i(d->locArt, 0);
        glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glDepthMask(GL_TRUE);
        glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
        if (d->tubeVerts) {
            glUniform1i(d->locMode, 0);
            glBindVertexArray(d->tubeVao);
            glDrawArrays(GL_TRIANGLES, 0, d->tubeVerts);
        }
        if (d->nsigns) {
            glUniform1i(d->locMode, 1);
            glBindVertexArray(d->signVao);
            glBindBuffer(GL_ARRAY_BUFFER, d->signVbo);
            glActiveTexture(GL_TEXTURE0);
            for (int i = 0; i < d->nsigns; i++) {
                const Sign *s = &d->signs[i];
                float up[3] = { 0, 1, 0 }, back[3] = { -s->normal[0], -s->normal[1], -s->normal[2] }, rt[3];
                v3cross(back, up, rt);   /* the viewer's right, looking at the sign */
                v3norm(rt);
                float hw = s->size[0] / 2, hh = s->size[1] / 2, q[6][10];
                const float corner[6][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, -1 }, { 1, 1 }, { -1, 1 } };
                for (int k = 0; k < 6; k++) {
                    for (int j = 0; j < 3; j++) { q[k][j] = s->centre[j] + rt[j] * hw * corner[k][0] + up[j] * hh * corner[k][1]; q[k][3 + j] = s->normal[j]; }
                    q[k][6] = (corner[k][0] + 1) / 2; q[k][7] = (1 - corner[k][1]) / 2; q[k][8] = 0; q[k][9] = 0;
                }
                glBufferData(GL_ARRAY_BUFFER, sizeof q, q, GL_STREAM_DRAW);
                glUniform4f(d->locColour, s->intensity, 0, 0, 0);
                glBindTexture(GL_TEXTURE_2D, s->tex);
                glDrawArrays(GL_TRIANGLES, 0, 6);
            }
            glBindTexture(GL_TEXTURE_2D, 0);
        }
        glBindVertexArray(0);
        glUseProgram(0);
    }
    memcpy(d->prevMvp, mvp, sizeof mvp);
    d->hasPrev = 1;
    if (road) {   /* each sign's light: from just in front of its face, as far as its size carries */
        for (int i = 0; i < d->nsigns && road->nlights < HLE_DRESS_MAX_LIGHTS; i++) {
            const Sign *sg = &d->signs[i];
            float p[4] = { sg->centre[0] + sg->normal[0] * 2, sg->centre[1] + sg->normal[1] * 2 - sg->size[1] * 0.25f, sg->centre[2] + sg->normal[2] * 2, 1 }, q[4];
            for (int r = 0; r < 4; r++) q[r] = tr[r] * p[0] + tr[4 + r] * p[1] + tr[8 + r] * p[2] + tr[12 + r];
            float *L = road->light[road->nlights], *C = road->lightColour[road->nlights];
            float area = sg->size[0] * sg->size[1];
            L[0] = q[0]; L[1] = q[1]; L[2] = q[2]; L[3] = (8.0f + sqrtf(area) * 1.6f) * HLE_FRAME_SPACE_SCALE;   /* reach (draw-list units) */
            for (int k = 0; k < 3; k++) C[k] = sg->mean[k] * sg->intensity * 4.0f;
            C[3] = 0;
            road->nlights++;
        }
    }
    if (road && d->nroad && d->roadTex) {   /* the draw list -> dressing transform for the light pass's road material */
        float inv[16];
        /* tr is R (scaled rotation) and a translation: invert the 3x3 by its adjugate */
        const float *m = tr;
        float a = m[0], b = m[4], c = m[8], e = m[1], f2 = m[5], g = m[9], h = m[2], i2 = m[6], k = m[10];
        float dt = a * (f2 * k - g * i2) - b * (e * k - g * h) + c * (e * i2 - f2 * h);
        if (fabsf(dt) > 1e-12f) {
            float r[9] = { (f2 * k - g * i2) / dt, (c * i2 - b * k) / dt, (b * g - c * f2) / dt,
                           (g * h - e * k) / dt, (a * k - c * h) / dt, (c * e - a * g) / dt,
                           (e * i2 - f2 * h) / dt, (b * h - a * i2) / dt, (a * f2 - b * e) / dt };   /* rows */
            memset(inv, 0, sizeof inv);
            for (int row = 0; row < 3; row++) {
                for (int col = 0; col < 3; col++) inv[col * 4 + row] = r[row * 3 + col];
                inv[12 + row] = -(r[row * 3] * m[12] + r[row * 3 + 1] * m[13] + r[row * 3 + 2] * m[14]);
            }
            inv[15] = 1;
            memcpy(road->relToTrack, inv, sizeof inv);
            road->count = d->nroad;
            for (int s = 0; s < d->nroad; s++) {
                memcpy(road->box[s], d->road[s], sizeof d->road[s]);
                road->dir[s][0] = d->roadDir[s][0]; road->dir[s][1] = d->roadDir[s][1]; road->dir[s][2] = 0; road->dir[s][3] = 0;
            }
            road->tex = d->roadTex;
        }
    }
    return 1;
}
