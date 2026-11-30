/* Rush2049-Win/src/hle_internal.h — private types of the HLE display path
 * (hle.c, hle_frame.c, hle_tex.c, hle_render.c, hle_shaders.c). Port of the
 * Mac app's Sources/RenderHLE (RHLEFrame, RHLETextureCache, RHLERenderer,
 * RHLEShaders). Presentation only; no game logic. */
#ifndef RUSH_HLE_INTERNAL_H
#define RUSH_HLE_INTERNAL_H

#include <stdint.h>
#include <stddef.h>
#include "gl.h"

/* ---- RDLF v1 packed frame (RHLEDrawList.swift; layout game/render/rdl_pack.c) ---- */

typedef struct {
    int fmt, siz, pal, cms, cmt, masks, maskt, shifts, shiftt;
    int line, tmem, uls, ult, lrs, lrt;
} HleTile;

typedef struct {
    int kind;               /* 0 tris, 1 texrect, 2 fillrect */
    uint32_t first, n;      /* first vertex, vertex count (3 per triangle) */
    int ntiles;             /* clamped to 8 */
    int texOn, texTile, texLevel;
    uint32_t dlAddr, geomBits, omH, omL, combW0, combW1;
    uint8_t prim[4], env[4], fogc[4], blendc[4];
    uint32_t fillColor;
    int primLod, primZ;
    int32_t scissor[4];     /* ulx uly lrx lry, 10.2 */
    uint32_t cimgAddr, zimgAddr;
    int cimgW;
    float texScale[2];
    uint32_t object;
    int objectIndex, lod, call;
    int tex[8];             /* frame texture index per sampled tile, -1 none */
    HleTile tiles[8];
} HleDraw;

typedef struct {
    uint64_t key;           /* references/display-lists-and-textures.md texture key */
    int w, h, fmt, siz;
    int modeS, modeT;       /* 0 wrap, 1 mirror, 2 clamp */
    int tlut, ok;
    uint32_t src, tlutSrc, riceCRC, uses;
    uint32_t pixelOffset, pixelBytes;
} HleTexInfo;

typedef struct HleFrame {
    int refs;               /* main thread only (frame, prevB, curB) */
    uint8_t *blob;          /* gcb_hle_build_ex blob (gcb_hle_free) */
    size_t len;
    int fbW, fbH;
    uint32_t dlStart;
    int errors;
    int nverts, ndraws, ntex, nobjs, ncalls;
    const uint8_t *verts;   /* nverts x 40 B inside blob */
    HleDraw *draws;
    HleTexInfo *tex;
    uint32_t pixelBase;
    /* objects / calls are not parsed: they only feed the GLB model
     * substitution (RHLEModels.swift), which is not ported. */
} HleFrame;

enum { HLE_VERTEX_STRIDE = 40 };

/* Parse a blob (takes ownership of `blob` on success AND failure). NULL on error. */
HleFrame *hle_frame_parse(uint8_t *blob, size_t len);
void hle_frame_retain(HleFrame *f);
void hle_frame_release(HleFrame *f);
/* decoded RGBA8 of texture i, or NULL (RHLEFrame.decodedPixels) */
const uint8_t *hle_frame_pixels(const HleFrame *f, int i, uint32_t *bytes);

/* ---- texture cache (RHLETextureCache.swift) ---- */

/* Glyph cells of a replacement font page (textures/glyph_boxes.json; RHLEGlyphCells.swift, hle_glyph.c). */
typedef struct {
    uint16_t x0, y0, x1, y1;                 /* the glyph box in the N64 page (texels, inclusive) */
    float u0, v0, u1, v1;                    /* its cell in the replacement, N64 texel units (end exclusive) */
    float left, top, right, bottom;          /* how far the cell runs past the box (N64 texels) */
} HleGlyphCell;

typedef struct {
    uint64_t key;                            /* the page's texture key */
    float scale;                             /* replacement texels per N64 texel */
    HleGlyphCell *cells;                     /* sorted by box (hle_glyph_cell) */
    int ncells;
} HleGlyphPage;

typedef struct {
    uint64_t key;
    GLuint tex;
    int substituted, mipmapped;
    int w, h;                                /* the uploaded image's size */
    uint64_t lastFrame;
} HleTexEntry;

typedef struct {
    int hits, misses, substituted, evicted, resident;
    long long substitutedBytes;   /* replacement images uploaded: level-0 RGBA bytes */
    double substituteMs;          /* time reading + uploading them */
} HleTexStats;

typedef struct { uint64_t key; char *file; } HleTexAlias;

/* One folder searched for replacements: <root>/textures/<KEY>.png and <root>/textures/aliases.json. */
typedef struct {
    char *root;             /* the folder, or NULL when unused */
    uint64_t *available;    /* sorted keys with a textures/<KEY>.png */
    int navailable;
    HleTexAlias *aliases;   /* sorted by key */
    int naliases;
    HleGlyphPage *glyph_pages;   /* textures/glyph_boxes.json, sorted by key */
    int nglyph_pages;
} HleTexFolder;

