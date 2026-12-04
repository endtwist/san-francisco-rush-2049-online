/* Rush2049-Win/src/hle_rebuild.c — a rebuilt stretch of track environment for the high-quality look (GL / WebGL 2; view only: drawn
 * by the renderer into the look's scene targets, never seen by the game, its collision or its state).
 *
 * Where a track has one (<resources>/rebuild/track<N>_stretch.json, N = venue + 1; tools/rebuild/), the look draws the rebuilt stretch
 * INSTEAD OF the N64 scenery inside it: one resolution, one material language and one lighting solution (tiling PBR albedo at one
 * texel density, light baked into a lightmap with Cycles), where the dressing (hle_dress.c) only added to the N64 walls.
 *   the corridor   the stretch's centre line (stations: x, y, z, arc length) and a half width: inside it, between s0 and s1, every
 *                  N64 world triangle of the 3D view is hidden (its three vertices collapsed in a copy of the frame's vertices that only
 *                  the look's scene pass draws), except the race furniture the rebuild keeps (keep_keys) and ground the rebuild did not
 *                  rebuild (an up-facing triangle near the road's height whose texture is not one of rebuilt_ground_keys); the N64
 *                  trees inside it (hle_forest.c kinds) are hidden as whole draws. Past the stretch's end, a widening vista
 *                  (vista: start, length, half width, spread) hides the N64 buildings too (not its roads and pavements): the rebuild's
 *                  backdrop stands there. Elsewhere the N64 scenery stays.
 *   the meshes     <resources>/rebuild/track<N>_rebuild.glb (hle_glb.c): metres, y up, (x, y, z) = ((ox - gx), gy - oy, gz - oz) * 0.3048
 *                  around the stretch's origin (tools/rebuild/common.py); TEXCOORD_1 the lightmap uv, COLOR_0 a prop's baked light;
 *                  material names give the class: road_* the wet road (the look's reflections), emit_* emissive (extras.rhle_emit its
 *                  strength), cut_* alpha cut out, others plain
 *   the lightmap   <resources>/rebuild/track<N>_lightmap_<k>.jpg, 2 x 2 tiles, the light / 16 sRGB-encoded (an sRGB texture: linear when
 *                  sampled), decoded and compressed one tile at a time (load_lightmap)
 * The rebuilt road keeps the N64 road's triangles exactly (the cars sit on it as on the original), and it is drawn before the game's
 * scene, so the game's own decals (the cars' shadows, tyre marks) and the cars land on it depth-tested.
 *   the replaced   (optional, "replaced" in the stretch's JSON: tools/rebuild/oneframe_replaced.py) the exact N64 triangles a rebuilt scene
 *                  stands in for, as texture key and centroid (game feet): when present, the look hides exactly those (a triangle of the
 *                  same key whose centroid is within 0.25 ft of one of them; a tree draw with any of them as a whole) instead of
 *                  everything in the corridor, and the stretch is active without its GL meshes (render2 draws the rebuilt world; the
 *                  corridor still says where the camera is inside it)
 *                  "replaced_any_key": keys whose replaced faces go whatever texture draws them (an animated piece: the chevron board)
 * RUSH_REBUILD=0 turns it off; RUSH_REBUILD_EXPOSURE scales its light (default 1). High quality only; Original is untouched. */
#include "hle_internal.h"
#include "hle_glb.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the stretch's images are JPEG (colour) or PNG (alpha), decoded here; uploaded as BC1 / BC3 where the GPU takes S3TC (compressed
 * on load: a quarter / half of RGBA8's memory), RGBA8 otherwise. Rush2049-Win/third_party/stb: public domain / MIT. */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_ASSERT(x) ((void)0)
#include "../third_party/stb/stb_image.h"
#define STB_DXT_IMPLEMENTATION
#include "../third_party/stb/stb_dxt.h"

#ifndef GL_SRGB8_ALPHA8
#define GL_SRGB8_ALPHA8 0x8C43
#endif
#ifndef GL_COMPRESSED_SRGB_S3TC_DXT1_EXT
#define GL_COMPRESSED_SRGB_S3TC_DXT1_EXT 0x8C4C
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT 0x8C4F
#endif
#ifndef GL_TEXTURE_MAX_LEVEL
#define GL_TEXTURE_MAX_LEVEL 0x813D
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif

enum { MAX_STATIONS = 512, MAX_KEYS = 64, CELL_FT = 4, VERT_FLOATS = 13 };
static const float FT = 0.3048f;


typedef struct {
    GLuint vao, vbo, ibo;
    int count;
    int tex;            /* index in the textures, -1 none */
    int kind;           /* 0 plain, 1 road, 2 emissive, 3 cut out */
    int lit;            /* 1 lightmap, 2 vertex light, 0 ambient */
    int cut;            /* alpha cut out (a decal: cracks, puddles, worn paint; leaves) */
    float wet;          /* a road surface's wetness (the look's reflections): puddle 1, rut 0.75, asphalt 0.45, a dry patch 0.2 */
    float factor[4], emit;
    float lo[3], hi[3]; /* bounds, glb space */
} Prim;

struct HleRebuild {
    char *resources;
    int venue;                          /* loaded for (-1 none) */
    int active;                         /* the venue has a stretch and its meshes loaded */
    float origin[3], s0, s1, halfWidth;
    float vista[4];                     /* start, length, half width, spread (feet; 0 length: none) */
    float st[MAX_STATIONS][4]; int nst;
    uint64_t ground[MAX_KEYS]; int nground;
    uint64_t keep[MAX_KEYS]; int nkeep;
    unsigned char *mask; int mw, mh; float mx0, mz0;   /* the corridor, CELL_FT cells over x, z */
    float *cellY;                                       /* the road's height at each cell (the nearest station's) */
    Prim *prims; int nprims;
    GLuint *tex; int ntex;
    GLuint lightmap;
    GLuint prog; GLint locCut, locWet, locMvp, locPrev, locJitter, locNormalM, locKind, locLit, locFactor, locEmit, locExposure, locAlb, locLm, locHasTex;
    float prevMvp[16]; int hasPrev;
    uint8_t *verts; size_t vertsCap;    /* the frame's vertices with the stretch's triangles collapsed */
    struct { uint64_t key; float c[3]; } *rep; int nrep;   /* the replaced triangles (optional) */
    int *repHead, *repNext; int repBuckets;                 /* their hash on (key, 1 ft cell) */
    uint64_t anyKey[MAX_KEYS]; int nanyKey;                 /* replaced keys whose faces go whatever texture draws them (animated) */
    float exposure;
};

