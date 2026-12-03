/* Rush2049-Win/src/hle_render.c — OpenGL 3.3 renderer for the normalized
 * draw list (port of Rush2049-Mac/Sources/RenderHLE/RHLERenderer.swift).
 *
 * Per draw: render mode -> blend / depth state, combiner words -> uber
 * uniforms, tiles -> key-indexed texture cache (resources-folder
 * replacements at any resolution), widescreen (3D widened by gamecore's
 * clip_x_scale, everything x-scaled by (4/3)/aspect so 2D stays 4:3 centred),
 * hi-res (framebuffer-normalized positions, N64 mip selection at native
 * resolution).
 *
 * Object calls with a GLB substitute (hle_models.c, RHLEModels.swift) are
 * drawn from it with the GLB program; with high quality the allowlisted N64
 * car bodies are drawn as PN-triangle patches (hle_smooth.c).
 * Not ported: the generated per-key combiner functions
 * (RHLECombinersGen.swift; the uber function computes the same), the
 * hiddenObjects config (empty by default in the app), onlyDraw (tools).
 *
 * GL specifics: all per-draw uniforms of a frame go into one UBO at
 * GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT stride (glBindBufferRange per draw),
 * the Metal ring of vertex buffers is a single orphaned GL_STREAM_DRAW VBO,
 * Metal sampler states are GL sampler objects on units 0..7. */
#include "hle_internal.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* glBindBufferRange is not in gl.h's list: loaded here. */
static PFNGLBINDBUFFERRANGEPROC hle_glBindBufferRange;

void hle_bind_uniform_range(GLuint ubo, GLintptr offset, GLsizeiptr size) { hle_glBindBufferRange(GL_UNIFORM_BUFFER, 0, ubo, offset, size); }

enum { BLEND_OPAQUE = 0, BLEND_ALPHA = 1, BLEND_ADDITIVE = 2, BLEND_MULDST = 3 };

/* EXT_texture_filter_anisotropic (desktop GL extension; WebGL 2 exposes it as EXT_texture_filter_anisotropic) */
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif
#ifndef GL_NUM_EXTENSIONS
#define GL_NUM_EXTENSIONS 0x821D
#endif
#define HLE_MAX_ANISOTROPY 16.0f
#define HLE_MSAA_SAMPLES 4

static int has_extension(const char *name)
{
#ifdef __EMSCRIPTEN__
    const char *all = (const char *)glGetString(GL_EXTENSIONS);   /* WebGL: one space-separated list, "GL_"-prefixed names */
    return all && strstr(all, name) != NULL;
#else
    PFNGLGETSTRINGIPROC getStringi = (PFNGLGETSTRINGIPROC)SDL_GL_GetProcAddress("glGetStringi");
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; getStringi && i < n; i++) {
        const char *e = (const char *)getStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && strcmp(e, name) == 0) return 1;
    }
    return 0;
#endif
}

static void frame_attributes(size_t base);

int hle_renderer_init(HleRenderer *r, const char *resources, const char *texture_pack)
{
    memset(r, 0, sizeof *r);
    r->config.aspect = 4.0f / 3.0f;
    r->config.pixelFog = 1;
    const char *refl = getenv("RUSH_REFLECTIONS");   /* comparison frames: RUSH_REFLECTIONS=0, car reflections off */
    r->config.reflections = !(refl && strcmp(refl, "0") == 0);
    const char *sky = getenv("RUSH_ROUND_SKY");   /* comparison frames: RUSH_ROUND_SKY=0, the game's flat sky panels */
    r->config.roundSky = !(sky && strcmp(sky, "0") == 0);
    const char *seams = getenv("RUSH_SKY_SEAMS");   /* comparison frames: RUSH_SKY_SEAMS=0, the round sky's panels clamped at their edges */
    r->config.skySeams = !(seams && strcmp(seams, "0") == 0);
    const char *trees = getenv("RUSH_TREES3D");   /* comparison frames: RUSH_TREES3D=0, the game's crossed-card trees and flat forest walls */
#ifndef RUSH_TREES3D_DEFAULT
#define RUSH_TREES3D_DEFAULT 1
#endif
    r->config.trees3D = trees ? strcmp(trees, "0") != 0 : RUSH_TREES3D_DEFAULT;   /* the web build ships the game's own trees for now (RUSH_TREES3D_DEFAULT=0) */
    static const float defaultSun[3] = { 0.40f, 0.70f, 0.35f }, defaultSunColor[3] = { 1.0f, 0.85f, 0.65f };   /* until the look sets its venue's */
    memcpy(r->forest.sunDirection, defaultSun, sizeof defaultSun);
    memcpy(r->forest.sunColor, defaultSunColor, sizeof defaultSunColor);
    if (!hle_glBindBufferRange) hle_glBindBufferRange = (PFNGLBINDBUFFERRANGEPROC)SDL_GL_GetProcAddress("glBindBufferRange");
    if (!hle_glBindBufferRange) { fprintf(stderr, "[hle] missing entry point glBindBufferRange\n"); return -1; }
    r->prog = hle_shaders_program();
    if (!r->prog) { fprintf(stderr, "[hle] shader build failed\n"); return -1; }
    r->envFaceVPLoc = glGetUniformLocation(r->prog, "u_faceVP");
    r->envPassLoc = glGetUniformLocation(r->prog, "u_envPass");
    r->glbProg = hle_shaders_glb_program();
    if (!r->glbProg) { fprintf(stderr, "[hle] GLB shader build failed\n"); return -1; }
    r->loc_glb_mvpf = glGetUniformLocation(r->glbProg, "u_mvpf");
    r->loc_glb_mv = glGetUniformLocation(r->glbProg, "u_mv");
    r->loc_glb_factor = glGetUniformLocation(r->glbProg, "u_factor");
    r->loc_glb_lightCol = glGetUniformLocation(r->glbProg, "u_lightCol");
    r->loc_glb_lightDir = glGetUniformLocation(r->glbProg, "u_lightDir");
    r->loc_glb_flags = glGetUniformLocation(r->glbProg, "u_flags");
    r->loc_glb_fog = glGetUniformLocation(r->glbProg, "u_fog");

    glGenVertexArrays(1, &r->vao);
    glGenBuffers(1, &r->vbo);
    glBindVertexArray(r->vao);
    glBindBuffer(GL_ARRAY_BUFFER, r->vbo);
    glBufferData(GL_ARRAY_BUFFER, 16, NULL, GL_STREAM_DRAW);
    for (int a = 0; a < 4; a++) glEnableVertexAttribArray((GLuint)a);
    frame_attributes(0);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    /* smoothed bodies: their own vertex buffer (the RDLF layout) and the repeated pattern's index buffer */
    glGenVertexArrays(1, &r->smoothVao);
    glGenBuffers(1, &r->smoothVbo);
    glGenBuffers(1, &r->smoothIbo);
    glBindVertexArray(r->smoothVao);
    glBindBuffer(GL_ARRAY_BUFFER, r->smoothVbo);
    glBufferData(GL_ARRAY_BUFFER, 16, NULL, GL_STREAM_DRAW);
    for (int a = 0; a < 4; a++) glEnableVertexAttribArray((GLuint)a);
    frame_attributes(0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, r->smoothIbo);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    glGenBuffers(1, &r->ubo);
    r->ubo_align = 256;
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &r->ubo_align);
    if (r->ubo_align <= 0) r->ubo_align = 256;
    r->ubo_stride = (sizeof(HleDrawU) + (size_t)r->ubo_align - 1) / (size_t)r->ubo_align * (size_t)r->ubo_align;

    static const unsigned char white[4] = { 255, 255, 255, 255 };
    r->dummy = gl_texture_rgba(1, 1, white);
    glBindTexture(GL_TEXTURE_2D, 0);

    hle_tex_init(&r->textures, resources, texture_pack);
    hle_models_init(&r->models, resources, texture_pack);
    r->forest.resources = resources ? strdup(resources) : NULL;   /* where models/trees/trees.json is looked for */
    r->forest.pack = texture_pack ? strdup(texture_pack) : NULL;
    hle_smooth_init(&r->smoothing, resources, texture_pack, 4);
    r->config.substituteModels = 1;
    r->config.smoothBodies = 1;
    r->samples = 1;
    if (has_extension("GL_EXT_texture_filter_anisotropic")) {
        GLfloat most = 0;
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &most);
        r->maxAnisotropy = most < HLE_MAX_ANISOTROPY ? most : HLE_MAX_ANISOTROPY;
    }
    return 0;
}

void hle_renderer_free(HleRenderer *r)
{
    hle_tex_free(&r->textures);
    hle_wide_layout_free(&r->layout);
    hle_env_free(r);
    hle_backdrop_free(r);
    hle_models_free(&r->models);
    hle_smooth_free(&r->smoothing);
    if (r->smoothVao) glDeleteVertexArrays(1, &r->smoothVao);
    if (r->smoothVbo) glDeleteBuffers(1, &r->smoothVbo);
    if (r->smoothIbo) glDeleteBuffers(1, &r->smoothIbo);
    if (r->glbProg) glDeleteProgram(r->glbProg);
    free(r->callModel); free(r->callModelDrawn);
    free(r->glbU);
    free(r->smoothVerts);
    free(r->drawSmooth);
    free(r->smoothFirst);
    free(r->smoothTris);
    free(r->glyph_verts);
    hle_sky_free(r);
    hle_forest_free(&r->forest);
    for (int k = 0; k < HLE_SAMPLER_KEYS; k++) if (r->samplers[k]) glDeleteSamplers(1, &r->samplers[k]);
    if (r->msaaFbo) glDeleteFramebuffers(1, &r->msaaFbo);
    if (r->resolveFbo) glDeleteFramebuffers(1, &r->resolveFbo);
    if (r->msaaColor) glDeleteRenderbuffers(1, &r->msaaColor);
    if (r->msaaDepth) glDeleteRenderbuffers(1, &r->msaaDepth);
    if (r->resolveTex) glDeleteTextures(1, &r->resolveTex);
    if (r->dummy) glDeleteTextures(1, &r->dummy);
    if (r->ubo) glDeleteBuffers(1, &r->ubo);
    if (r->vbo) glDeleteBuffers(1, &r->vbo);
    if (r->vao) glDeleteVertexArrays(1, &r->vao);
    if (r->prog) glDeleteProgram(r->prog);
    free(r->ustage);
    free(r->prep);
    memset(r, 0, sizeof *r);
}

