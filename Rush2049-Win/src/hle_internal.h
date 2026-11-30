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

/* An identified object (RHLEObject): the OBJS name, from the live object map (RdlObjMapEntry.name) or the draw driver's tables. */
typedef struct {
    char name[17];
    uint32_t entry;
    int draws;
    int source;             /* RDL_OBJSRC_*: 1 OBHD scan, 2 draw-driver tables, 3 emission time */
} HleObject;

/* One G_DL into an identified object stream with the RSP state the game set up for it (RHLEObjCall): what a GLB substitute and
 * a smoothed body are drawn with. Matrices as the blob stores them: N64 row-major (row vectors), which read as a GL column-major
 * matrix M with M * v == the N64's v * N (the simd matrices of the Swift renderer). */
typedef struct {
    int objectIndex, lod;
    uint32_t stream;
    int firstDraw, drawCount;
    float mv[16], proj[16];
    int16_t vpScale[4], vpTrans[4];
    float fogMul, fogOfs;
    uint32_t geom;
    int nlights;
    float lightCol[3][3];   /* nlights lights, then ambient (0..255) */
    float lightDir[3][3];
    uint16_t paintColor[3]; /* TLUT entries 32, 64, 96 at the call (RGBA5551): a car body's primary, second and third paint */
} HleCall;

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
    HleObject *objects;     /* nobjs */
    HleCall *calls;         /* ncalls */
} HleFrame;

enum { HLE_VERTEX_STRIDE = 40 };

/* Parse a blob (takes ownership of `blob` on success AND failure). NULL on error. */
HleFrame *hle_frame_parse(uint8_t *blob, size_t len);
void hle_frame_retain(HleFrame *f);
void hle_frame_release(HleFrame *f);
/* decoded RGBA8 of texture i, or NULL (RHLEFrame.decodedPixels) */
const uint8_t *hle_frame_pixels(const HleFrame *f, int i, uint32_t *bytes);

/* ---- CPU mip chains for the high-quality setting (hle_mip.c, RHLEMipChain.swift) ---- */

#define HLE_MIP_MAX_LEVELS 16
typedef struct {
    unsigned char *data;               /* every level's RGBA, level 0 first */
    size_t offset[HLE_MIP_MAX_LEVELS];
    int w[HLE_MIP_MAX_LEVELS], h[HLE_MIP_MAX_LEVELS];
    int levels;
} HleMipChain;
/* Level 0 (a copy of rgba) down to 1x1: alpha-weighted box, cut-out alpha-test coverage kept. 0 = ok. */
int hle_mip_chain(const unsigned char *rgba, int w, int h, HleMipChain *out);
void hle_mip_chain_free(HleMipChain *c);

/* ---- texture cache (RHLETextureCache.swift) ---- */

typedef struct {
    uint64_t key;
    GLuint tex;
    int substituted, mipmapped;
    uint64_t lastFrame;
    int sharedFile;         /* high quality: index + 1 of the replacement file whose texture this key shares (0 = own image) */
    int upscaled;           /* the replacement is larger than the N64 texture (a high-resolution pack), not the game's own
                               texels at their own size (the resources folder holds every extracted texture as a same-size PNG) */
} HleTexEntry;

/* High quality: one GL texture (with its mip chain) per replacement file, shared by every key that resolves to it. */
typedef struct {
    char *path;             /* NULL = free slot */
    GLuint tex;
    int w, h;
} HleFileTex;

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
    int highQuality;        /* CPU mip chains for every texture, replacements shared per file (hle_tex_set_high_quality) */
    HleFileTex *files;
    int nfiles, capfiles;
} HleTexCache;

/* texture_pack: an optional folder with the same textures/ layout, searched before resources (NULL = none). */
void hle_tex_init(HleTexCache *c, const char *resources, const char *texture_pack);
void hle_tex_free(HleTexCache *c);
void hle_tex_begin_frame(HleTexCache *c);
void hle_tex_end_frame(HleTexCache *c);
/* GL texture for frame texture i (NULL entry when none). Pointer valid until
 * the next hle_tex_* call. */
const HleTexEntry *hle_tex_get(HleTexCache *c, int i, const HleFrame *f);
/* High quality on / off: every texture with a CPU mip chain; replacement files shared by the keys that resolve to them.
 * Changing it drops the cache. */
void hle_tex_set_high_quality(HleTexCache *c, int on);

/* ---- GLB model substitutes (hle_models.c, RHLEModels.swift; the reader: hle_glb.c) ---- */

typedef struct {
    GLuint vao, vbo, ibo;   /* 48-byte vertices (HleGlbVertex); ibo 0: drawn unindexed */
    int vertexCount, indexCount;
    GLuint texture;         /* 0 = none (white) */
    int texW, texH;
    int wrapS, wrapT;       /* 0 repeat, 1 mirror, 2 clamp */
    int linear;
    float factor[4];
    int drawIndex;          /* the k-th draw of the call supplies the render state */
    int hasColor, hasNormal;
    int n64Tile;            /* game-textured: drawn as the call's draw on that tile, TEXCOORD_0 in N64 texels; -1 = own texture */
} HleModelPrimitive;