static const char *rb_vs =
"layout(location = 0) in vec3 a_pos;\n"
"layout(location = 1) in vec3 a_normal;\n"
"layout(location = 2) in vec2 a_uv;\n"
"layout(location = 3) in vec2 a_uv1;\n"
"layout(location = 4) in vec3 a_light;\n"
"uniform mat4 u_mvp, u_prev;\n"          /* glb -> the look's clip (z' = (z + w) / 2), now and 1/60 s earlier */
"uniform mat3 u_normalM;\n"              /* glb -> draw-list normals */
"uniform vec2 u_jitter;\n"
"out vec2 v_uv, v_uv1; out vec3 v_light, v_normal; out vec4 v_cur, v_prev; out float v_z, v_w;\n"
"void main() {\n"
"    vec4 p = u_mvp * vec4(a_pos, 1.0);\n"
"    v_cur = p; v_prev = u_prev * vec4(a_pos, 1.0);\n"
"    v_uv = a_uv; v_uv1 = a_uv1; v_light = a_light; v_normal = u_normalM * a_normal;\n"
"    v_z = p.z; v_w = p.w;\n"
"    p.xy += u_jitter * p.w;\n"
"    p.z = 0.0;\n"
"    gl_Position = p;\n"
"}\n";

static const char *rb_fs =
"in vec2 v_uv, v_uv1; in vec3 v_light, v_normal; in vec4 v_cur, v_prev; in float v_z, v_w;\n"
"uniform int u_kind, u_lit, u_hasTex, u_cut;\n"
"uniform float u_wet;\n"   /* kind: 0 plain, 1 road, 2 emissive, 3 cut out; lit: 1 lightmap, 2 vertex light, 0 ambient */
"uniform vec4 u_factor;\n"
"uniform float u_emit, u_exposure;\n"
"uniform sampler2D u_albedo, u_lightmap;\n"
"layout(location = 0) out vec4 o_color;\n"
"layout(location = 1) out vec4 o_normal;\n"
"layout(location = 2) out vec4 o_motion;\n"
"vec3 enc(vec3 x) { return mix(pow(max(x, 0.0), vec3(1.0 / 2.2)), x, step(1.0, x)); }\n"   /* the inverse of the look's look_linear */
"void main() {\n"
"    gl_FragDepth = clamp(v_z / v_w, 0.0, 1.0);\n"
"    vec4 a = u_hasTex != 0 ? texture(u_albedo, v_uv) : vec4(1.0);\n"   /* sRGB texture: linear */
"    if ((u_kind == 3 || u_cut != 0) && a.a < 0.5) discard;\n"
"    vec3 alb = a.rgb * u_factor.rgb;\n"
"    vec3 c; float mat = 2.0;\n"
"    if (u_kind == 2) {\n"
"        c = alb * u_emit * 0.35 * u_exposure;\n"
"        float m = max(c.r, max(c.g, c.b));\n"
"        mat = 2.1 + 0.35 * clamp(m * 0.6, 0.0, 1.0);\n"   /* the look's emissive material: the bloom and the reflections take it */
"    } else {\n"
"        vec3 L;\n"
"        if (u_lit == 1) L = texture(u_lightmap, v_uv1).rgb * 16.0;\n"
"        else if (u_lit == 2) L = v_light;\n"
"        else L = vec3(0.05, 0.06, 0.09);\n"
"        L += vec3(0.010, 0.010, 0.018);\n"   /* a little sky bounce everywhere: nothing the player drives through goes black */
"        c = alb * L * u_exposure;\n"
"        if (u_kind == 1) {\n"   /* the wet road; its wetness in the material code (2.03 .. 2.07, hle_look.c look_wetf), broken up by the asphalt's own grain */
"            float grain = dot(a.rgb, vec3(0.3, 0.6, 0.1));\n"
"            float w = clamp(u_wet * (1.25 - grain * 1.6), 0.0, 1.0);\n"
"            mat = 2.03 + 0.04 * w;\n"
"        }\n"   /* the wet road (hle_look.c look_road) */
"    }\n"
"    vec3 n = normalize(v_normal);\n"
"    if (!gl_FrontFacing) n = -n;\n"
"    vec2 motion = (v_cur.xy / v_cur.w - v_prev.xy / v_prev.w) * 0.5;\n"
"    o_color = vec4(enc(c), 1.0);\n"
"    o_normal = vec4(n * 0.5 + 0.5, 1.0);\n"
"    o_motion = vec4(motion, mat, 1.0);\n"
"}\n";

static char *read_text(const char *path)
{
    size_t n = 0;
    unsigned char *d = read_file(path, &n);
    if (!d) return NULL;
    char *s = realloc(d, n + 1);
    if (!s) { free(d); return NULL; }
    s[n] = 0;
    return s;
}

static uint64_t parse_key(const char *s) { return (uint64_t)strtoull(s, NULL, 16); }

static int key_in(const uint64_t *k, int n, uint64_t key) { for (int i = 0; i < n; i++) if (k[i] == key) return 1; return 0; }