/* Address modes follow the references/display-lists-and-textures.md effective mode of the decoded image.
 * High quality: anisotropic (up to 16x) on mipmapped 3D surfaces. */
static GLuint sampler(HleRenderer *r, int modeS, int modeT, int linear, int mip, int anisotropic)
{
    int s = modeS == 2 ? 2 : (modeS == 1 ? 1 : 0), t = modeT == 2 ? 2 : (modeT == 1 ? 1 : 0);
    linear = linear != 0; mip = mip != 0;
    anisotropic = anisotropic && mip && r->maxAnisotropy > 1.0f;
    int key = s | t << 2 | linear << 4 | mip << 5 | anisotropic << 6;
    GLuint *slot = &r->samplers[key];
    if (*slot) return *slot;
    static const GLint wrap[3] = { GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE };
    GLuint sm = 0;
    glGenSamplers(1, &sm);
    glSamplerParameteri(sm, GL_TEXTURE_WRAP_S, wrap[s]);
    glSamplerParameteri(sm, GL_TEXTURE_WRAP_T, wrap[t]);
    /* Metal: min/mag = linear|nearest, mipFilter = .linear only when mip */
    glSamplerParameteri(sm, GL_TEXTURE_MIN_FILTER, mip ? (linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR)
                                                       : (linear ? GL_LINEAR : GL_NEAREST));
    glSamplerParameteri(sm, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    if (anisotropic) glSamplerParameterf(sm, GL_TEXTURE_MAX_ANISOTROPY_EXT, r->maxAnisotropy);
    *slot = sm;
    return sm;
}

static float shift_factor(int sh)
{
    if (sh == 0) return 1;
    if (sh <= 10) return 1.0f / (float)(1 << sh);
    return (float)(1 << (16 - sh));
}

/* Final-cycle blender -> fixed-function blend kind.
 * Mirrored by tools/render/gen_combiners.py blend_kind(). */
static int blend_kind(uint32_t omL, int cycle, int *finalInShader, int32_t bl0[4], int32_t bl1[4], int *cyc0InShader)
{
    int forceBl = (omL & 0x4000) != 0;
    int32_t b0[4] = { (int32_t)((omL >> 30) & 3), (int32_t)((omL >> 26) & 3), (int32_t)((omL >> 22) & 3), (int32_t)((omL >> 18) & 3) };
    int32_t b1c[4] = { (int32_t)((omL >> 28) & 3), (int32_t)((omL >> 24) & 3), (int32_t)((omL >> 20) & 3), (int32_t)((omL >> 16) & 3) };
    const int32_t *finalBl = cycle == 1 ? b1c : b0;
    memcpy(bl0, b0, sizeof b0);
    memcpy(bl1, finalBl, sizeof b0);
    *cyc0InShader = cycle == 1 && b0[0] != 1 && b0[2] != 1 && !(b0[0] == 0 && b0[2] == 0 && b0[1] == 0);
    /* Final blender cycle. In-shader formula: rgb = P*A + M*B.
     *  - M = MEM with FORCE_BL: fixed-function blending (shader outputs P, A).
     *  - M = MEM without FORCE_BL (AA opaque surfaces): opaque P (edge AA ignored).
     *  - no MEM operand: evaluated in the shader, written opaque.
     *  - copy / fill: pass-through. */
    int blend = BLEND_OPAQUE;
    int inShader = 1;
    int32_t passP = finalBl[0] == 1 ? 0 : finalBl[0];
    if (cycle <= 1) {
        if (finalBl[2] == 1 || finalBl[0] == 1) {
            if (forceBl && finalBl[2] == 1) {
                inShader = 0;
                switch (finalBl[3]) {
                case 0: blend = BLEND_ALPHA; break;              /* P*A + MEM*(1-A) */
                case 1: case 2: blend = BLEND_ADDITIVE; break;   /* P*A + MEM*(MEM_A|1) */
                default: blend = BLEND_MULDST; break;            /* P*A + MEM*0 */
                }
            } else {
                bl1[0] = 0; bl1[1] = 3; bl1[2] = passP; bl1[3] = 0;   /* 0*0 + P*1 */
            }
        }
    } else {
        bl1[0] = 0; bl1[1] = 3; bl1[2] = 0; bl1[3] = 0;                 /* combined colour as is */
    }
    *finalInShader = inShader;
    return blend;
}

void hle_draw_state(const HleRenderer *r, const HleDraw *d, float sx, HleDrawState *s)
{
    memset(s, 0, sizeof *s);
    uint32_t omH = d->omH, omL = d->omL;
    int cyc = (int)((omH >> 20) & 3);
    uint32_t w0 = d->combW0, w1 = d->combW1;
    HleDrawU *u = &s->u;
    u->c0[0] = (int32_t)((w0 >> 20) & 0xF); u->c0[1] = (int32_t)((w1 >> 28) & 0xF); u->c0[2] = (int32_t)((w0 >> 15) & 0x1F); u->c0[3] = (int32_t)((w1 >> 15) & 0x7);
    u->a0[0] = (int32_t)((w0 >> 12) & 0x7); u->a0[1] = (int32_t)((w1 >> 12) & 0x7); u->a0[2] = (int32_t)((w0 >> 9) & 0x7);  u->a0[3] = (int32_t)((w1 >> 9) & 0x7);
    u->c1[0] = (int32_t)((w0 >> 5) & 0xF);  u->c1[1] = (int32_t)((w1 >> 24) & 0xF); u->c1[2] = (int32_t)(w0 & 0x1F);        u->c1[3] = (int32_t)((w1 >> 6) & 0x7);
    u->a1[0] = (int32_t)((w1 >> 21) & 0x7); u->a1[1] = (int32_t)((w1 >> 3) & 0x7);  u->a1[2] = (int32_t)((w1 >> 18) & 0x7); u->a1[3] = (int32_t)(w1 & 0x7);
    for (int k = 0; k < 4; k++) {
        u->prim[k] = d->prim[k] / 255.0f; u->env[k] = d->env[k] / 255.0f;
        u->fogc[k] = d->fogc[k] / 255.0f; u->blendc[k] = d->blendc[k] / 255.0f;
    }
    uint32_t f16 = d->fillColor >> 16;
    u->fill[0] = (float)((f16 >> 11) & 31) / 31; u->fill[1] = (float)((f16 >> 6) & 31) / 31;
    u->fill[2] = (float)((f16 >> 1) & 31) / 31; u->fill[3] = 1;
    s->linear = ((omH >> 12) & 3) == 2 && cyc != 2;
    int32_t ac = 0;
    if ((omL & 3) == 1) ac = 1;
    int forceBl = (omL & 0x4000) != 0;
    if ((omL & 0x2000) != 0 && !forceBl) ac = 2;       /* ALPHA_CVG_SEL: texture-edge cut-out */
    u->mode[0] = cyc; u->mode[1] = d->kind; u->mode[2] = ac; u->mode[3] = 0;
    int finalInShader = 1, cyc0 = 0;
    s->blend = blend_kind(omL, cyc, &finalInShader, u->bl0, u->bl1, &cyc0);
    if (cyc0) u->mode[3] = 1;
    u->misc[0] = (float)d->primLod / 255;
    u->misc[1] = (omL & 4) != 0 ? (float)d->primZ / 32767 : -1;
    u->misc[2] = finalInShader ? 1 : 0;
    u->misc[3] = sx;
    int zc = ((omL >> 4) & 1) == 1;
    s->zcmp = (zc && (d->geomBits & 1) == 1) || (zc && d->kind != 0);
    s->zupd = ((omL >> 5) & 1) == 1;
    s->decal = ((omL >> 10) & 3) == 3;
    u->ext[0] = s->decal;
    /* high quality, multisampled: an opaque alpha-tested cut-out writes its coverage from alpha instead of discarding */
    if (r->config.highQuality && r->samples > 1 && s->blend == BLEND_OPAQUE && (ac == 1 || ac == 2) && cyc <= 1) {
        s->alphaToCoverage = 1;
        u->lod[2] = 1;
    }
}

/* Scissor (10.2 fb px -> target px). Widescreen: a full-width scissor opens
 * to the whole target; a partial one follows the centred 4:3 squeeze.
 * Metal's scissor origin is top-left (y down); GL's is bottom-left: the rect
 * is computed exactly as in the Swift (top-left) and flipped at the end.
 * 0 = nothing visible (skip). */
static int scissor_rect(const HleDraw *d, int width, int height, float sx, float sy, float squeeze, const HleWidePlacement *wp,
                        HlePrepared *p)
{
    float fbW = (float)width / sx;
    float hw = (float)width / 2;
#define MAPX(fbx) (hw + ((fbx) * sx - hw) * squeeze)
    int fullW = d->scissor[0] == 0 && (float)d->scissor[2] / 4 >= fbW;
    int x0 = 0, x1 = width;
    if (!fullW) {
        int a = (int)MAPX((float)d->scissor[0] / 4);
        x0 = a > 0 ? a : 0;
        int b = (int)ceilf(MAPX((float)d->scissor[2] / 4));
        x1 = b < width ? b : width;
    }
#undef MAPX
    if (wp && wp->hasScissor) {   /* widescreen race layout: a view's scissor is its widened column range */
        int a = (int)lroundf(wp->sx0), b = (int)lroundf(wp->sx1);
        x0 = a > 0 ? a : 0;
        x1 = b < width ? b : width;
    }
    int y0 = (int)((float)d->scissor[1] / 4 * sy); if (y0 < 0) y0 = 0;
    int y1 = (int)ceilf((float)d->scissor[3] / 4 * sy); if (y1 > height) y1 = height;
    if (x1 <= x0 || y1 <= y0) return 0;
    p->sx = x0;
    p->sy = height - y1;    /* top-left y-down -> bottom-left y-up */
    p->sw = x1 - x0;
    p->sh = y1 - y0;
    return 1;
}

void hle_set_blend(int kind)
{
    if (kind == BLEND_OPAQUE) { glDisable(GL_BLEND); return; }
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    switch (kind) {
    case BLEND_ALPHA:    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE); break;
    case BLEND_ADDITIVE: glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE); break;
    default:             glBlendFuncSeparate(GL_SRC_ALPHA, GL_ZERO, GL_ZERO, GL_ONE); break;   /* mulDst */
    }
}

