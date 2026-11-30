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
 * Not ported: GLB object substitution (RHLEModels.swift / drawModel;
 * Resources/models is empty), the generated per-key combiner functions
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
    if (!hle_glBindBufferRange) hle_glBindBufferRange = (PFNGLBINDBUFFERRANGEPROC)SDL_GL_GetProcAddress("glBindBufferRange");
    if (!hle_glBindBufferRange) { fprintf(stderr, "[hle] missing entry point glBindBufferRange\n"); return -1; }
    r->prog = hle_shaders_program();
    if (!r->prog) { fprintf(stderr, "[hle] shader build failed\n"); return -1; }
    r->envFaceVPLoc = glGetUniformLocation(r->prog, "u_faceVP");
    r->envPassLoc = glGetUniformLocation(r->prog, "u_envPass");

    glGenVertexArrays(1, &r->vao);
    glGenBuffers(1, &r->vbo);
    glBindVertexArray(r->vao);
    glBindBuffer(GL_ARRAY_BUFFER, r->vbo);
    glBufferData(GL_ARRAY_BUFFER, 16, NULL, GL_STREAM_DRAW);
    /* RDLF vertex (40 B): f32 pos[4] @0, f32 st[2] @16, f32 world[3] @24 (car reflections), u8 rgba[4] @36 */
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, HLE_VERTEX_STRIDE, (const void *)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, HLE_VERTEX_STRIDE, (const void *)16);
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, HLE_VERTEX_STRIDE, (const void *)36);   /* rgba / 255 */
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, HLE_VERTEX_STRIDE, (const void *)24);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    glGenBuffers(1, &r->ubo);
    r->ubo_align = 256;
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &r->ubo_align);
    if (r->ubo_align <= 0) r->ubo_align = 256;
    r->ubo_stride = (sizeof(HleDrawU) + (size_t)r->ubo_align - 1) / (size_t)r->ubo_align * (size_t)r->ubo_align;

    static const unsigned char white[4] = { 255, 255, 255, 255 };
    r->dummy = gl_texture_rgba(1, 1, white);
    glBindTexture(GL_TEXTURE_2D, 0);

    hle_tex_init(&r->textures, resources, texture_pack);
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
    hle_sky_free(r);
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
 * High quality: anisotropic (up to 16x) on mipmapped 3D surfaces; min_level > 0 keeps the sample at or below mip min_level
 * (the N64 mip key of that level sampling a shared replacement chain). */
static GLuint sampler(HleRenderer *r, int modeS, int modeT, int linear, int mip, int anisotropic, int min_level)
{
    int s = modeS == 2 ? 2 : (modeS == 1 ? 1 : 0), t = modeT == 2 ? 2 : (modeT == 1 ? 1 : 0);
    linear = linear != 0; mip = mip != 0;
    anisotropic = anisotropic && mip && r->maxAnisotropy > 1.0f;
    if (!mip || min_level < 0) min_level = 0;
    if (min_level > 15) min_level = 15;
    int key = s | t << 2 | linear << 4 | mip << 5 | anisotropic << 6 | min_level << 7;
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
    if (min_level) glSamplerParameterf(sm, GL_TEXTURE_MIN_LOD, (float)min_level);
    *slot = sm;
    return sm;
}