/* the corridor mask: a cell is inside when its centre is within halfWidth of the centre line between s0 and s1 */
static void build_mask(HleRebuild *b)
{
    float x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
    for (int i = 0; i < b->nst; i++) {
        x0 = fminf(x0, b->st[i][0]); x1 = fmaxf(x1, b->st[i][0]); z0 = fminf(z0, b->st[i][2]); z1 = fmaxf(z1, b->st[i][2]);
    }
    x0 -= b->halfWidth; x1 += b->halfWidth; z0 -= b->halfWidth; z1 += b->halfWidth;
    /* the vista: past the last station along its heading */
    const float *ea = b->st[b->nst - 2], *eb = b->st[b->nst - 1];
    float hx = eb[0] - ea[0], hz = eb[2] - ea[2], hl = sqrtf(hx * hx + hz * hz);
    if (hl > 0) { hx /= hl; hz /= hl; }
    if (b->vista[1] > 0 && hl > 0) {
        float far = b->vista[0] + b->vista[1], w = b->vista[2] + b->vista[3] * b->vista[1];
        float fx = eb[0] + hx * far, fz = eb[2] + hz * far;
        x0 = fminf(x0, fminf(fx - w, eb[0] - w)); x1 = fmaxf(x1, fmaxf(fx + w, eb[0] + w));
        z0 = fminf(z0, fminf(fz - w, eb[2] - w)); z1 = fmaxf(z1, fmaxf(fz + w, eb[2] + w));
    }
    b->mw = (int)((x1 - x0) / CELL_FT) + 1; b->mh = (int)((z1 - z0) / CELL_FT) + 1;
    b->mx0 = x0; b->mz0 = z0;
    b->mask = calloc((size_t)b->mw * (size_t)b->mh, 1);
    b->cellY = calloc((size_t)b->mw * (size_t)b->mh, sizeof(float));
    if (!b->mask || !b->cellY) return;
    for (int j = 0; j < b->mh; j++)
        for (int i = 0; i < b->mw; i++) {
            float px = x0 + (i + 0.5f) * CELL_FT, pz = z0 + (j + 0.5f) * CELL_FT;
            float best = 1e30f, bs = 0, by = 0;
            for (int k = 0; k + 1 < b->nst; k++) {
                const float *a = b->st[k], *c = b->st[k + 1];
                float dx = c[0] - a[0], dz = c[2] - a[2], l2 = dx * dx + dz * dz;
                float t = l2 > 0 ? ((px - a[0]) * dx + (pz - a[2]) * dz) / l2 : 0;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                float qx = a[0] + dx * t - px, qz = a[2] + dz * t - pz, d2 = qx * qx + qz * qz;
                if (d2 < best) { best = d2; bs = a[3] + (c[3] - a[3]) * t; by = a[1] + (c[1] - a[1]) * t; }
            }
            size_t at = (size_t)j * (size_t)b->mw + (size_t)i;
            b->mask[at] = best <= b->halfWidth * b->halfWidth && bs >= b->s0 && bs <= b->s1;
            b->cellY[at] = by;
            if (!b->mask[at] && b->vista[1] > 0 && hl > 0) {
                float ax = (px - eb[0]) * hx + (pz - eb[2]) * hz, lat = fabsf(-(px - eb[0]) * hz + (pz - eb[2]) * hx);
                float d = ax - b->vista[0];
                if (d > 0 && d < b->vista[1] && lat < b->vista[2] + b->vista[3] * d) b->mask[at] = 2;
            }
        }
}

static int inside(const HleRebuild *b, float x, float z, float *roadY)
{
    int i = (int)floorf((x - b->mx0) / CELL_FT), j = (int)floorf((z - b->mz0) / CELL_FT);
    if (i < 0 || j < 0 || i >= b->mw || j >= b->mh) return 0;
    size_t at = (size_t)j * (size_t)b->mw + (size_t)i;
    if (roadY) *roadY = b->cellY[at];
    return b->mask[at];
}

static int s3tc = -1;   /* the GPU takes sRGB S3TC (desktop GL: EXT_texture_compression_s3tc + EXT_texture_sRGB; WebGL: _s3tc_srgb) */
static long g_gpuBytes;  /* texture memory of the stretch (bytes, all mip levels) */

static int has_s3tc(void)
{
    if (s3tc >= 0) return s3tc;
    s3tc = 0;
    const char *off = getenv("RUSH_REBUILD_S3TC");
    if (off && *off == '0') return s3tc;
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    int dxt = 0, srgb = 0;
    for (GLint i = 0; i < n; i++) {
        const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (!e) continue;
        if (strstr(e, "s3tc_srgb") || strstr(e, "texture_sRGB")) srgb = 1;
        if (strstr(e, "texture_compression_s3tc") || strstr(e, "compressed_texture_s3tc")) dxt = 1;
    }
    s3tc = dxt && srgb;
    return s3tc;
}

/* a 2x box filter (to the next mip level; odd sizes keep their last row / column) */
static unsigned char *half(const unsigned char *px, int w, int h, int *ow, int *oh)
{
    int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
    unsigned char *o = malloc((size_t)nw * nh * 4);
    if (!o) return NULL;
    for (int y = 0; y < nh; y++)
        for (int x = 0; x < nw; x++)
            for (int c = 0; c < 4; c++) {
                int x0 = x * 2 < w ? x * 2 : w - 1, x1 = x * 2 + 1 < w ? x * 2 + 1 : w - 1;
                int y0 = y * 2 < h ? y * 2 : h - 1, y1 = y * 2 + 1 < h ? y * 2 + 1 : h - 1;
                int sum = px[((size_t)y0 * w + x0) * 4 + c] + px[((size_t)y0 * w + x1) * 4 + c] + px[((size_t)y1 * w + x0) * 4 + c] +
                          px[((size_t)y1 * w + x1) * 4 + c];
                o[((size_t)y * nw + x) * 4 + c] = (unsigned char)((sum + 2) / 4);
            }
    *ow = nw; *oh = nh;
    return o;
}

/* one level as BC1 (alpha: BC3); the level's size a multiple of 4 */
static unsigned char *compress(const unsigned char *px, int w, int h, int alpha, size_t *bytes)
{
    int bw = (w + 3) / 4, bh = (h + 3) / 4, bs = alpha ? 16 : 8;
    unsigned char *o = malloc((size_t)bw * bh * bs);
    if (!o) return NULL;
    unsigned char blk[64];
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 4; x++) {
                    int sx = bx * 4 + x < w ? bx * 4 + x : w - 1, sy = by * 4 + y < h ? by * 4 + y : h - 1;
                    memcpy(blk + (y * 4 + x) * 4, px + ((size_t)sy * w + sx) * 4, 4);
                }
            stb_compress_dxt_block(o + ((size_t)by * bw + bx) * bs, blk, alpha, STB_DXT_HIGHQUAL);
        }
    *bytes = (size_t)bw * bh * bs;
    return o;
}