/* the tiles of a draw as the draw list's own triangles sample them: textures, samplers and the tile uniforms (RHLERenderer.bindTiles) */
void hle_bind_tiles(HleRenderer *r, const HleFrame *f, const HleDraw *d, HleDrawState *s, HlePrepared *p)
{
    int cyc = (int)((d->omH >> 20) & 3);
    int lodOn = cyc == 1 && (d->omH & 0x10000) != 0 && d->kind == 0;
    int hq = r->config.highQuality;
    for (int k = 0; k < 8; k++) {
        if (k >= d->ntiles) {
            p->tex[k] = r->dummy;
            p->samp[k] = sampler(r, 2, 2, 0, 0, 0);
            memset(s->u.tile[k], 0, sizeof s->u.tile[k]);
            memset(s->u.tsize[k], 0, sizeof s->u.tsize[k]);
            continue;
        }
        const HleTile *t = &d->tiles[k];
        float tile[4] = { shift_factor(t->shifts), shift_factor(t->shiftt), (float)t->uls / 4, (float)t->ult / 4 };
        if (d->kind == 1) { tile[0] = 1; tile[1] = 1; }   /* rects: st already per-pixel texel coords */
        float tsize[4] = { 1, 1, s->linear ? 1.0f : 0.0f, 0 };
        GLuint tex = r->dummy;
        int modeS = ((t->cms & 2) != 0 || t->masks == 0) ? 2 : (t->cms & 1);
        int modeT = ((t->cmt & 2) != 0 || t->maskt == 0) ? 2 : (t->cmt & 1);
        int mip = 0, msdf = 0;
        const HleTexEntry *e = d->tex[k] >= 0 ? hle_tex_get(&r->textures, d->tex[k], f) : NULL;
        if (e) {
            tex = e->tex;
            /* high quality: the game's own textures (the resources folder's same-size PNGs too) are mipmapped for 3D surfaces
             * only (2D stays the game's texels), and not in TEXLOD draws, whose tiles are the game's own mip levels already
             * blended by the LOD fraction (a chain inside each level let the road's alpha test through as dark specks). A larger
             * replacement is mipmapped in TEXLOD draws too: every N64 level's key resolves to the one shared image, the sample
             * (tc / tsize) is at the same place in it whichever tile, and its own chain picks the level from the derivatives in
             * the replacement's texel space. Holding tile k at chain level k (as the N64 level would be) only blurred it: level k
             * of a 4x replacement is still 4x that N64 level, and the hardware already goes there when the surface is that far. */
            mip = e->mipmapped && (!hq || e->upscaled || (d->kind == 0 && !lodOn));
            r->stats.texturesBound++;
            if (e->substituted) r->stats.texturesSubstituted++;
            /* sample in the ORIGINAL texel space even when substituted */
            const HleTexInfo *info = &f->tex[d->tex[k]];
            tsize[0] = (float)info->w; tsize[1] = (float)info->h; tsize[2] = s->linear ? 1.0f : 0.0f; tsize[3] = 1;
            /* a page with glyph cells: the page layout at the top, the cells below it */
            const HleGlyphPage *glyphs = e->substituted ? hle_tex_glyph_page(&r->textures, info->key) : NULL;
            if (glyphs) { tsize[0] = (float)e->w / glyphs->scale; tsize[1] = (float)e->h / glyphs->scale; }
            /* a distance-field page: the shader reads coverage from it (tsize.w = 1 + format), always bilinearly */
            if (glyphs && glyphs->msdf) { tsize[3] = 1.0f + (float)glyphs->msdf; msdf = 1; }
            modeS = info->modeS; modeT = info->modeT;
        }
        memcpy(s->u.tile[k], tile, sizeof tile);
        memcpy(s->u.tsize[k], tsize, sizeof tsize);
        p->tex[k] = tex;
        p->samp[k] = sampler(r, modeS, modeT, s->linear || mip || msdf, mip, hq && mip && d->kind == 0);
    }
    s->u.lod[0] = lodOn ? 1 : 0;
    s->u.lod[1] = d->ntiles - 1 > 0 ? d->ntiles - 1 : 0;
    s->u.lod[3] = 0;   /* lod[2]: alpha to coverage (draw_state) */
}

/* column-major 4x4 product a * b */
static void mat4_mul(const float a[16], const float b[16], float out[16])
{
    float t[16];
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++) {
            float v = 0;
            for (int k = 0; k < 4; k++) v += a[k * 4 + row] * b[c * 4 + k];
            t[c * 4 + row] = v;
        }
    memcpy(out, t, sizeof t);
}

/* N64 viewport -> framebuffer clip (the interpreter's fb_pos), times the call's projection and model-view: model -> fb clip
 * (RHLERenderer.callClipMatrix) */
static void call_clip_matrix(const HleCall *c, const HleFrame *f, float out[16])
{
    float W = (float)f->fbW, H = (float)f->fbH;
    float vsx = (float)c->vpScale[0] / 4, vsy = (float)c->vpScale[1] / 4, vtx = (float)c->vpTrans[0] / 4, vty = (float)c->vpTrans[1] / 4;
    float F[16] = { 2 * vsx / W, 0, 0, 0,  0, 2 * vsy / H, 0, 0,  0, 0, 0.5f, 0,  2 * vtx / W - 1, 1 - 2 * vty / H, 0.5f, 1 };
    float fp[16];
    mat4_mul(F, c->proj, fp);
    mat4_mul(fp, c->mv, out);
}

/* the draw list's capacity for `n` prepared draws: uniform staging and the prepared list. They grow by half again at a time: the
 * host's memory is the view zone (web: 64 MB, game/native/program_heap.c), where a buffer reallocated a little larger every frame
 * leaves a trail of holes behind it. */
static int reserve_prepared(HleRenderer *r, int n)
{
    if (n < 1) n = 1;
    if (r->prep_cap < n) n += n / 2;
    if (r->prep_cap < n) {
        HlePrepared *np = realloc(r->prep, sizeof *np * (size_t)n);
        if (!np) return 0;
        r->prep = np; r->prep_cap = n;
    }
    size_t need = (size_t)n * r->ubo_stride;
    if (r->ustage_cap < need) {
        uint8_t *ns = realloc(r->ustage, need);
        if (!ns) return 0;
        r->ustage = ns; r->ustage_cap = need;
    }
    if (r->glbUCap < n) {
        HleGlbU *g = realloc(r->glbU, sizeof *g * (size_t)n);
        if (!g) return 0;
        r->glbU = g; r->glbUCap = n;
    }
    return 1;
}

/* Paint of a call: its colour indices and colours (RHLERenderer.encode: a car's SHEEN shell takes the paint of its body call) */
typedef struct { int primary, second, third, hasColors; uint16_t colors[3]; } CallPaint;
typedef struct { char prefix[16]; CallPaint paint; int substituted; } BodyOfCar;

static int car_prefix(const char *name, const char **suffix, size_t *len)
{
    if (strncmp(name, "CAR", 3) != 0) return 0;
    const char *frame = strstr(name, "FRAME1");
    size_t L = strlen(name);
    if (frame) { *suffix = "FRAME1"; *len = (size_t)(frame - name); return *len < 16; }
    if (L >= 5 && !strcmp(name + L - 5, "SHEEN")) { *suffix = "SHEEN"; *len = L - 5; return *len < 16; }
    *suffix = ""; *len = 0;
    return 1;
}

static BodyOfCar *body_of_car(BodyOfCar *list, int *n, int cap, const char *name, size_t len, int add)
{
    for (int i = 0; i < *n; i++) if (strlen(list[i].prefix) == len && !strncmp(list[i].prefix, name, len)) return &list[i];
    if (!add || *n >= cap) return NULL;
    BodyOfCar *b = &list[(*n)++];
    memset(b, 0, sizeof *b);
    memcpy(b->prefix, name, len);
    b->paint.primary = b->paint.second = b->paint.third = -1;
    return b;
}

static const HleModel *call_model(HleRenderer *r, const char *name, int lod, const CallPaint *p)
{
    const uint16_t *colors = p->hasColors ? p->colors : NULL;
    int biased = lod - r->config.modelLodBias;
    if (biased < 0) biased = 0;
    const HleModel *m = NULL;
    if (biased != lod) m = hle_models_get(&r->models, name, biased, p->primary, p->second, p->third, colors);
    if (m && (r->config.highQuality || !m->highQualityOnly)) return m;
    m = hle_models_get(&r->models, name, lod, p->primary, p->second, p->third, colors);
    return m && (r->config.highQuality || !m->highQualityOnly) ? m : NULL;
}