typedef struct {
    HleModelPrimitive *primitives;
    int nprimitives;
    GLuint *textures;       /* owned: one per texture slot of the GLB */
    int ntextures;
    int highQualityOnly;    /* asset extras.rhle_high_quality_only: substituted only with high quality on */
} HleModel;

typedef struct HleModelSlot HleModelSlot;
typedef struct HleModelBuild HleModelBuild;

/* models/<OBJ>[_LOD<n>][@paint...].glb of the resources folder and the pack (the pack's file wins), built on demand. A model not
 * built yet is NULL for the frames until it is: the game's own geometry is drawn meanwhile, and each frame does a bounded part of
 * the builds (hle_models_pump), so no frame waits for a GLB read or a repaint. */
typedef struct {
    char **names;           /* file names without ".glb" */
    char **paths;
    int nfiles;
    int packCount;          /* models the pack holds */
    HleModelSlot *slots;    /* every model asked for: built, failed or waiting */
    int nslots, capslots;
    int *queue;             /* slots waiting to be built, oldest first */
    int nqueue, capqueue;
    HleModelBuild *build;   /* the build in progress, or NULL */
    int buildsInBackground; /* 1 (the app): built over the coming frames; 0 (tools): built in the call */
    double buildMs;         /* time spent building, all builds */
    int builds, failures;
} HleModelLibrary;

void hle_models_init(HleModelLibrary *lib, const char *resources, const char *pack);
void hle_models_free(HleModelLibrary *lib);
/* The substitute for (object name, LOD, paint), or NULL (none, or not built yet). `paint` the N64 paint colour index of a car
 * body's primary colour (-1 none), `second` / `third` its trim colours' indices (-1 none), `colors` the call's three paint colours
 * (RGBA5551, TLUT entries 32, 64, 96), or NULL. Files, first that exists: <OBJ>[_LOD<n>]@paint<k>-<second>-<third>.glb,
 * <OBJ>[_LOD<n>]@paint<k>.glb, with colors <OBJ>[_LOD<n>]@paint.glb (built for those colours), <OBJ>_LOD<n>.glb, <OBJ>.glb. */
const HleModel *hle_models_get(HleModelLibrary *lib, const char *name, int lod, int paint, int second, int third, const uint16_t *colors);
/* Build steps for about `budgetMs` (at least one step when a build waits). Main thread (GL). */
void hle_models_pump(HleModelLibrary *lib, double budgetMs);

/* ---- rounded N64 car bodies (hle_smooth.c, RHLEBodySmoothing.swift) ---- */

typedef struct HleSmoothBody HleSmoothBody;
typedef struct {
    HleSmoothBody *bodies;
    int nbodies;
    char **allowed;         /* car prefixes drawn smoothed ("CAR4") */
    int nallowed;
    int level;              /* segments per triangle edge */
    float (*weights)[3];    /* barycentric weights of the pattern's vertices */
    int verticesPerTriangle;
    uint32_t *pattern;      /* the pattern's triangles (indices into its vertices) */
    int indicesPerTriangle;
} HleBodySmoothing;

/* Data: <resources>/models/body_smoothing.json, then the pack's (its file wins). RUSH_SMOOTH_CARS=all|none|CAR<n>,... (desktop)
 * overrides the json's allowlist. */
void hle_smooth_init(HleBodySmoothing *s, const char *resources, const char *pack, int level);
void hle_smooth_free(HleBodySmoothing *s);
int  hle_smooth_empty(const HleBodySmoothing *s);
/* The body (index) of an object call drawn smoothed, or -1: CAR<n>FRAME1 or CAR<n>SHEEN at level 0, allowed, with data. */
int  hle_smooth_body(const HleBodySmoothing *s, const char *object, int lod);
/* Append the sub-triangle vertices (RDLF layout, 40 bytes) of `count` triangles from vertex `first` of `verts`, drawn by a call
 * with model->world `mv` and model->framebuffer-clip `mvpf` (column-major), to out (grown as needed). Returns the triangles
 * written, or -1 out of memory. */
int  hle_smooth_tessellate(const HleBodySmoothing *s, int body, const uint8_t *verts, int first, int count, const float mv[16],
                           const float mvpf[16], uint8_t **out, size_t *outLen, size_t *outCap);

/* ---- renderer (RHLERenderer.swift) ---- */