static GLuint upload(unsigned char *px, int w, int h, int srgb, int repeat, float aniso, int alpha)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    if (srgb && has_s3tc() && w % 4 == 0 && h % 4 == 0) {
        int lw = w, lh = h, level = 0;
        unsigned char *cur = px;
        for (;;) {
            size_t n = 0;
            unsigned char *c = compress(cur, lw, lh, alpha, &n);
            if (c) glCompressedTexImage2D(GL_TEXTURE_2D, level, alpha ? GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT : GL_COMPRESSED_SRGB_S3TC_DXT1_EXT, lw, lh, 0, (GLsizei)n, c);
            free(c);
            g_gpuBytes += (long)n;
            if (lw <= 4 || lh <= 4) break;
            int nw, nh;
            unsigned char *nx = half(cur, lw, lh, &nw, &nh);
            if (cur != px) free(cur);
            if (!nx) break;
            cur = nx; lw = nw; lh = nh; level++;
        }
        if (cur != px) free(cur);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, level);
    } else {
        glTexImage2D(GL_TEXTURE_2D, 0, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glGenerateMipmap(GL_TEXTURE_2D);
        g_gpuBytes += (long)w * h * 4 * 4 / 3;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    if (aniso > 1) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, aniso);
    glBindTexture(GL_TEXTURE_2D, 0);
    return t;
}

/* the lightmap: track<N>_lightmap_<k>.jpg, 2 x 2 tiles (row major, top first) of one square texture. Each tile is decoded, compressed
 * (BC1, with its mip levels) and uploaded into its place on its own, then freed: the whole texture is never held decoded (a 4096
 * square RGBA8 image is 64 MB, half the view zone the renderer has on the web). Without S3TC: RGBA8 tiles, the mips by the GPU. */
static long g_peak, g_live;
static void track(long d) { g_live += d; if (g_live > g_peak) g_peak = g_live; }