/* the substitute of every object call this frame (r->callModel); returns the primitives they draw */
static int substitute_calls(HleRenderer *r, const HleFrame *f)
{
    if (r->callModelCap < f->ncalls) {
        int cap = f->ncalls + f->ncalls / 2;
        const HleModel **g = realloc(r->callModel, sizeof *g * (size_t)cap);
        if (!g) return -1;
        r->callModel = g;
        unsigned char *drawn = realloc(r->callModelDrawn, (size_t)cap);
        if (!drawn) return -1;
        r->callModelDrawn = drawn;
        r->callModelCap = cap;
    }
    for (int i = 0; i < f->ncalls; i++) { r->callModel[i] = NULL; r->callModelDrawn[i] = 0; }
    if (!r->config.substituteModels || r->models.nfiles == 0) return 0;
    enum { CARS = 64 };
    BodyOfCar cars[CARS];
    int ncars = 0, primitives = 0;
    for (int ci = 0; ci < f->ncalls; ci++) {
        const HleCall *c = &f->calls[ci];
        if (c->objectIndex < 0 || c->objectIndex >= f->nobjs) continue;
        const char *name = f->objects[c->objectIndex].name;
        CallPaint paint;
        memset(&paint, 0, sizeof paint);
        paint.primary = r->paintIndex ? r->paintIndex(c->paintColor[0]) : -1;
        paint.second = paint.third = -1;
        if (r->paintIndex) {
            int k2 = r->paintIndex(c->paintColor[1]), k3 = r->paintIndex(c->paintColor[2]);
            if (k2 >= 0 && k3 >= 0) { paint.second = k2; paint.third = k3; }
        }
        const char *part = NULL;
        size_t plen = 0;
        int isCar = car_prefix(name, &part, &plen);
        BodyOfCar *body = NULL;
        if (isCar) { paint.hasColors = 1; memcpy(paint.colors, c->paintColor, sizeof paint.colors); }
        if (isCar && !strcmp(part, "FRAME1")) {
            body = body_of_car(cars, &ncars, CARS, name, plen, 1);
            if (body) { body->paint = paint; body->substituted = 0; }
        } else if (isCar && !strcmp(part, "SHEEN")) {
            BodyOfCar *b = body_of_car(cars, &ncars, CARS, name, plen, 0);
            if (b) paint = b->paint;
            else { memset(&paint, 0, sizeof paint); paint.primary = paint.second = paint.third = -1; }
            /* the SHEEN shell has the N64 body's shape: it follows its body, replaced (a pack's empty shell: hidden) only in a
             * frame whose body call was replaced, so a body still building keeps its own shell */
            if (!b || !b->substituted) continue;
        }
        const HleModel *m = call_model(r, name, c->lod, &paint);
        if (!m) continue;
        r->callModel[ci] = m;
        primitives += m->nprimitives;
        if (body) body->substituted = 1;
    }
    return primitives;
}

/* tests (hle_car_bodies): the car body calls with a GLB substitute that have a draw this pass draws (a triangle left after the culling,
 * in the pass), and of those the ones whose substitute was drawn */
static void count_car_bodies(HleRenderer *r, const HleFrame *f)
{
    for (int ci = 0; ci < f->ncalls; ci++) {
        const HleCall *c = &f->calls[ci];
        const char *part = NULL;
        size_t plen = 0;
        if (!r->callModel[ci] || c->objectIndex < 0 || c->objectIndex >= f->nobjs) continue;
        if (!car_prefix(f->objects[c->objectIndex].name, &part, &plen) || strcmp(part, "FRAME1") != 0) continue;
        int shown = 0;
        for (int i = c->firstDraw; i < c->firstDraw + c->drawCount && !shown; i++) {
            if (f->draws[i].n == 0) continue;
            if (r->pass.filter && (r->pass.filter[i] != 0) != (r->pass.filterKeep != 0)) continue;
            if (r->pass.pass != HLE_PASS_NORMAL && r->pass.hidden && r->pass.hidden[i]) continue;
            shown = 1;
        }
        if (!shown) continue;
        r->stats.carBodies++;
        r->stats.carBodiesDrawn += r->callModelDrawn[ci] != 0;
    }
}

/* tessellate the draws of every smoothed body call (allowlisted, the game's own model) into the frame's smoothing buffer */
static void smooth_bodies(HleRenderer *r, const HleFrame *f)
{
    r->nsmooth = 0;
    r->smoothLen = 0;
    if (r->drawSmoothCap < f->ndraws) {
        int cap = f->ndraws + f->ndraws / 2;
        int *g = realloc(r->drawSmooth, sizeof *g * (size_t)cap);
        if (!g) return;
        r->drawSmooth = g; r->drawSmoothCap = cap;
    }
    memset(r->drawSmooth, 0, sizeof *r->drawSmooth * (size_t)f->ndraws);
    if (!r->config.highQuality || !r->config.smoothBodies || hle_smooth_empty(&r->smoothing)) return;
    double t0 = now_s();
    for (int ci = 0; ci < f->ncalls; ci++) {
        const HleCall *c = &f->calls[ci];
        if (r->callModel[ci] || c->objectIndex < 0 || c->objectIndex >= f->nobjs) continue;
        int body = hle_smooth_body(&r->smoothing, f->objects[c->objectIndex].name, c->lod);
        if (body < 0) continue;
        float mvpf[16];
        call_clip_matrix(c, f, mvpf);
        for (int di = c->firstDraw; di < c->firstDraw + c->drawCount; di++) {
            const HleDraw *d = &f->draws[di];
            if (d->kind != 0 || d->n < 3 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
            if (r->nsmooth == r->smoothDrawCap) {
                int nc = r->smoothDrawCap ? r->smoothDrawCap * 2 : 64;
                uint32_t *a = realloc(r->smoothFirst, sizeof *a * (size_t)nc);
                if (a) r->smoothFirst = a;
                uint32_t *b = a ? realloc(r->smoothTris, sizeof *b * (size_t)nc) : NULL;
                if (!a || !b) return;
                r->smoothTris = b; r->smoothDrawCap = nc;
            }
            uint32_t first = (uint32_t)(r->smoothLen / HLE_VERTEX_STRIDE);
            int n = hle_smooth_tessellate(&r->smoothing, body, f->verts, (int)d->first, (int)(d->n / 3), c->mv, mvpf,
                                          &r->smoothVerts, &r->smoothLen, &r->smoothCap);
            if (n <= 0) continue;
            r->smoothFirst[r->nsmooth] = first;
            r->smoothTris[r->nsmooth] = (uint32_t)n;
            r->drawSmooth[di] = ++r->nsmooth;
        }
    }
    r->stats.smoothMs += (now_s() - t0) * 1000;
}

/* the smoothing index buffer: the pattern repeated, triangle t's vertices at t * verticesPerTriangle */
static void smooth_indices(HleRenderer *r, int triangles)
{
    if (triangles <= r->smoothIboTriangles && r->smoothIbo) return;
    int n = triangles > 512 ? triangles : 512;
    const HleBodySmoothing *s = &r->smoothing;
    uint32_t *idx = malloc(sizeof *idx * (size_t)n * (size_t)s->indicesPerTriangle);
    if (!idx) return;
    for (int t = 0; t < n; t++)
        for (int k = 0; k < s->indicesPerTriangle; k++)
            idx[(size_t)t * (size_t)s->indicesPerTriangle + (size_t)k] = s->pattern[k] + (uint32_t)(t * s->verticesPerTriangle);
    glBindVertexArray(r->smoothVao);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, r->smoothIbo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof *idx * (size_t)n * (size_t)s->indicesPerTriangle), idx, GL_STATIC_DRAW);
    glBindVertexArray(0);
    free(idx);
    r->smoothIboTriangles = n;
}

/* RDLF vertex attributes (40 B) at byte `base` of the bound array buffer: f32 pos[4] @0, f32 st[2] @16,
 * f32 world[3] @24 (car reflections), u8 rgba[4] @36 (rgba / 255) */
static void frame_attributes(size_t base)
{
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, HLE_VERTEX_STRIDE, (const void *)(base));
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, HLE_VERTEX_STRIDE, (const void *)(base + 16));
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, HLE_VERTEX_STRIDE, (const void *)(base + 36));
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, HLE_VERTEX_STRIDE, (const void *)(base + 24));
}

/* the refl uniforms of a reflecting draw (RHLERenderer.setReflection): mode 1 a GLB body, 2 an N64 SHEEN shell */
static void set_reflection(const HleRenderer *r, HleDrawU *u, const HleEnvScene *scene, float mode, float strength, float f0, float blur)
{
    const HleCamera *c = &scene->camera;
    u->refl[0] = mode; u->refl[1] = strength; u->refl[2] = f0; u->refl[3] = blur;
    memcpy(u->eye, c->eye, sizeof c->eye); u->eye[3] = (float)(r->env.levels - 1);
    memcpy(u->camRight, c->right, sizeof c->right); memcpy(u->camUp, c->up, sizeof c->up);
    memcpy(u->camFwd, c->forward, sizeof c->forward);
    u->camRight[3] = 0; u->camUp[3] = 0; u->camFwd[3] = 0;
}

/* The GLB substitute of one object call (RHLERenderer.drawModel): one prepared draw per primitive, each with the render state of
 * one of the call's own draws. Returns the prepared count after it. */
/* The look's scene pass: a draw's colour gain (the game's additive light in HDR), its material and whether it writes the normal /
 * motion targets (a surface: opaque or depth-writing). RHLERenderer.setLookTargets. */
static void set_look_targets(const HleRenderer *r, HleDrawState *s, int car)
{
    float material = car ? 1.0f : (s->zupd || s->decal ? 2.0f : 3.0f);
    s->u.look[0] = s->blend == BLEND_ADDITIVE ? r->pass.lightGain : 1.0f;
    s->u.look[1] = material;
    s->u.look[2] = (s->blend == BLEND_OPAQUE || s->zupd) ? 1.0f : 0.0f;
    s->u.look[3] = 0;
}

/* The look's shadow pass draws the cars' depth-writing draws (opaque, or alpha-blended cut-outs). */
static int casts_shadow(const HleDrawState *s) { return (s->blend == BLEND_OPAQUE || s->blend == BLEND_ALPHA) && s->zupd && !s->decal; }