/* the N64 mip level of a w x h tile in a chain whose level 0 is base_w x base_h (0..15) */
static int mip_level(int base_w, int base_h, int w, int h)
{
    float rw = (float)base_w / (float)(w > 0 ? w : 1), rh = (float)base_h / (float)(h > 0 ? h : 1);
    int k = (int)lroundf(log2f(rw > rh ? rw : rh));
    return k < 0 ? 0 : (k > 15 ? 15 : k);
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

void hle_bind_tiles(HleRenderer *r, const HleFrame *f, const HleDraw *d, HleDrawState *s, HlePrepared *p)
{
    int cyc = (int)((d->omH >> 20) & 3);
    int lodOn = cyc == 1 && (d->omH & 0x10000) != 0 && d->kind == 0;
    int hq = r->config.highQuality;
    int tile0File = 0, tile0W = 0, tile0H = 0;   /* high quality: tile 0's shared replacement file and N64 size */
    for (int k = 0; k < 8; k++) {
        if (k >= d->ntiles) {
            p->tex[k] = r->dummy;
            p->samp[k] = sampler(r, 2, 2, 0, 0, 0, 0);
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
        int mip = 0, minLevel = 0;
        const HleTexEntry *e = d->tex[k] >= 0 ? hle_tex_get(&r->textures, d->tex[k], f) : NULL;
        if (e) {
            tex = e->tex;
            /* high quality: the game's own textures (the resources folder's same-size PNGs too) are mipmapped for 3D surfaces
             * only (2D stays the game's texels), and not in TEXLOD draws, whose tiles are the game's own mip levels already
             * blended by the LOD fraction (a chain inside each level let the road's alpha test through as dark specks). A larger
             * replacement samples its own shared chain from the tile's level (min_level below). */
            mip = e->mipmapped && (!hq || e->upscaled || (d->kind == 0 && !lodOn));
            r->stats.texturesBound++;
            if (e->substituted) r->stats.texturesSubstituted++;
            /* sample in the ORIGINAL texel space even when substituted */
            const HleTexInfo *info = &f->tex[d->tex[k]];
            tsize[0] = (float)info->w; tsize[1] = (float)info->h; tsize[2] = s->linear ? 1.0f : 0.0f; tsize[3] = 1;
            modeS = info->modeS; modeT = info->modeT;
            /* TEXLOD with N64 mip keys sharing one replacement: tile k is N64 level log2(tile 0 size / tile k size) */
            if (lodOn && e->upscaled && e->sharedFile) {
                if (k == 0) { tile0File = e->sharedFile; tile0W = info->w; tile0H = info->h; }
                else if (tile0File == e->sharedFile) minLevel = mip_level(tile0W, tile0H, info->w, info->h);
            }
        }
        memcpy(s->u.tile[k], tile, sizeof tile);
        memcpy(s->u.tsize[k], tsize, sizeof tsize);
        p->tex[k] = tex;
        p->samp[k] = sampler(r, modeS, modeT, s->linear || mip, mip, hq && mip && d->kind == 0, minLevel);
    }
    s->u.lod[0] = lodOn ? 1 : 0;
    s->u.lod[1] = d->ntiles - 1 > 0 ? d->ntiles - 1 : 0;
    s->u.lod[3] = 0;   /* lod[2]: alpha to coverage (draw_state) */
}

void hle_renderer_encode(HleRenderer *r, HleFrame *f, int width, int height, const uint8_t *verts)
{
    if (!f || width <= 0 || height <= 0 || f->fbW <= 0 || f->fbH <= 0) return;
    hle_tex_begin_frame(&r->textures);
    const uint8_t *vdata = verts ? verts : f->verts;
    size_t vbytes = (size_t)f->nverts * HLE_VERTEX_STRIDE;

    float fbW = (float)f->fbW, fbH = (float)f->fbH;
    float sx = (float)width / fbW, sy = (float)height / fbH;
    float squeeze = (4.0f / 3.0f) / r->config.aspect;

    /* high quality: the sky's panels on their surface of revolution, after the frame's vertices (a sky draw: one prepared
     * draw per panel, each from its padded texture) */
    int roundSky = r->config.highQuality && r->config.roundSky && hle_sky_build(&r->sky, &r->skyAxis, f, vdata);
    int nprep = f->ndraws + (roundSky ? r->sky.nspans : 0);
    /* prepare pass: states, textures, scissor, uniforms (staged for one UBO upload) */
    if (r->prep_cap < nprep) {
        HlePrepared *np = realloc(r->prep, sizeof *np * (size_t)nprep);
        if (!np) { hle_tex_end_frame(&r->textures); return; }
        r->prep = np; r->prep_cap = nprep;
    }
    size_t need = (size_t)(nprep ? nprep : 1) * r->ubo_stride;
    if (r->ustage_cap < need) {
        uint8_t *ns = realloc(r->ustage, need);
        if (!ns) { hle_tex_end_frame(&r->textures); return; }
        r->ustage = ns; r->ustage_cap = need;
    }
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
    /* car paint reflections: the environment (unit 8) and this frame's camera / SHEEN shells */
    const HleEnvScene *scene = hle_env_reflecting(r) && hle_env_ready(r) ? hle_env_scene(r, f, f->verts) : NULL;
    int np = 0, skyPanelMade = 0;
    uint32_t zimg = 0;
    uint32_t lastCimg = f->ndraws ? f->draws[f->ndraws - 1].cimgAddr : 0;
    for (int i = 0; i < f->ndraws; i++) {
        const HleDraw *d = &f->draws[i];
        if (d->n == 0) { r->stats.drawsSkipped++; continue; }
        /* (config.hiddenObjects: empty in the app, not ported) */
        if (d->kind == 2 && i + 1 < f->ndraws && zimg == 0 && d->cimgAddr != lastCimg) zimg = d->cimgAddr;
        if (d->kind == 2 && d->cimgAddr == zimg && zimg != 0) { r->stats.drawsSkipped++; continue; }   /* z clear */
        /* (object calls with a GLB substitute: RHLEModels not ported) */
        /* GL port: a draw reading past the vertex section would read outside
         * the VBO (Metal: past the buffer); skipped. */
        if ((uint64_t)d->first + d->n > (uint64_t)f->nverts) { r->stats.drawsSkipped++; continue; }
        HleDrawState s;
        hle_draw_state(r, d, sx, &s);
        if (((d->omH >> 17) & 3) != 0 && ((d->omH >> 20) & 3) == 1 && (d->omH & 0x10000) != 0) r->stats.unmodelled++;
        HlePrepared *p = &r->prep[np];
        hle_bind_tiles(r, f, d, &s, p);
        int hq = r->config.highQuality;
        const HleWidePlacement *wp = placements ? &placements[i] : NULL;
        s.u.xf[0] = wp && wp->hasScale ? wp->scale : squeeze;
        s.u.xf[1] = wp ? wp->offset : 0;
        if (hq && r->config.pixelFog && d->pixelFog) { s.u.fogp[0] = 1; s.u.fogp[1] = d->fogMul; s.u.fogp[2] = d->fogOfs; }
        if (scene && d->call >= 0 && d->call < f->ncalls && scene->sheenCall[d->call]) {   /* an N64 car's SHEEN shell: the real environment */
            const HleCamera *c = &scene->camera;
            s.u.refl[0] = 2; s.u.refl[1] = 0.6f; s.u.refl[2] = 0.04f; s.u.refl[3] = 1.5f;
            memcpy(s.u.eye, c->eye, sizeof c->eye); s.u.eye[3] = (float)(r->env.levels - 1);
            memcpy(s.u.camRight, c->right, sizeof c->right); memcpy(s.u.camUp, c->up, sizeof c->up);
            memcpy(s.u.camFwd, c->forward, sizeof c->forward); s.u.camFwd[3] = 0;
            float ts = 512 * d->texScale[0], tt = 512 * d->texScale[1];
            s.u.camRight[3] = 1 / (ts > 1e-6f ? ts : 1e-6f); s.u.camUp[3] = 1 / (tt > 1e-6f ? tt : 1e-6f);
        }
        if (!scissor_rect(d, width, height, sx, sy, squeeze, wp, p)) { r->stats.drawsSkipped++; continue; }
        p->first = d->first; p->n = d->n;
        p->blend = s.blend; p->zcmp = s.zcmp; p->zupd = s.zupd; p->alphaToCoverage = s.alphaToCoverage;
        r->stats.drawsSubmitted++;
        if (roundSky && r->sky.spanCount[i] >= 0) {   /* the round sky: the draw's panels */
            HlePrepared base = *p;
            for (int k = 0; k < r->sky.spanCount[i]; k++) {
                const HleSkySpan *span = &r->sky.spans[r->sky.spanFirst[i] + k];
                HlePrepared *q = &r->prep[np];
                HleDrawU u = s.u;
                *q = base;
                q->first = (uint32_t)(f->nverts + span->first); q->n = (uint32_t)span->count;
                if (r->config.skySeams && span->panel >= 0) {   /* a clamped panel from its padded texture (at most one made per encode) */
                    int made = 0;
                    GLuint padded = hle_sky_panel_texture(r, f, span->panel, !skyPanelMade, &made);
                    skyPanelMade |= made;
                    if (padded) {
                        q->tex[0] = padded;
                        q->samp[0] = sampler(r, 2, 2, 1, 1, 1, 0);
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
        r->stats.triangles += (int)(p->n / 3);
        r->stats.uberDraws++;   /* every draw uses the uber combiner in this port */
    }

    /* GL state for the pass */
    GLboolean cull = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_CULL_FACE);              /* face culling was done by the interpreter (ucode semantics) */
    glEnable(GL_DEPTH_CLAMP);             /* Metal setDepthClipMode(.clamp): F3DEX2.NoN, the RDP clamps z */
    glEnable(GL_DEPTH_TEST);              /* always on: GL skips depth writes when the test is off */
    glEnable(GL_SCISSOR_TEST);
    glUseProgram(r->prog);
    if (scene) { glActiveTexture(GL_TEXTURE0 + HLE_ENV_TEXTURE_UNIT); glBindTexture(GL_TEXTURE_CUBE_MAP, r->env.cube); }
    glBindVertexArray(r->vao);
    glBindBuffer(GL_ARRAY_BUFFER, r->vbo);
    size_t skyBytes = roundSky ? r->sky.nbytes : 0;   /* the round sky's vertices after the frame's */
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(vbytes + skyBytes > 16 ? vbytes + skyBytes : 16), NULL, GL_STREAM_DRAW);   /* orphan */
    if (vbytes) glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)vbytes, vdata);
    if (skyBytes) glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)vbytes, (GLsizeiptr)skyBytes, r->sky.bytes);
    glBindBuffer(GL_UNIFORM_BUFFER, r->ubo);
    glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)need, NULL, GL_STREAM_DRAW);
    if (np) glBufferSubData(GL_UNIFORM_BUFFER, 0, (GLsizeiptr)((size_t)np * r->ubo_stride), r->ustage);

    int curBlend = -1, curZc = -1, curZu = -1, curA2c = 0;
    GLuint curTex[8] = { 0 }, curSamp[8] = { 0 };
    int texValid = 0;
    for (int j = 0; j < np; j++) {
        const HlePrepared *p = &r->prep[j];
        if (p->blend != curBlend) { hle_set_blend(p->blend); curBlend = p->blend; }
        if (p->zcmp != curZc) { glDepthFunc(p->zcmp ? GL_LEQUAL : GL_ALWAYS); curZc = p->zcmp; }
        if (p->zupd != curZu) { glDepthMask(p->zupd ? GL_TRUE : GL_FALSE); curZu = p->zupd; }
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
        glDrawArrays(GL_TRIANGLES, (GLint)p->first, (GLsizei)p->n);
    }

    /* restore: depth test / blend / scissor / depth clamp off, depth writes on
     * (so the caller's next glClear clears depth), defaults for func / blend,
     * no samplers (others rely on texture parameters), program / VAO 0 */
    if (scene) { glActiveTexture(GL_TEXTURE0 + HLE_ENV_TEXTURE_UNIT); glBindTexture(GL_TEXTURE_CUBE_MAP, 0); }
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