static GLuint load_lightmap(const char *res, int venue, int *ow, int *oh)
{
    char path[1200];
    GLuint t = 0;
    int T = 0, levels = 1, comp = has_s3tc();
    for (int k = 0; k < 4; k++) {
        snprintf(path, sizeof path, "%s/rebuild/track%d_lightmap_%d.jpg", res, venue + 1, k);
        size_t len = 0;
        unsigned char *file = read_file(path, &len);
        if (!file) break;
        track((long)len);
        int w = 0, h = 0, nc = 0;
        unsigned char *px = stbi_load_from_memory(file, (int)len, &w, &h, &nc, 4);
        free(file); track(-(long)len);
        if (!px) break;
        track((long)w * h * 4);
        if (!t) {
            T = w;
            for (int s = T; s > 4; s /= 2) levels++;
            glGenTextures(1, &t);
            glBindTexture(GL_TEXTURE_2D, t);
            if (comp) glTexStorage2D(GL_TEXTURE_2D, levels, GL_COMPRESSED_SRGB_S3TC_DXT1_EXT, 2 * T, 2 * T);
            else glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB8_ALPHA8, 2 * T, 2 * T, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            g_gpuBytes += comp ? (long)(2 * T) * (2 * T) / 2 * 4 / 3 : (long)(2 * T) * (2 * T) * 4 * 4 / 3;
            *ow = *oh = 2 * T;
        }
        glBindTexture(GL_TEXTURE_2D, t);
        int ox = (k % 2) * T, oy = (k / 2) * T;   /* the tile's place: row 0 of an image is v 1 (glTF uv: v down), as one upload of the whole would be */
        if (w == T && h == T && comp) {
            unsigned char *cur = px;
            int lw = w, lh = h;
            for (int level = 0; level < levels; level++) {
                size_t n = 0;
                unsigned char *c = compress(cur, lw, lh, 0, &n);
                if (c) { track((long)n); glCompressedTexSubImage2D(GL_TEXTURE_2D, level, ox >> level, oy >> level, lw, lh, GL_COMPRESSED_SRGB_S3TC_DXT1_EXT, (GLsizei)n, c); free(c); track(-(long)n); }
                if (level + 1 >= levels) break;
                int nw, nh;
                unsigned char *nx = half(cur, lw, lh, &nw, &nh);
                if (nx) track((long)nw * nh * 4);
                if (cur != px) { free(cur); track(-(long)lw * lh * 4); }
                if (!nx) break;
                cur = nx; lw = nw; lh = nh;
            }
            if (cur != px) { free(cur); track(-(long)lw * lh * 4); }
        } else if (w == T && h == T) {
            glTexSubImage2D(GL_TEXTURE_2D, 0, ox, oy, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
        }
        stbi_image_free(px); track(-(long)w * h * 4);
    }
    if (t) {
        if (!comp) glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    return t;
}

/* an image of the model (embedded or a sibling file), decoded: RGBA8, *alpha when any texel is not opaque */
static unsigned char *model_image(const HleGlbModel *m, int image, int *w, int *h, int *alpha)
{
    if (image < 0 || image >= m->nimages) return NULL;
    unsigned char *px = NULL;
    int n = 0;
    if (m->imageUri && m->imageUri[image]) {
        char path[1400];
        snprintf(path, sizeof path, "%s/%s", m->folder ? m->folder : ".", m->imageUri[image]);
        size_t len = 0;
        unsigned char *d = read_file(path, &len);
        if (d) { px = stbi_load_from_memory(d, (int)len, w, h, &n, 4); free(d); }
    } else if (m->imageOffset[image] + m->imageLength[image] <= m->binLen) {
        px = stbi_load_from_memory(m->bin + m->imageOffset[image], (int)m->imageLength[image], w, h, &n, 4);
    }
    *alpha = 0;
    for (long i = 0; px && n == 4 && i < (long)*w * *h; i++) if (px[i * 4 + 3] < 250) { *alpha = 1; break; }
    return px;
}

#define REP_CELL(x) ((int)floorf(x))
static unsigned rep_hash(uint64_t key, int x, int y, int z)
{
    uint64_t h = key ^ ((uint64_t)(uint32_t)x * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)(uint32_t)y * 0xC2B2AE3D27D4EB4Full) ^ ((uint64_t)(uint32_t)z * 0x165667B19E3779F9ull);
    h ^= h >> 29; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 32;
    return (unsigned)h;
}

/* the replaced triangles: 'RPL1', u32 count, count x (u64 key, f32 x, y, z) */
static void load_replaced(HleRebuild *b, const char *path)
{
    size_t len = 0;
    unsigned char *d = read_file(path, &len);
    if (!d) { fprintf(stderr, "[rebuild] %s: not found\n", path); return; }
    uint32_t n = 0;
    if (len >= 8 && !memcmp(d, "RPL1", 4)) memcpy(&n, d + 4, 4);
    if (!n || len < 8 + (size_t)n * 20) { fprintf(stderr, "[rebuild] %s: not a replaced list\n", path); free(d); return; }
    b->rep = malloc((size_t)n * sizeof *b->rep);
    b->repBuckets = 1; while (b->repBuckets < (int)n * 2) b->repBuckets <<= 1;
    b->repHead = malloc((size_t)b->repBuckets * sizeof(int)); b->repNext = malloc((size_t)n * sizeof(int));
    if (!b->rep || !b->repHead || !b->repNext) { free(d); return; }
    for (int i = 0; i < b->repBuckets; i++) b->repHead[i] = -1;
    for (uint32_t i = 0; i < n; i++) {
        memcpy(&b->rep[i].key, d + 8 + (size_t)i * 20, 8);
        memcpy(b->rep[i].c, d + 8 + (size_t)i * 20 + 8, 12);
        unsigned h = rep_hash(b->rep[i].key, REP_CELL(b->rep[i].c[0]), REP_CELL(b->rep[i].c[1]), REP_CELL(b->rep[i].c[2])) & (unsigned)(b->repBuckets - 1);
        b->repNext[i] = b->repHead[h]; b->repHead[h] = (int)i;
    }
    b->nrep = (int)n;
    free(d);
    fprintf(stderr, "[rebuild] %s: %d replaced triangles\n", path, b->nrep);
}

static int replaced(const HleRebuild *b, uint64_t key, float x, float y, float z)
{
    /* the same key; or, for an animated piece (its faces drawn with each frame's texture in turn: the chevron board), any key */
    for (int a = -1; a < b->nanyKey; a++) {
        uint64_t k = a < 0 ? key : b->anyKey[a];
        for (int dx = -1; dx <= 1; dx++) for (int dy = -1; dy <= 1; dy++) for (int dz = -1; dz <= 1; dz++) {
            unsigned h = rep_hash(k, REP_CELL(x) + dx, REP_CELL(y) + dy, REP_CELL(z) + dz) & (unsigned)(b->repBuckets - 1);
            for (int i = b->repHead[h]; i >= 0; i = b->repNext[i])
                if (b->rep[i].key == k && fabsf(b->rep[i].c[0] - x) < 0.25f && fabsf(b->rep[i].c[1] - y) < 0.25f && fabsf(b->rep[i].c[2] - z) < 0.25f)
                    return 1;
        }
    }
    return 0;
}

static void unload(HleRebuild *b)
{
    free(b->rep); b->rep = NULL; free(b->repHead); b->repHead = NULL; free(b->repNext); b->repNext = NULL; b->nrep = b->repBuckets = b->nanyKey = 0;
    for (int i = 0; i < b->nprims; i++) {
        glDeleteVertexArrays(1, &b->prims[i].vao);
        glDeleteBuffers(1, &b->prims[i].vbo); glDeleteBuffers(1, &b->prims[i].ibo);
    }
    free(b->prims); b->prims = NULL; b->nprims = 0;
    if (b->ntex) glDeleteTextures(b->ntex, b->tex);
    free(b->tex); b->tex = NULL; b->ntex = 0;
    if (b->lightmap) glDeleteTextures(1, &b->lightmap);
    b->lightmap = 0;
    free(b->mask); b->mask = NULL; free(b->cellY); b->cellY = NULL;
    b->nst = b->nground = b->nkeep = 0;
    b->active = 0; b->hasPrev = 0;
}

static void load(HleRebuild *b, int venue, float aniso)
{
    unload(b);
    b->venue = venue;
    if (!b->resources) return;
    char path[1200];
    snprintf(path, sizeof path, "%s/rebuild/track%d_stretch.json", b->resources, venue + 1);
    char *text = read_text(path);
    if (!text) return;
    Js *j = json_parse(text);
    free(text);
    if (!j) { fprintf(stderr, "[rebuild] %s: not JSON\n", path); return; }
    const Js *o = json_get(j, "origin"), *c = json_get(j, "centre"), *g = json_get(j, "rebuilt_ground_keys"), *k = json_get(j, "keep_keys");
    const Js *rp = json_get(j, "replaced"), *ak = json_get(j, "replaced_any_key");
    for (int i = 0; ak && ak->type == JS_ARR && i < ak->n && b->nanyKey < MAX_KEYS; i++)
        if (ak->kids[i].type == JS_STR) b->anyKey[b->nanyKey++] = parse_key(ak->kids[i].str);
    if (rp && rp->type == JS_STR) {
        char rpath[1200];
        snprintf(rpath, sizeof rpath, "%s/rebuild/%s", b->resources, rp->str);
        load_replaced(b, rpath);
    }
    for (int i = 0; o && o->type == JS_ARR && i < 3 && i < o->n; i++) b->origin[i] = (float)json_num(&o->kids[i], 0);
    b->s0 = (float)json_num(json_get(j, "s0"), 0); b->s1 = (float)json_num(json_get(j, "s1"), 0);
    b->halfWidth = (float)json_num(json_get(j, "half_width"), 200);
    const Js *vi = json_get(j, "vista");
    b->vista[0] = (float)json_num(json_get(vi, "start"), 0); b->vista[1] = (float)json_num(json_get(vi, "length"), 0);
    b->vista[2] = (float)json_num(json_get(vi, "half"), 0); b->vista[3] = (float)json_num(json_get(vi, "spread"), 0);
    for (int i = 0; c && c->type == JS_ARR && i < c->n && b->nst < MAX_STATIONS; i++) {
        const Js *e = &c->kids[i];
        if (e->type != JS_ARR || e->n < 4) continue;
        for (int q = 0; q < 4; q++) b->st[b->nst][q] = (float)json_num(&e->kids[q], 0);
        b->nst++;
    }
    for (int i = 0; g && g->type == JS_ARR && i < g->n && b->nground < MAX_KEYS; i++)
        if (g->kids[i].type == JS_STR) b->ground[b->nground++] = parse_key(g->kids[i].str);
    for (int i = 0; k && k->type == JS_ARR && i < k->n && b->nkeep < MAX_KEYS; i++)
        if (k->kids[i].type == JS_STR) b->keep[b->nkeep++] = parse_key(k->kids[i].str);
    json_free(j);
    if (b->nst < 2) return;
    /* the meshes */
    snprintf(path, sizeof path, "%s/rebuild/track%d_rebuild.glb", b->resources, venue + 1);
    HleGlbModel m;
    const char *err = NULL;
    if (hle_glb_read(path, &m, &err) != 0) {
        fprintf(stderr, "[rebuild] %s: %s\n", path, err ? err : "unreadable");
        if (b->nrep) { build_mask(b); b->active = b->mask != NULL; fprintf(stderr, "[rebuild] track %d: the replaced list only (render2 draws)\n", venue + 1); }
        return;
    }
    b->tex = calloc((size_t)(m.ntextures ? m.ntextures : 1), sizeof(GLuint));
    g_gpuBytes = 0; g_peak = g_live = 0;
    for (int t = 0; b->tex && t < m.ntextures; t++) {
        int w = 0, h = 0, alpha = 0;
        unsigned char *px = model_image(&m, m.textures[t].image, &w, &h, &alpha);
        if (px) { track((long)w * h * 4); b->tex[t] = upload(px, w, h, 1, 1, aniso, alpha); stbi_image_free(px); track(-(long)w * h * 4); }
    }
    b->ntex = m.ntextures;
    b->prims = calloc((size_t)(m.nprimitives ? m.nprimitives : 1), sizeof(Prim));
    long tris = 0;
    for (int i = 0; b->prims && i < m.nprimitives; i++) {
        const HleGlbPrimitive *p = &m.primitives[i];
        if (!p->vertexCount) continue;
        Prim *q = &b->prims[b->nprims];
        float *buf = malloc(sizeof(float) * VERT_FLOATS * (size_t)p->vertexCount);
        if (!buf) continue;
        q->lo[0] = q->lo[1] = q->lo[2] = 1e30f; q->hi[0] = q->hi[1] = q->hi[2] = -1e30f;
        for (int v = 0; v < p->vertexCount; v++) {
            const HleGlbVertex *s = &p->vertices[v];
            float *d = buf + (size_t)v * VERT_FLOATS;
            d[0] = s->px; d[1] = s->py; d[2] = s->pz; d[3] = s->nx; d[4] = s->ny; d[5] = s->nz; d[6] = s->u; d[7] = s->v;
            d[8] = p->uv1 ? p->uv1[2 * v] : 0; d[9] = p->uv1 ? p->uv1[2 * v + 1] : 0;
            d[10] = s->r; d[11] = s->g; d[12] = s->b;
            for (int a = 0; a < 3; a++) { q->lo[a] = fminf(q->lo[a], d[a]); q->hi[a] = fmaxf(q->hi[a], d[a]); }
        }
        glGenVertexArrays(1, &q->vao); glGenBuffers(1, &q->vbo); glGenBuffers(1, &q->ibo);
        glBindVertexArray(q->vao);
        glBindBuffer(GL_ARRAY_BUFFER, q->vbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(float) * VERT_FLOATS * (size_t)p->vertexCount), buf, GL_STATIC_DRAW);
        free(buf);
        const int stride = sizeof(float) * VERT_FLOATS;
        const int sizes[5] = { 3, 3, 2, 2, 3 }, offs[5] = { 0, 3, 6, 8, 10 };
        for (int a = 0; a < 5; a++) {
            glEnableVertexAttribArray((GLuint)a);
            glVertexAttribPointer((GLuint)a, sizes[a], GL_FLOAT, GL_FALSE, stride, (const void *)(size_t)(offs[a] * 4));
        }
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, q->ibo);
        if (p->indices) {
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint32_t) * (size_t)p->indexCount), p->indices, GL_STATIC_DRAW);
            q->count = p->indexCount;
        } else {
            uint32_t *seq = malloc(sizeof(uint32_t) * (size_t)p->vertexCount);
            for (int v = 0; seq && v < p->vertexCount; v++) seq[v] = (uint32_t)v;
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint32_t) * (size_t)p->vertexCount), seq, GL_STATIC_DRAW);
            free(seq);
            q->count = p->vertexCount;
        }
        glBindVertexArray(0);
        q->tex = p->texture;
        memcpy(q->factor, p->factor, sizeof q->factor);
        q->emit = p->emit;
        const char *name = p->material ? p->material : "";
        q->kind = p->emit > 0 || !strncmp(name, "emit_", 5) ? 2 : !strncmp(name, "road_", 5) ? 1 : (p->cut || !strncmp(name, "cut_", 4)) ? 3 : 0;
        if (q->kind == 2 && q->emit <= 0) q->emit = 4;
        q->lit = p->uv1 ? 1 : p->hasColor ? 2 : 0;
        q->cut = p->cut || !strncmp(name, "cut_", 4);
        q->wet = !strcmp(name, "road_puddle") ? 1.0f : !strcmp(name, "road_wear") ? 0.75f : !strcmp(name, "road_patch_dark") ? 0.55f :
                 !strcmp(name, "road_patch_light") ? 0.2f : 0.45f;
        tris += q->count / 3;
        b->nprims++;
    }
    hle_glb_free(&m);
    /* the lightmap */
    int w = 0, h = 0;
    b->lightmap = load_lightmap(b->resources, venue, &w, &h);
    build_mask(b);
    b->active = (b->nprims > 0 || b->nrep > 0) && b->mask != NULL;
    fprintf(stderr, "[rebuild] track %d: %d primitives, %ld triangles, %d textures, lightmap %dx%d, texture memory %.1f MB (%s), largest transient decode %.1f MB, corridor %d stations s %.0f..%.0f\n",
            venue + 1, b->nprims, tris, b->ntex, w, h, g_gpuBytes / 1048576.0, has_s3tc() ? "BC1/BC3" : "RGBA8", g_peak / 1048576.0, b->nst, b->s0, b->s1);
}