static int prepare_model(HleRenderer *r, const HleModel *m, int callIndex, HleFrame *f, int width, int height, float sx, float sy,
                         float squeeze, const HleWidePlacement *wp, const HleEnvScene *scene, int np)
{
    const HleCall *c = &f->calls[callIndex];
    if (c->drawCount <= 0) return np;
    r->stats.callsSubstituted++;
    int body = scene && scene->bodyCall[callIndex];
    HleGlbU g;
    memset(&g, 0, sizeof g);
    call_clip_matrix(c, f, g.mvpf);
    memcpy(g.mv, c->mv, sizeof g.mv);
    int nl = c->nlights < 2 ? c->nlights : 2;
    for (int l = 0; l < 3; l++)
        for (int k = 0; k < 3; k++) { g.lightCol[l][k] = c->lightCol[l][k]; g.lightDir[l][k] = c->lightDir[l][k]; }
    g.fog[0] = c->fogMul; g.fog[1] = c->fogOfs;
    g.fog[2] = wp && wp->hasScale ? wp->scale : squeeze;
    g.fog[3] = wp ? wp->offset : 0;
    for (int pi = 0; pi < m->nprimitives; pi++) {
        const HleModelPrimitive *mp = &m->primitives[pi];
        const HleDraw *d = NULL;
        if (mp->n64Tile >= 0) {   /* game-textured: the call's draw on that tile, as it is (none this frame: nothing to draw) */
            for (int k = c->firstDraw; k < c->firstDraw + c->drawCount && !d; k++)
                if (f->draws[k].texTile == mp->n64Tile && f->draws[k].kind == 0) d = &f->draws[k];
            if (!d) continue;
        } else {
            int k = mp->drawIndex < 0 ? 0 : mp->drawIndex;
            if (k > c->drawCount - 1) k = c->drawCount - 1;
            d = &f->draws[c->firstDraw + k];
        }
        HleDrawState s;
        hle_draw_state(r, d, sx, &s);
        if (r->pass.pass == HLE_PASS_LOOK_SHADOW && !casts_shadow(&s)) continue;
        if (r->pass.pass == HLE_PASS_LOOK_SCENE) set_look_targets(r, &s, r->pass.carCall && r->pass.carCall[callIndex]);
        HlePrepared *p = &r->prep[np];
        memset(p, 0, sizeof *p);
        p->call = callIndex;
        if (mp->n64Tile >= 0) {
            hle_bind_tiles(r, f, d, &s, p);   /* TEXCOORD_0 are the N64's s, t: the draw's own tiles sample them */
        } else {
            /* TEXEL0/1 = the GLB texture in its own normalized space: tc = uv*W - 0.5*bilinear (+0.5 in sample_tile) -> uv */
            float lin = mp->linear ? 1.0f : 0.0f, tw = (float)mp->texW, th = (float)mp->texH;
            float tile[4] = { tw, th, 0.5f * lin, 0.5f * lin }, tsize[4] = { tw, th, lin, 1 };
            memset(s.u.tile, 0, sizeof s.u.tile);
            memset(s.u.tsize, 0, sizeof s.u.tsize);
            for (int k = 0; k < 2; k++) { memcpy(s.u.tile[k], tile, sizeof tile); memcpy(s.u.tsize[k], tsize, sizeof tsize); }
            s.u.lod[0] = 0; s.u.lod[1] = 0;
            GLuint smp = sampler(r, mp->wrapS, mp->wrapT, mp->linear, 0, 0);
            for (int k = 0; k < 8; k++) { p->tex[k] = k < 2 && mp->texture ? mp->texture : r->dummy; p->samp[k] = smp; }
        }
        if (r->config.highQuality && r->config.pixelFog && (d->geomBits & 0x10000) != 0) {   /* the call's own fog, per pixel */
            s.u.fogp[0] = 1; s.u.fogp[1] = c->fogMul; s.u.fogp[2] = c->fogOfs;
        }
        if (body) {   /* a GLB car body: paint, or glass a little more reflective and sharper */
            if (mp->glass) set_reflection(r, &s.u, scene, 1, 0.9f, 0.08f, 0.5f);
            else set_reflection(r, &s.u, scene, 1, 0.7f, 0.04f, 2);
        }
        if (r->pass.pass == HLE_PASS_LOOK_SHADOW) { p->sx = 0; p->sy = 0; p->sw = width; p->sh = height; }
        else if (!scissor_rect(d, width, height, sx, sy, squeeze, wp, p)) { r->stats.drawsSkipped++; continue; }
        g.factor[0] = mp->factor[0]; g.factor[1] = mp->factor[1]; g.factor[2] = mp->factor[2]; g.factor[3] = mp->factor[3];
        g.flags[0] = mp->hasColor;
        g.flags[1] = !mp->hasColor && mp->hasNormal && (d->geomBits & 0x20000) != 0;
        g.flags[2] = (d->geomBits & 0x10000) != 0;
        g.flags[3] = nl;
        r->glbU[np] = g;
        p->source = HLE_SOURCE_MODEL;
        p->primitive = mp;
        p->glb = np;
        p->blend = s.blend; p->zcmp = s.zcmp; p->zupd = s.zupd; p->alphaToCoverage = s.alphaToCoverage;
        memcpy(r->ustage + (size_t)np * r->ubo_stride, &s.u, sizeof s.u);
        np++;
        r->stats.drawsSubmitted++;
        r->stats.triangles += (mp->indexCount ? mp->indexCount : mp->vertexCount) / 3;
        r->stats.uberDraws++;
    }
    return np;
}

/* the time each frame may spend building models (hle_models.c): about a quarter of a 60 Hz frame */
#define HLE_MODEL_BUILD_MS 4.0

/* NEW (view only, high quality): the game's smoke puffs (objects SMOKE*) fade out as they come near the eye or grow over a large part of
 * the screen. The game draws them with no near clipping (F3DEX2.NoN), so a puff the camera passes covers the bottom of the screen with one
 * flat grey quad for a frame or two. Measured in a solo online room (Track 3, 1 lap): a smoke triangle over a quarter of the screen in 0.9 %
 * of the frames as built, 1.8 % with the draw-time interpolation (which shows each built frame about twice); of 233 such draws 38 were
 * within 2 ft of the eye, 95 within 5 ft and 100 farther (mean area 60 % of the screen): a fade by distance alone left most of them.
 * The fade is the smaller of: by distance, fully shown from SMOKE_FADE_FAR, gone at SMOKE_FADE_NEAR (clip w, 16 units per foot); by size,
 * fully shown up to SMOKE_FADE_SMALL of the screen, gone at SMOKE_FADE_LARGE (NDC area: the whole screen is 4). A draw with a vertex at or
 * behind the eye plane is gone. The Original look draws them as the game does. Returns the fade for HleDrawU.ext[1] (1 .. 1023: alpha times
 * fade / 1024), 0 for none (not a smoke draw, or neither near nor large), -1 for nothing left. */
#define SMOKE_FADE_NEAR (2.0f * 16)
#define SMOKE_FADE_FAR (5.0f * 16)
#define SMOKE_FADE_SMALL 0.5f
#define SMOKE_FADE_LARGE 1.0f
static int smoke_near_fade(const HleRenderer *r, const HleFrame *f, const HleDraw *d, const uint8_t *vdata)
{
    if (!r->config.highQuality || d->kind != 0 || d->call < 0 || d->call >= f->ncalls) return 0;
    int o = f->calls[d->call].objectIndex;
    if (o < 0 || o >= f->nobjs || strncmp(f->objects[o].name, "SMOKE", 5) != 0) return 0;
    if ((uint64_t)d->first + d->n > (uint64_t)f->nverts) return 0;
    float nearest = 1e30f, area = 0;
    for (uint32_t t = 0; t + 3 <= d->n; t += 3) {
        float x[3], y[3];
        for (int k = 0; k < 3; k++) {
            float p[4];
            memcpy(p, vdata + (size_t)(d->first + t + k) * HLE_VERTEX_STRIDE, sizeof p);
            if (!(p[3] > 0)) return -1;
            if (p[3] < nearest) nearest = p[3];
            x[k] = p[0] / p[3]; y[k] = p[1] / p[3];
        }
        area += fabsf((x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0])) * 0.5f;
    }
    float byDistance = (nearest - SMOKE_FADE_NEAR) / (SMOKE_FADE_FAR - SMOKE_FADE_NEAR);
    float bySize = (SMOKE_FADE_LARGE - area) / (SMOKE_FADE_LARGE - SMOKE_FADE_SMALL);
    float fade = byDistance < bySize ? byDistance : bySize;
    if (fade >= 1) return 0;
    int k = (int)(1024 * fade);
    return k < 1 ? -1 : k;
}

static void encode_frame(HleRenderer *r, HleFrame *f, int width, int height, const uint8_t *verts);
void hle_renderer_encode(HleRenderer *r, HleFrame *f, int width, int height, const uint8_t *verts)
{
    if (!f || width <= 0 || height <= 0 || f->fbW <= 0 || f->fbH <= 0) return;
    /* high quality, a front-end screen on a wide target: its background into the 4:3 picture the sides are made from (an encode of
     * its draws, hle_backdrop.c), then the sides, before the frame's draws */
    hle_backdrop_prepare(r, f, width, height, verts);
    hle_backdrop_draw_sides(r, f, width, height);
    /* NEW: a covering wide picture (the title screen) stands for the background's own draws */
    if (r->pass.filter == NULL && hle_backdrop_covers(r, f, width, height)) {
        r->pass.filter = r->backdrop.keep;
        r->pass.filterKeep = 0;
        encode_frame(r, f, width, height, verts);
        r->pass.filter = NULL;
        r->pass.filterKeep = 0;
        return;
    }
    encode_frame(r, f, width, height, verts);
}