typedef struct {
    int drawsSubmitted, drawsSkipped, triangles;
    int generatedDraws, uberDraws, unmodelled;
    int objectsHidden, callsSubstituted, trianglesSmoothed;
    double smoothMs;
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
    int highQuality;        /* RHLEConfig.highQuality: mip chains, trilinear + anisotropic filtering, per-level replacement
                               keys, alpha-to-coverage cut-outs when the target is multisampled; 0 = today's output exactly */
    int substituteModels;   /* draw models/<OBJ>_LOD<n>.glb / <OBJ>.glb instead of the game's geometry (1) */
    int modelLodBias;       /* a call the game drew at level n takes the substitute of level max(0, n - bias) when there is one (0) */
    int smoothBodies;       /* high quality only: round the allowlisted N64 car bodies the game draws with its own model (1) */
} HleConfig;

/* the vertex program of a GLB substitute's draws: its uniforms (RHLEGlbU) */
typedef struct {
    float mvpf[16];         /* object -> framebuffer clip (column-major) */
    float mv[16];           /* object -> world (normals: upper 3x3) */
    float factor[4];        /* baseColorFactor */
    float lightCol[3][4];   /* lights then ambient (0..255) */
    float lightDir[3][4];
    int flags[4];           /* x: use COLOR_0, y: lit, z: fog, w: nlights */
    float fog[4];           /* mul, ofs, squeeze (widescreen), - */
} HleGlbU;

enum { HLE_SOURCE_FRAME = 0, HLE_SOURCE_SMOOTH = 1, HLE_SOURCE_MODEL = 2 };

typedef struct {
    uint32_t first, n;      /* FRAME: vertices of the frame; SMOOTH: first vertex in the smoothing buffer, triangles */
    int source;             /* HLE_SOURCE_* */
    const HleModelPrimitive *primitive;   /* MODEL */
    int glb;                /* MODEL: index in the frame's HleGlbU list */
    int blend, zcmp, zupd;
    int sx, sy, sw, sh;     /* GL scissor (bottom-left origin) */
    GLuint tex[8], samp[8];
    int alphaToCoverage;
} HlePrepared;

/* sampler key bits: modeS (2) | modeT (2) | linear | mip | anisotropic */
#define HLE_SAMPLER_KEYS 128

typedef struct HleRenderer {
    GLuint prog;
    GLint loc_xform;
    /* GLB substitutes: their vertex program (the same combiner) and its uniform locations */
    GLuint glbProg;
    GLint loc_glb_mvpf, loc_glb_mv, loc_glb_factor, loc_glb_lightCol, loc_glb_lightDir, loc_glb_flags, loc_glb_fog;
    HleModelLibrary models;
    HleBodySmoothing smoothing;
    int (*paintIndex)(uint16_t color);   /* the N64 paint colour index of an RGBA5551 colour (-1 none): gcb_paint_index */
    /* this frame's substitutes and smoothed draws */
    const HleModel **callModel;          /* per call: its substitute, or NULL */
    int callModelCap;
    HleGlbU *glbU;
    int nglbU, glbUCap;
    uint8_t *smoothVerts;                /* the frame's tessellated vertices (RDLF layout) */
    size_t smoothLen, smoothCap;
    int *drawSmooth;                     /* per draw: index in smoothFirst / smoothTris + 1, 0 = not smoothed */
    int drawSmoothCap;
    uint32_t *smoothFirst, *smoothTris;
    int nsmooth, smoothDrawCap;
    GLuint smoothVao, smoothVbo, smoothIbo;
    int smoothIboTriangles;
    GLuint vao, vbo, ubo;
    GLuint dummy;
    GLuint samplers[HLE_SAMPLER_KEYS];   /* by sampler key (0 = not made yet) */
    float maxAnisotropy;    /* EXT_texture_filter_anisotropic: min(16, the driver's); 0 = not available */
    int samples;            /* samples per pixel of the target being drawn (alpha-to-coverage needs > 1) */
    /* high quality: the 4x multisampled target and its single-sample resolve (hle_target_begin / _end) */
    GLuint msaaFbo, msaaColor, msaaDepth, resolveFbo, resolveTex;
    int targetW, targetH, targetSamples;
    GLint ubo_align;
    size_t ubo_stride;
    uint8_t *ustage;        /* per-frame uniform staging (ndraws x ubo_stride) */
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
/* High quality: bind (and clear) a 4x multisampled width x height target in place of the current framebuffer; 0 when not
 * used (high quality off, or no multisampling: draw straight into the framebuffer as before). */
int hle_target_begin(HleRenderer *r, int width, int height);
/* Resolve the multisampled target into the framebuffer that was bound at hle_target_begin. */
void hle_target_end(HleRenderer *r, int width, int height);

/* ---- shaders (RHLEShaders.swift) ---- */
GLuint hle_shaders_program(void);
/* the GLB substitutes' program: rhle_vs_glb with the same combiner (attributes 0 position, 1 TEXCOORD_0, 2 COLOR_0, 3 normal) */
GLuint hle_shaders_glb_program(void);

#endif