HleRebuild *hle_rebuild_new(const char *resources)
{
    HleRebuild *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->resources = resources ? strdup(resources) : NULL;
    b->venue = -1;
    const char *e = getenv("RUSH_REBUILD_EXPOSURE");
    b->exposure = e ? (float)atof(e) : 2.0f;   /* matched to the Blender stills (tools/rebuild parity: the game was a stop darker) */
    b->prog = gl_program("hle rebuild", rb_vs, rb_fs);
    if (!b->prog) { free(b->resources); free(b); return NULL; }
    GLuint p = b->prog;
    b->locMvp = glGetUniformLocation(p, "u_mvp"); b->locPrev = glGetUniformLocation(p, "u_prev");
    b->locJitter = glGetUniformLocation(p, "u_jitter"); b->locNormalM = glGetUniformLocation(p, "u_normalM");
    b->locKind = glGetUniformLocation(p, "u_kind"); b->locLit = glGetUniformLocation(p, "u_lit");
    b->locFactor = glGetUniformLocation(p, "u_factor"); b->locEmit = glGetUniformLocation(p, "u_emit");
    b->locExposure = glGetUniformLocation(p, "u_exposure"); b->locAlb = glGetUniformLocation(p, "u_albedo");
    b->locLm = glGetUniformLocation(p, "u_lightmap"); b->locHasTex = glGetUniformLocation(p, "u_hasTex");
    b->locCut = glGetUniformLocation(p, "u_cut"); b->locWet = glGetUniformLocation(p, "u_wet");
    return b;
}