typedef struct {
    HleTexFolder pack;      /* the texture pack (searched first), root NULL when none */
    HleTexFolder resources; /* the resources folder */
    HleTexEntry *entries;
    int nentries, capentries;
    int *table;             /* open addressing: entry index + 1, 0 empty */
    int tablecap;           /* power of two */
    int maxResident;
    uint64_t maxIdleFrames;
    uint64_t frame;
    HleTexStats stats;
} HleTexCache;

/* texture_pack: an optional folder with the same textures/ layout, searched before resources (NULL = none). */
void hle_tex_init(HleTexCache *c, const char *resources, const char *texture_pack);
void hle_tex_free(HleTexCache *c);
void hle_tex_begin_frame(HleTexCache *c);
void hle_tex_end_frame(HleTexCache *c);
/* GL texture for frame texture i (NULL entry when none). Pointer valid until
 * the next hle_tex_* call. */
const HleTexEntry *hle_tex_get(HleTexCache *c, int i, const HleFrame *f);
/* The glyph cells of `key`'s replacement, from the folder its image comes from (NULL: none, or no replacement). */
const HleGlyphPage *hle_tex_glyph_page(const HleTexCache *c, uint64_t key);

/* ---- glyph cells (hle_glyph.c; RHLEGlyphCells.swift) ---- */

/* Parse a textures/glyph_boxes.json text into pages sorted by key; returns the count (0 on any problem). */
int hle_glyph_pages_parse(const char *text, HleGlyphPage **pages);
void hle_glyph_pages_free(HleGlyphPage *pages, int n);
const HleGlyphPage *hle_glyph_page_find(const HleGlyphPage *pages, int n, uint64_t key);
const HleGlyphCell *hle_glyph_cell(const HleGlyphPage *page, int x0, int y0, int x1, int y1);
/* Every texture rectangle of f that samples exactly a glyph box of a page with glyph cells, drawn from its cell: the
 * fitted vertices in *out (grown buffer, *cap bytes), or NULL when no rectangle is (then nothing was written). */
const uint8_t *hle_glyph_fit(const HleFrame *f, const uint8_t *verts, const HleTexCache *c, uint8_t **out, size_t *cap);

/* ---- renderer (RHLERenderer.swift) ---- */

typedef struct {
    int drawsSubmitted, drawsSkipped, triangles;
    int generatedDraws, uberDraws, unmodelled;
    int objectsHidden, callsSubstituted;
    int texturesBound, texturesSubstituted;
    int pipelines;
} HleRenderStats;

/* std140 uniform block "DrawU" (RHLEDrawU + ext). 496 bytes. */
typedef struct {
    int32_t c0[4], c1[4], a0[4], a1[4];
    float prim[4], env[4], fogc[4], blendc[4], fill[4];
    float tile[8][4];
    float tsize[8][4];
    int32_t mode[4], bl0[4], bl1[4], lod[4];
    float misc[4];
    int32_t ext[4];         /* GL port only: x = decal (depth bias in the shader) */
} HleDrawU;

typedef struct {
    float aspect;           /* output width/height; 4/3 = original */
} HleConfig;

typedef struct {
    uint32_t first, n;
    int blend, zcmp, zupd;
    int sx, sy, sw, sh;     /* GL scissor (bottom-left origin) */
    GLuint tex[8], samp[8];
} HlePrepared;

typedef struct HleRenderer {
    GLuint prog;
    GLint loc_xform;
    GLuint vao, vbo, ubo;
    GLuint dummy;
    GLuint samplers[3][3][2][2];   /* modeS, modeT, linear, mip (0 = not made yet) */
    GLint ubo_align;
    size_t ubo_stride;
    uint8_t *ustage;        /* per-frame uniform staging (ndraws x ubo_stride) */
    uint8_t *glyph_verts;   /* the frame's vertices with glyphs drawn from their cells (hle_glyph_fit) */
    size_t glyph_verts_cap;
    size_t ustage_cap;
    HlePrepared *prep;
    int prep_cap;
    HleRenderStats stats;
    HleConfig config;
    HleTexCache textures;
} HleRenderer;

int  hle_renderer_init(HleRenderer *r, const char *resources, const char *texture_pack);
void hle_renderer_free(HleRenderer *r);
/* Draw into the bound framebuffer (width x height px; caller cleared colour +
 * depth, viewport = full target). verts: replacement vertex data of the
 * frame's size (draw-time interpolation) or NULL. */
void hle_renderer_encode(HleRenderer *r, HleFrame *f, int width, int height, const uint8_t *verts);
/* Offscreen width x height RGBA8 (top row first, malloc'd), NULL on error. */
uint8_t *hle_renderer_render(HleRenderer *r, HleFrame *f, int width, int height);

/* ---- shaders (RHLEShaders.swift) ---- */
GLuint hle_shaders_program(void);

#endif