static void encode_frame(HleRenderer *r, HleFrame *f, int width, int height, const uint8_t *verts)
{
    hle_tex_begin_frame(&r->textures);
    if (!r->backdrop.encoding) hle_models_pump(&r->models, HLE_MODEL_BUILD_MS);
    const uint8_t *vdata = verts ? verts : f->verts;
    size_t vbytes = (size_t)f->nverts * HLE_VERTEX_STRIDE;
    /* glyphs of font pages with glyph cells drawn from their cells (hle_glyph.c) */
    const uint8_t *fitted = hle_glyph_fit(f, vdata, &r->textures, &r->glyph_verts, &r->glyph_verts_cap);
    if (fitted) vdata = fitted;

    float fbW = (float)f->fbW, fbH = (float)f->fbH;
    float sx = (float)width / fbW, sy = (float)height / fbH;
    float squeeze = (4.0f / 3.0f) / r->config.aspect;

    /* substituted object calls, smoothed bodies */
    int modelPrimitives = substitute_calls(r, f);
    if (modelPrimitives < 0) modelPrimitives = 0;
    smooth_bodies(r, f);
    /* high quality: the sky's panels on their surface of revolution, after the frame's vertices (a sky draw: one prepared
     * draw per panel, each from its padded texture) */
    int roundSky = r->config.highQuality && r->config.roundSky && hle_sky_build(&r->sky, &r->skyAxis, f, vdata);

    /* prepare pass: states, textures, scissor, uniforms (staged for one UBO upload) */
    size_t skyBytes = roundSky ? r->sky.nbytes : 0;   /* the round sky's vertices after the frame's */
    /* (a forest wall: one more prepared draw, its layers) */
    int nprep = f->ndraws + modelPrimitives + (roundSky ? r->sky.nspans : 0) + (r->config.highQuality && r->config.trees3D ? f->ndraws : 0);
    if (!reserve_prepared(r, nprep)) { hle_tex_end_frame(&r->textures); return; }
    size_t need = (size_t)(nprep > 0 ? nprep : 1) * r->ubo_stride;
    int np = 0, skyPanelMade = 0;
    uint32_t zimg = 0;
    uint32_t lastCimg = f->ndraws ? f->draws[f->ndraws - 1].cimgAddr : 0;
    int smoothMost = 0;
    const HleWidePlacement *placements = NULL;
    if (r->config.raceLayout) {
        HleWideLayout *L = &r->layout;
        if (!(L->frame == f->serial && L->width == width && L->height == height)) {
            L->valid = hle_wide_layout(L, f, f->verts, width, height, squeeze);
            L->frame = f->serial; L->width = width; L->height = height;
        }
        if (L->valid) placements = L->p;
    }
    r->layoutViewWidening = placements ? r->layout.maxViewWidening : 1;
    /* high quality: the volumetric trees and forest walls of the draws this pass draws (hle_forest.c): a tree draw is one prepared
     * draw of its plan; a wall draw is drawn as it is, then its layers (vertex records after the frame's and the round sky's) */
    const int forest = r->config.highQuality && r->config.trees3D && hle_forest_gl_ready(r) &&
                       hle_forest_prepare(&r->forest, &r->textures, f, vdata, r->pass.pass == HLE_PASS_LOOK_SCENE ? r->pass.prevVerts : NULL, r->pass.filter,
                                          r->pass.filterKeep, placements, squeeze);
    /* car paint reflections: the environment (unit 8) and this frame's camera / SHEEN shells / car bodies */
    const HleEnvScene *scene = hle_env_reflecting(r) && hle_env_ready(r) ? hle_env_scene(r, f, f->verts) : NULL;
    for (int i = 0; i < f->ndraws; i++) {
        const HleDraw *d = &f->draws[i];
        if (d->n == 0) { r->stats.drawsSkipped++; continue; }
        if (r->pass.filter && (r->pass.filter[i] != 0) != (r->pass.filterKeep != 0)) continue;
        if (r->pass.pass != HLE_PASS_NORMAL && r->pass.hidden && r->pass.hidden[i]) continue;
        if (d->kind == 0 && !r->pass.hasFirstScene) {   /* the x placement of the first 3D draw (the look's screen projection) */
            const HleWidePlacement *fp = placements ? &placements[i] : NULL;
            r->pass.hasFirstScene = 1;
            r->pass.firstSceneScale = fp && fp->hasScale ? fp->scale : squeeze;
            r->pass.firstSceneOffset = fp ? fp->offset : 0;
        }
        /* (config.hiddenObjects: empty in the app, not ported) */
        if (d->kind == 2 && i + 1 < f->ndraws && zimg == 0 && d->cimgAddr != lastCimg) zimg = d->cimgAddr;
        if (d->kind == 2 && d->cimgAddr == zimg && zimg != 0) { r->stats.drawsSkipped++; continue; }   /* z clear */
        if (d->call >= 0 && d->call < f->ncalls && r->callModel[d->call]) {   /* an object call drawn from its GLB */
            /* at the first of the call's draws this pass draws: its first draw may be empty (every triangle culled by the
             * interpreter) or left out of the pass, and the GLB was then never drawn */
            if (!r->callModelDrawn[d->call]) {
                r->callModelDrawn[d->call] = 1;
                np = prepare_model(r, r->callModel[d->call], d->call, f, width, height, sx, sy, squeeze, placements ? &placements[i] : NULL,
                                   scene, np);
            }
            continue;
        }
        /* GL port: a draw reading past the vertex section would read outside
         * the VBO (Metal: past the buffer); skipped. */
        if ((uint64_t)d->first + d->n > (uint64_t)f->nverts) { r->stats.drawsSkipped++; continue; }
        int smokeFade = smoke_near_fade(r, f, d, vdata);
        if (smokeFade < 0) { r->stats.drawsSkipped++; continue; }   /* a smoke puff at the eye: faded out */
        HleDrawState s;
        hle_draw_state(r, d, sx, &s);
        s.u.ext[1] = smokeFade;
        int forestPlan = forest ? hle_forest_plan(&r->forest, i) : -1;
        const HleForestPlan *wallPlan = forestPlan >= 0 && r->forest.plans[forestPlan].wall ? &r->forest.plans[forestPlan] : NULL;
        const HleForestPlan *wholeStrip = NULL;
        /* a wall with model trees: drawn by the forest (its understory, the trees; in the shadow pass the trees alone) */
        if (wallPlan && (wallPlan->understory || wallPlan->nmodelBatches > 0)) wallPlan = NULL;
        if (wallPlan && r->pass.pass == HLE_PASS_LOOK_SHADOW) continue;   /* a wall casts no shadow (its trees are its own picture) */
        if (forestPlan >= 0 && !wallPlan) {   /* a tree draw as the forest: the draw's state, textures, fog and scissor, drawn opaque */
            if (r->pass.pass == HLE_PASS_LOOK_SCENE) set_look_targets(r, &s, 0);
            HlePrepared *p = &r->prep[np];
            memset(p, 0, sizeof *p);
            p->call = d->call;
            hle_bind_tiles(r, f, d, &s, p);
            const HleWidePlacement *wp = placements ? &placements[i] : NULL;
            s.u.xf[0] = wp && wp->hasScale ? wp->scale : squeeze;
            s.u.xf[1] = wp ? wp->offset : 0;
            if (r->config.pixelFog && d->pixelFog) { s.u.fogp[0] = 1; s.u.fogp[1] = d->fogMul; s.u.fogp[2] = d->fogOfs; }
            if (r->pass.pass == HLE_PASS_LOOK_SHADOW) { p->sx = 0; p->sy = 0; p->sw = width; p->sh = height; }
            else if (!scissor_rect(d, width, height, sx, sy, squeeze, wp, p)) { r->stats.drawsSkipped++; continue; }
            p->source = HLE_SOURCE_FOREST;
            p->forestPlan = forestPlan;
            p->blend = BLEND_OPAQUE; p->zcmp = s.zcmp; p->zupd = s.zupd; p->alphaToCoverage = s.alphaToCoverage;
            memcpy(r->ustage + (size_t)np * r->ubo_stride, &s.u, sizeof s.u);
            np++;
            r->stats.drawsSubmitted++;
            r->stats.uberDraws++;
            /* a wall with model trees whose columns keep the game's whole strip (their trees turned away): those triangles again,
             * drawn as the game draws the draw (below, its layer records in place of its own) */
            const HleForestPlan *fp = &r->forest.plans[forestPlan];
            if (!(fp->wall && fp->understory && fp->layerCount > 0) || r->pass.pass == HLE_PASS_LOOK_SHADOW) continue;
            wholeStrip = fp;
        }
        if (r->pass.pass == HLE_PASS_LOOK_SHADOW && !casts_shadow(&s)) continue;
        if (r->pass.pass == HLE_PASS_LOOK_SCENE)
            set_look_targets(r, &s, d->call >= 0 && d->call < f->ncalls && r->pass.carCall && r->pass.carCall[d->call]);
        if (((d->omH >> 17) & 3) != 0 && ((d->omH >> 20) & 3) == 1 && (d->omH & 0x10000) != 0) r->stats.unmodelled++;
        HlePrepared *p = &r->prep[np];
        memset(p, 0, sizeof *p);
        p->call = d->call;
        hle_bind_tiles(r, f, d, &s, p);
        int hq = r->config.highQuality;
        const HleWidePlacement *wp = placements ? &placements[i] : NULL;
        s.u.xf[0] = wp && wp->hasScale ? wp->scale : squeeze;
        s.u.xf[1] = wp ? wp->offset : 0;
        if (hq && r->config.pixelFog && d->pixelFog) { s.u.fogp[0] = 1; s.u.fogp[1] = d->fogMul; s.u.fogp[2] = d->fogOfs; }
        if (scene && d->call >= 0 && d->call < f->ncalls && scene->sheenCall[d->call]) {   /* an N64 car's SHEEN shell: the real environment */
            set_reflection(r, &s.u, scene, 2, 0.6f, 0.04f, 1.5f);
            float ts = 512 * d->texScale[0], tt = 512 * d->texScale[1];
            s.u.camRight[3] = 1 / (ts > 1e-6f ? ts : 1e-6f); s.u.camUp[3] = 1 / (tt > 1e-6f ? tt : 1e-6f);
        }
        if (r->pass.pass == HLE_PASS_LOOK_SHADOW) { p->sx = 0; p->sy = 0; p->sw = width; p->sh = height; }
        else if (!scissor_rect(d, width, height, sx, sy, squeeze, wp, p)) { r->stats.drawsSkipped++; continue; }
        int sm = r->drawSmooth ? r->drawSmooth[i] : 0;
        if (sm) {   /* a smoothed body draw: its sub-triangles */
            p->source = HLE_SOURCE_SMOOTH;
            p->first = r->smoothFirst[sm - 1];
            p->n = r->smoothTris[sm - 1];
            if ((int)p->n > smoothMost) smoothMost = (int)p->n;
            r->stats.trianglesSmoothed += (int)p->n;
            r->stats.triangles += (int)p->n * r->smoothing.indicesPerTriangle / 3;
        } else if (wholeStrip) {
            p->source = HLE_SOURCE_FRAME;
            p->first = (uint32_t)(f->nverts + (int)(skyBytes / HLE_VERTEX_STRIDE) + wholeStrip->layerFirst);
            p->n = (uint32_t)wholeStrip->layerCount;
        } else {
            p->source = HLE_SOURCE_FRAME;
            p->first = d->first; p->n = d->n;
        }
        p->blend = s.blend; p->zcmp = s.zcmp; p->zupd = s.zupd; p->alphaToCoverage = s.alphaToCoverage;
        r->stats.drawsSubmitted++;
        if (roundSky && r->sky.spanCount[i] >= 0) {   /* the round sky: the draw's panels */
            HlePrepared base = *p;
            for (int k = 0; k < r->sky.spanCount[i]; k++) {
                const HleSkySpan *span = &r->sky.spans[r->sky.spanFirst[i] + k];
                HlePrepared *q = &r->prep[np];
                HleDrawU u = s.u;
                *q = base;
                q->source = HLE_SOURCE_FRAME;
                q->first = (uint32_t)(f->nverts + span->first); q->n = (uint32_t)span->count;
                if (r->config.skySeams && span->panel >= 0) {   /* a clamped panel from its padded texture (at most one made per encode) */
                    int made = 0;
                    GLuint padded = hle_sky_panel_texture(r, f, span->panel, !skyPanelMade, &made);
                    skyPanelMade |= made;
                    if (padded) {
                        q->tex[0] = padded;
                        q->samp[0] = sampler(r, 2, 2, 1, 1, 1);
                        u.tile[0][2] -= HLE_SKY_PADDING; u.tile[0][3] -= HLE_SKY_PADDING;
                        u.tsize[0][0] += 2 * HLE_SKY_PADDING; u.tsize[0][1] += 2 * HLE_SKY_PADDING;
                    }
                }
                memcpy(r->ustage + (size_t)np * r->ubo_stride, &u, sizeof u);
                np++;
                r->stats.triangles += span->count / 3;
            }
            r->stats.uberDraws++;
            continue;
        }
        memcpy(r->ustage + (size_t)np * r->ubo_stride, &s.u, sizeof s.u);
        np++;
        if (p->source == HLE_SOURCE_FRAME) r->stats.triangles += (int)(d->n / 3);
        r->stats.uberDraws++;   /* every draw uses the uber combiner in this port */
        if (wallPlan && wallPlan->layerCount > 0) {   /* a forest wall's layers behind it, with its state */
            HlePrepared *q = &r->prep[np];
            *q = *p;
            q->source = HLE_SOURCE_FRAME;
            q->first = (uint32_t)(f->nverts + (int)(skyBytes / HLE_VERTEX_STRIDE) + wallPlan->layerFirst);
            q->n = (uint32_t)wallPlan->layerCount;
            memcpy(r->ustage + (size_t)np * r->ubo_stride, &s.u, sizeof s.u);
            np++;
            r->stats.triangles += wallPlan->layerCount / 3;
        }
    }

    if (r->pass.pass != HLE_PASS_LOOK_SHADOW) count_car_bodies(r, f);

    /* GL state for the pass */
    GLboolean cull = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_CULL_FACE);              /* face culling was done by the interpreter (ucode semantics) */
    glEnable(GL_DEPTH_CLAMP);             /* Metal setDepthClipMode(.clamp): F3DEX2.NoN, the RDP clamps z */
    glEnable(GL_DEPTH_TEST);              /* always on: GL skips depth writes when the test is off */
    glEnable(GL_SCISSOR_TEST);
    if (r->smoothLen && r->smoothVao) {
        smooth_indices(r, smoothMost);
        glBindBuffer(GL_ARRAY_BUFFER, r->smoothVbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)r->smoothLen, r->smoothVerts, GL_STREAM_DRAW);
    }
    /* the pass's programs: the normal ones, the look's scene pass (normal / motion targets, view transform), or its shadow pass */
    const int lookScene = r->pass.pass == HLE_PASS_LOOK_SCENE, lookShadow = r->pass.pass == HLE_PASS_LOOK_SHADOW;
    GLuint frameProg = lookScene ? r->lookProg : lookShadow ? r->shadowProg : r->prog;
    GLuint modelProg = lookScene ? r->lookGlbProg : lookShadow ? r->shadowGlbProg : r->glbProg;
    const HleGlbLocations normalGlbLoc = { r->loc_glb_mvpf, r->loc_glb_mv, r->loc_glb_factor, r->loc_glb_lightCol, r->loc_glb_lightDir,
                                           r->loc_glb_flags, r->loc_glb_fog, -1, -1, -1, -1 };
    const HleGlbLocations *GL_ = lookScene ? &r->lookGlbLoc : lookShadow ? &r->shadowGlbLoc : &normalGlbLoc;
    glUseProgram(frameProg);
    if (scene) { glActiveTexture(GL_TEXTURE0 + HLE_ENV_TEXTURE_UNIT); glBindTexture(GL_TEXTURE_CUBE_MAP, r->env.cube); }
    glBindVertexArray(r->vao);
    glBindBuffer(GL_ARRAY_BUFFER, r->vbo);
    size_t layerBytes = forest ? r->forest.nlayerBytes : 0;   /* the forest walls' layers after the round sky's */
    size_t allBytes = vbytes + skyBytes + layerBytes;
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(allBytes > 16 ? allBytes : 16), NULL, GL_STREAM_DRAW);   /* orphan */
    if (vbytes) glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)vbytes, vdata);
    if (skyBytes) glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)vbytes, (GLsizeiptr)skyBytes, r->sky.bytes);
    if (layerBytes) glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(vbytes + skyBytes), (GLsizeiptr)layerBytes, r->forest.layerBytes);
    if (lookScene) {   /* attribute 4: the positions 1/60 s earlier (or the vertices themselves: no motion); the round sky's as they are */
        if (r->pass.prevVbo && r->pass.prevVerts) {
            glBindBuffer(GL_ARRAY_BUFFER, r->pass.prevVbo);
            glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(allBytes > 16 ? allBytes : 16), NULL, GL_STREAM_DRAW);
            if (vbytes) glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)vbytes, r->pass.prevVerts);
            if (skyBytes) glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)vbytes, (GLsizeiptr)skyBytes, r->sky.bytes);
            if (layerBytes)
                glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(vbytes + skyBytes), (GLsizeiptr)layerBytes, r->forest.layerPrevBytes);
        }
        glBindBuffer(GL_ARRAY_BUFFER, r->pass.prevVbo && r->pass.prevVerts ? r->pass.prevVbo : r->vbo);
        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, HLE_VERTEX_STRIDE, (const void *)0);
        glBindBuffer(GL_ARRAY_BUFFER, r->vbo);
        glUniform4fv(r->lookLoc[0], 1, r->pass.kick);
        glUniform4fv(r->lookLoc[1], 1, r->pass.jitter);
    }
    if (lookShadow) glUniformMatrix4fv(r->shadowLoc, 1, GL_FALSE, r->pass.light);
    glBindBuffer(GL_UNIFORM_BUFFER, r->ubo);
    glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)need, NULL, GL_STREAM_DRAW);
    if (np) glBufferSubData(GL_UNIFORM_BUFFER, 0, (GLsizeiptr)((size_t)np * r->ubo_stride), r->ustage);

    if (forest) { hle_forest_upload(r); hle_forest_models_upload(r); }   /* the forest's instances and uniforms, the model trees' */
    if (lookShadow) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(1.5f, 1.0f); }   /* the shadow map's bias */
    int curBlend = -1, curZc = -1, curZu = -1, curA2c = 0;
    int curSource = HLE_SOURCE_FRAME;
    const HleModelPrimitive *curPrimitive = NULL;
    GLuint curTex[8] = { 0 }, curSamp[8] = { 0 };
    int texValid = 0;
    for (int j = 0; j < np; j++) {
        const HlePrepared *p = &r->prep[j];
        int blend = lookShadow ? BLEND_OPAQUE : p->blend, zcmp = lookShadow || p->zcmp, zupd = lookShadow || p->zupd;
        if (blend != curBlend) { hle_set_blend(blend); curBlend = blend; }
        if (zcmp != curZc) { glDepthFunc(zcmp ? GL_LEQUAL : GL_ALWAYS); curZc = zcmp; }
        if (zupd != curZu) { glDepthMask(zupd ? GL_TRUE : GL_FALSE); curZu = zupd; }
        if (p->alphaToCoverage != curA2c) {
            if (p->alphaToCoverage) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE); else glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
            curA2c = p->alphaToCoverage;
        }
        glScissor(p->sx, p->sy, p->sw, p->sh);
        for (int k = 0; k < 8; k++) {
            if (!texValid || curTex[k] != p->tex[k]) {
                glActiveTexture(GL_TEXTURE0 + k);
                glBindTexture(GL_TEXTURE_2D, p->tex[k]);
                curTex[k] = p->tex[k];
            }
            if (!texValid || curSamp[k] != p->samp[k]) { glBindSampler((GLuint)k, p->samp[k]); curSamp[k] = p->samp[k]; }
        }
        texValid = 1;
        hle_glBindBufferRange(GL_UNIFORM_BUFFER, 0, r->ubo, (GLintptr)((size_t)j * r->ubo_stride), (GLsizeiptr)sizeof(HleDrawU));
        if (p->source == HLE_SOURCE_FOREST) {   /* the forest (its own programs and vertex array), then this pass's back */
            hle_forest_draw(r, p->forestPlan);
            texValid = 0;   /* (the model trees bind their own textures and samplers) */
            glUseProgram(curSource == HLE_SOURCE_MODEL ? modelProg : frameProg);
            if (curSource == HLE_SOURCE_SMOOTH) { glBindVertexArray(r->smoothVao); glBindBuffer(GL_ARRAY_BUFFER, r->smoothVbo); }
            else { glBindVertexArray(r->vao); glBindBuffer(GL_ARRAY_BUFFER, r->vbo); }
            curPrimitive = NULL;
            continue;
        }
        if (lookScene) {   /* the draw's motion: the previous positions (draw list), else its call's own */
            float m[4] = { 0, 0, p->source == HLE_SOURCE_FRAME && r->pass.prevVbo && r->pass.prevVerts ? 1.0f : 0.0f, 0 };
            if (p->source != HLE_SOURCE_FRAME && r->pass.callMotion && p->call >= 0 && p->call < f->ncalls) {
                m[0] = r->pass.callMotion[p->call][0]; m[1] = r->pass.callMotion[p->call][1];
            }
            if (p->source == HLE_SOURCE_MODEL) {
                if (curSource != HLE_SOURCE_MODEL) glUseProgram(modelProg);
                glUniform4fv(GL_->viewKick, 1, r->pass.kick);
                glUniform4fv(GL_->viewJitter, 1, r->pass.jitter);
                glUniform4fv(GL_->viewMotion, 1, m);
            } else {
                if (curSource == HLE_SOURCE_MODEL) glUseProgram(frameProg);
                glUniform4fv(r->lookLoc[2], 1, m);
            }
        }
        if (lookShadow && p->source == HLE_SOURCE_MODEL && curSource != HLE_SOURCE_MODEL) {
            glUseProgram(modelProg);
            glUniformMatrix4fv(GL_->light, 1, GL_FALSE, r->pass.light);
        }
        if (p->source != curSource) {
            if (p->source == HLE_SOURCE_MODEL) glUseProgram(modelProg);
            else if (curSource == HLE_SOURCE_MODEL) glUseProgram(frameProg);
            if (p->source == HLE_SOURCE_FRAME) { glBindVertexArray(r->vao); glBindBuffer(GL_ARRAY_BUFFER, r->vbo); }
            else if (p->source == HLE_SOURCE_SMOOTH) { glBindVertexArray(r->smoothVao); glBindBuffer(GL_ARRAY_BUFFER, r->smoothVbo); }
            curSource = p->source;
            curPrimitive = NULL;
        }
        if (p->source == HLE_SOURCE_FRAME) {
            glDrawArrays(GL_TRIANGLES, (GLint)p->first, (GLsizei)p->n);
        } else if (p->source == HLE_SOURCE_SMOOTH) {
            /* (no base vertex in WebGL 2 / GLES 3.0: the attributes start at the draw's first vertex instead) */
            frame_attributes((size_t)p->first * HLE_VERTEX_STRIDE);
            glDrawElements(GL_TRIANGLES, (GLsizei)(p->n * (uint32_t)r->smoothing.indicesPerTriangle), GL_UNSIGNED_INT, (const void *)0);
        } else {
            const HleGlbU *g = &r->glbU[p->glb];
            const HleModelPrimitive *mp = p->primitive;
            glUniformMatrix4fv(GL_->mvpf, 1, GL_FALSE, g->mvpf);
            glUniformMatrix4fv(GL_->mv, 1, GL_FALSE, g->mv);
            glUniform4fv(GL_->factor, 1, g->factor);
            glUniform4fv(GL_->lightCol, 3, &g->lightCol[0][0]);
            glUniform4fv(GL_->lightDir, 3, &g->lightDir[0][0]);
            glUniform4iv(GL_->flags, 1, g->flags);
            glUniform4fv(GL_->fog, 1, g->fog);
            if (mp != curPrimitive) { glBindVertexArray(mp->vao); curPrimitive = mp; }
            if (mp->ibo) glDrawElements(GL_TRIANGLES, (GLsizei)mp->indexCount, GL_UNSIGNED_INT, (const void *)0);
            else glDrawArrays(GL_TRIANGLES, 0, (GLsizei)mp->vertexCount);
        }
    }

    /* restore: depth test / blend / scissor / depth clamp off, depth writes on
     * (so the caller's next glClear clears depth), defaults for func / blend,
     * no samplers (others rely on texture parameters), program / VAO 0 */
    if (scene) { glActiveTexture(GL_TEXTURE0 + HLE_ENV_TEXTURE_UNIT); glBindTexture(GL_TEXTURE_CUBE_MAP, 0); }
    if (lookScene) { glBindVertexArray(r->vao); glDisableVertexAttribArray(4); }
    if (lookShadow) { glDisable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(0, 0); }
    for (int k = 7; k >= 0; k--) {
        glActiveTexture(GL_TEXTURE0 + k);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindSampler((GLuint)k, 0);
    }
    glDisable(GL_BLEND);
    if (curA2c) glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);
    glDisable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_CLAMP);
    if (cull) glEnable(GL_CULL_FACE);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, 0);
    if (forest) glBindBufferBase(GL_UNIFORM_BUFFER, 1, 0);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
    glUseProgram(0);
    hle_sky_panels_end_frame(r);
    hle_tex_end_frame(&r->textures);
}