void hle_rebuild_free(HleRebuild *b)
{
    if (!b) return;
    unload(b);
    if (b->prog) glDeleteProgram(b->prog);
    free(b->verts);
    free(b->resources);
    free(b);
}

int hle_rebuild_active(HleRebuild *b, int venue, float aniso)
{
    if (!b) return 0;
    if (venue != b->venue) load(b, venue, aniso);
    return b->active;
}

const uint8_t *hle_rebuild_hide(HleRebuild *b, const HleFrame *f, const uint8_t *verts, const unsigned char *scene, const unsigned char *carCall,
                                unsigned char *hidden, const HleFrameSpace *space)
{
    if (!b || !b->active || !f || !space || !verts) return NULL;
    size_t bytes = (size_t)f->nverts * HLE_VERTEX_STRIDE;
    if (bytes > b->vertsCap) {
        uint8_t *g = realloc(b->verts, bytes);
        if (!g) return NULL;
        b->verts = g; b->vertsCap = bytes;
    }
    memcpy(b->verts, verts, bytes);
    const float inv = 1.0f / HLE_FRAME_SPACE_SCALE;
    int any = 0;
    /* the vista hides the N64 buildings past the stretch's end only for an eye inside the corridor (the rebuild's backdrop stands for them
     * there); the lap itself runs through the vista's ground elsewhere (its tunnels, ramps and walls): with the eye there, nothing of it
     * is hidden (it left the camera in a pink void with the skyline hanging upside down) */
    const int eyeInCorridor = inside(b, space->eye[0], space->eye[2], NULL) == 1;
    for (int i = 0; i < f->ndraws; i++) {
        const HleDraw *d = &f->draws[i];
        if (!scene[i] || d->kind != 0 || d->n < 3 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
        if (d->call >= 0 && d->call < f->ncalls && carCall[d->call]) continue;
        uint64_t key = d->ntiles > 0 && d->tex[0] >= 0 && d->tex[0] < f->ntex ? f->tex[d->tex[0]].key : 0;
        if (!b->nrep && key_in(b->keep, b->nkeep, key)) continue;   /* (a replaced list names exactly what goes, race furniture too) */
        int tree = hle_forest_kind(f, d, NULL) != HLE_FOREST_NONE;
        if (b->nrep) {   /* exactly the replaced triangles */
            for (uint32_t v = d->first; v + 2 < d->first + d->n; v += 3) {
                float c[3] = { 0, 0, 0 };
                for (int k = 0; k < 3; k++) {
                    float q[3];
                    memcpy(q, b->verts + (size_t)(v + k) * HLE_VERTEX_STRIDE + 6 * 4, 12);
                    for (int a = 0; a < 3; a++) c[a] += q[a] / 3;
                }
                float gx = space->eye[0] + c[0] * inv * space->xSign, gy = space->eye[1] + c[1] * inv, gz = space->eye[2] + c[2] * inv;
                if (!replaced(b, key, gx, gy, gz)) continue;
                if (tree) { hidden[i] = 1; any = 1; break; }
                for (int k = 1; k < 3; k++) memcpy(b->verts + (size_t)(v + k) * HLE_VERTEX_STRIDE, b->verts + (size_t)v * HLE_VERTEX_STRIDE, HLE_VERTEX_STRIDE);
                any = 1;
            }
            continue;
        }
        int rebuiltGround = key_in(b->ground, b->nground, key);
        for (uint32_t v = d->first; v + 2 < d->first + d->n; v += 3) {
            float p[3][3];
            for (int k = 0; k < 3; k++) {
                const uint8_t *q = b->verts + (size_t)(v + k) * HLE_VERTEX_STRIDE;
                memcpy(p[k], q + 6 * 4, 12);
            }
            float cx = (p[0][0] + p[1][0] + p[2][0]) / 3, cy = (p[0][1] + p[1][1] + p[2][1]) / 3, cz = (p[0][2] + p[1][2] + p[2][2]) / 3;
            float gx = space->eye[0] + cx * inv * space->xSign, gy = space->eye[1] + cy * inv, gz = space->eye[2] + cz * inv;
            float roadY = 0;
            int where = inside(b, gx, gz, &roadY);
            if (!where) continue;
            if (where == 2 && (rebuiltGround || !eyeInCorridor)) continue;   /* the vista: its roads and pavements stay, its buildings go */
            if (tree) { hidden[i] = 1; any = 1; break; }
            if (where == 1 && !rebuiltGround) {   /* ground the rebuild did not rebuild (a cross street's kerb, a driveway) stays */
                float e1[3] = { p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] }, e2[3] = { p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2] };
                float n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
                float nl = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (nl > 0 && fabsf(n[1]) / nl > 0.7f && gy < roadY + 8.0f) continue;
            }
            for (int k = 1; k < 3; k++) memcpy(b->verts + (size_t)(v + k) * HLE_VERTEX_STRIDE, b->verts + (size_t)v * HLE_VERTEX_STRIDE, HLE_VERTEX_STRIDE);
            any = 1;
        }
    }
    return any ? b->verts : NULL;
}

static void m4mul(const float a[16], const float c[16], float out[16])
{
    float t[16];
    for (int col = 0; col < 4; col++) for (int r = 0; r < 4; r++) {
        float s = 0;
        for (int k = 0; k < 4; k++) s += a[k * 4 + r] * c[col * 4 + k];
        t[col * 4 + r] = s;
    }
    memcpy(out, t, sizeof t);
}

/* a primitive's bounds against the view: all eight corners outside one clip plane culls it */
static int culled(const float mvp[16], const float lo[3], const float hi[3])
{
    int out[6] = { 0, 0, 0, 0, 0, 0 };
    for (int k = 0; k < 8; k++) {
        float x = k & 1 ? hi[0] : lo[0], y = k & 2 ? hi[1] : lo[1], z = k & 4 ? hi[2] : lo[2];
        float c[4];
        for (int r = 0; r < 4; r++) c[r] = mvp[r] * x + mvp[4 + r] * y + mvp[8 + r] * z + mvp[12 + r];
        out[0] += c[0] < -c[3]; out[1] += c[0] > c[3]; out[2] += c[1] < -c[3]; out[3] += c[1] > c[3]; out[4] += c[3] <= 0; out[5] += c[2] > c[3];
    }
    for (int k = 0; k < 6; k++) if (out[k] == 8) return 1;
    return 0;
}

int hle_rebuild_draw(HleRebuild *b, const HleFrameSpace *space, const float vp[16], const float jitter[2])
{
    if (!b || !b->active || !space) { if (b) b->hasPrev = 0; return 0; }
    const float S = HLE_FRAME_SPACE_SCALE, xs = space->xSign;
    /* glb (metres, y up) -> game (feet): x = ox - X / FT, y = oy + Y / FT, z = oz + Z / FT; then the frame space:
     * ((game - eye) * (xSign, 1, 1)) * 16 */
    float m[16];
    memset(m, 0, sizeof m);
    m[0] = -xs * S / FT; m[5] = S / FT; m[10] = S / FT; m[15] = 1;
    m[12] = (b->origin[0] - space->eye[0]) * xs * S; m[13] = (b->origin[1] - space->eye[1]) * S; m[14] = (b->origin[2] - space->eye[2]) * S;
    float mvp[16];
    m4mul(vp, m, mvp);
    if (!b->hasPrev) memcpy(b->prevMvp, mvp, sizeof mvp);
    float nm[9] = { -xs, 0, 0, 0, 1, 0, 0, 0, 1 };
    glUseProgram(b->prog);
    glUniformMatrix4fv(b->locMvp, 1, GL_FALSE, mvp);
    glUniformMatrix4fv(b->locPrev, 1, GL_FALSE, b->prevMvp);
    glUniformMatrix3fv(b->locNormalM, 1, GL_FALSE, nm);
    glUniform2f(b->locJitter, jitter[0], jitter[1]);
    glUniform1f(b->locExposure, b->exposure);
    glUniform1i(b->locAlb, 0); glUniform1i(b->locLm, 1);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glDepthMask(GL_TRUE);
    glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
    glBindSampler(0, 0); glBindSampler(1, 0);   /* the renderer's sampler objects would override the textures' own filtering */
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, b->lightmap);
    glActiveTexture(GL_TEXTURE0);
    int drawn = 0;
    for (int i = 0; i < b->nprims; i++) {
        const Prim *p = &b->prims[i];
        if (culled(mvp, p->lo, p->hi)) continue;
        int has = p->tex >= 0 && p->tex < b->ntex && b->tex[p->tex];
        glBindTexture(GL_TEXTURE_2D, has ? b->tex[p->tex] : 0);
        glUniform1i(b->locHasTex, has);
        glUniform1i(b->locKind, p->kind);
        glUniform1i(b->locLit, p->lit == 1 && !b->lightmap ? 0 : p->lit);
        glUniform4fv(b->locFactor, 1, p->factor);
        glUniform1f(b->locEmit, p->emit);
        glUniform1i(b->locCut, p->cut);
        glUniform1f(b->locWet, p->wet);
        glBindVertexArray(p->vao);
        glDrawElements(GL_TRIANGLES, p->count, GL_UNSIGNED_INT, 0);
        drawn++;
    }
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    memcpy(b->prevMvp, mvp, sizeof mvp);
    b->hasPrev = 1;
    return drawn;
}

int hle_rebuild_origin(const HleRebuild *b, float out[3])
{
    if (!b || !b->active) return 0;
    memcpy(out, b->origin, sizeof b->origin);
    return 1;
}

int hle_rebuild_covers(const HleRebuild *b, float gx, float gz) { return b && b->active && inside(b, gx, gz, NULL) != 0; }
int hle_rebuild_in_corridor(const HleRebuild *b, float gx, float gz) { return b && b->active && inside(b, gx, gz, NULL) == 1; }