/* ---- high quality: the multisampled target ----
 * Drawn 4x multisampled, resolved into a single-sample RGBA8 texture (a multisample blit needs identical formats, and the
 * window's default framebuffer may be RGB8 or RGBA8), then blitted to the framebuffer bound at hle_target_begin. */
static GLint g_target_prev_fbo;

static void target_free(HleRenderer *r)
{
    if (r->msaaFbo) glDeleteFramebuffers(1, &r->msaaFbo);
    if (r->resolveFbo) glDeleteFramebuffers(1, &r->resolveFbo);
    if (r->msaaColor) glDeleteRenderbuffers(1, &r->msaaColor);
    if (r->msaaDepth) glDeleteRenderbuffers(1, &r->msaaDepth);
    if (r->resolveTex) glDeleteTextures(1, &r->resolveTex);
    r->msaaFbo = r->resolveFbo = r->msaaColor = r->msaaDepth = r->resolveTex = 0;
    r->targetW = r->targetH = r->targetSamples = 0;
}

static int target_make(HleRenderer *r, int width, int height)
{
    GLint most = 0;
    glGetIntegerv(GL_MAX_SAMPLES, &most);
    int samples = most < HLE_MSAA_SAMPLES ? (int)most : HLE_MSAA_SAMPLES;
    if (samples < 2) return 0;
    glGenRenderbuffers(1, &r->msaaColor);
    glBindRenderbuffer(GL_RENDERBUFFER, r->msaaColor);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA8, width, height);
    glGenRenderbuffers(1, &r->msaaDepth);
    glBindRenderbuffer(GL_RENDERBUFFER, r->msaaDepth);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH_COMPONENT24, width, height);   /* the window's depth: 24 bits */
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    glGenFramebuffers(1, &r->msaaFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, r->msaaFbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, r->msaaColor);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, r->msaaDepth);
    int ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glGenTextures(1, &r->resolveTex);
    glBindTexture(GL_TEXTURE_2D, r->resolveTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &r->resolveFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, r->resolveFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r->resolveTex, 0);
    ok = ok && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)g_target_prev_fbo);
    if (!ok) { fprintf(stderr, "[hle] multisampled target incomplete: drawing without MSAA\n"); target_free(r); return 0; }
    r->targetW = width; r->targetH = height; r->targetSamples = samples;
    return 1;
}

int hle_target_begin(HleRenderer *r, int width, int height)
{
    r->samples = 1;
    if (!r->config.highQuality) { if (r->msaaFbo) target_free(r); return 0; }
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &g_target_prev_fbo);
    if (r->targetW != width || r->targetH != height || !r->msaaFbo) {
        target_free(r);
        if (!target_make(r, width, height)) return 0;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, r->msaaFbo);
    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glDepthMask(GL_TRUE);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    r->samples = r->targetSamples;
    return 1;
}

void hle_target_end(HleRenderer *r, int width, int height)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, r->msaaFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r->resolveFbo);
    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, r->resolveFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)g_target_prev_fbo);
    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)g_target_prev_fbo);
    r->samples = 1;
}

uint8_t *hle_renderer_render(HleRenderer *r, HleFrame *f, int width, int height)
{
    GLint prevFbo = 0, vp[4] = { 0 };
    GLfloat cc[4] = { 0 };
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, cc);
    GLboolean sc = glIsEnabled(GL_SCISSOR_TEST);

    GLuint fbo = 0, color = 0, depth = 0;
    glGenFramebuffers(1, &fbo);
    glGenTextures(1, &color);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, width, height);   /* Metal: depth32Float */
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    uint8_t *out = NULL;
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
        glViewport(0, 0, width, height);
        glDisable(GL_SCISSOR_TEST);
        glDepthMask(GL_TRUE);
        glClearColor(0, 0, 0, 1);
        glClearDepth(1.0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        hle_env_update(r, f, NULL, 6);   /* car reflections: the whole environment (binds its own target, puts this one back) */
        hle_renderer_encode(r, f, width, height, NULL);
        size_t row = (size_t)width * 4;
        uint8_t *px = malloc(row * (size_t)height);
        out = malloc(row * (size_t)height);
        if (px && out) {
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, px);
            /* GL rows are bottom-up; the Metal readback (and png_write) are top row first */
            for (int y = 0; y < height; y++) memcpy(out + (size_t)y * row, px + (size_t)(height - 1 - y) * row, row);
        } else { free(out); out = NULL; }
        free(px);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(1, &depth);
    glDeleteTextures(1, &color);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glClearColor(cc[0], cc[1], cc[2], cc[3]);
    if (sc) glEnable(GL_SCISSOR_TEST);
    return out;
}
