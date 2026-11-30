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
    int pixelFog;           /* 1: fogMul / fogOfs reproduce the draw's vertex fog (high quality evaluates it per pixel; RHLEPixelFog) */
    float fogMul, fogOfs;
} HleDraw;

typedef struct {
    uint64_t key;           /* references/display-lists-and-textures.md texture key */
    int w, h, fmt, siz;
    int modeS, modeT;       /* 0 wrap, 1 mirror, 2 clamp */
    int tlut, ok;
    uint32_t src, tlutSrc, riceCRC, uses;
    uint32_t pixelOffset, pixelBytes;
} HleTexInfo;

/* an object of the frame (RHLEObject): the name (the car reflections find the cars by it) and the model record address
 * (the round sky keeps its axis per object) */
typedef struct { char name[17]; uint32_t entry; } HleObject;
/* an object call (RHLEObjCall): what the car reflections need of it. mv / proj are the N64 matrices, row-major (row vectors:
 * world = object * mv, clip = world * proj) */
typedef struct {
    int objectIndex;
    int firstDraw, drawCount;
    float mv[16], proj[16];
    int16_t vpScale[4], vpTrans[4];   /* the call's viewport (G_MOVEMEM, 10.2): the round sky projects its new vertices with it */
} HleCall;

typedef struct HleFrame {
    uint64_t serial;        /* parse order (caches keyed by frame) */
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
    /* objects and calls feed the car reflections (hle_reflect.c); the GLB model substitution (RHLEModels.swift) is not ported */
    HleObject *objects;
    HleCall *calls;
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
/* Frame texture i as an RGBA image resolved as hle_tex_get resolves it (malloc'd, *w x *h; NULL none): the sky's seams. */
unsigned char *hle_tex_image(HleTexCache *c, int i, const HleFrame *f, int *w, int *h);
/* GL texture for frame texture i (NULL entry when none). Pointer valid until
 * the next hle_tex_* call. */
const HleTexEntry *hle_tex_get(HleTexCache *c, int i, const HleFrame *f);
/* High quality on / off: every texture with a CPU mip chain; replacement files shared by the keys that resolve to them.
 * Changing it drops the cache. */
void hle_tex_set_high_quality(HleTexCache *c, int on);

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
    float xf[4];            /* GL port only: x' = x * xf.x + xf.y * w (the 4:3 squeeze, or the widescreen race layout's placement) */
    float fogp[4];          /* per-pixel fog (high quality, RHLEPixelFog): x > 0.5 on, y mul, z ofs */
    float refl[4];          /* car paint reflection (high quality, hle_reflect.c): x mode (0 off, 2 N64 SHEEN shell), y strength,
                               z Fresnel reflectance at normal incidence, w environment mip level (blur) */
    float eye[4];           /* the camera's position in the draw list's world space; w: the environment's top mip level */
    float camRight[4], camUp[4], camFwd[4];   /* the camera's axes; camRight.w / camUp.w: 1 / (512 * the shell's G_TEXTURE scale s / t) */
} HleDrawU;

typedef struct {
    float aspect;           /* output width/height; 4/3 = original */
    int highQuality;        /* RHLEConfig.highQuality: mip chains, trilinear + anisotropic filtering, per-level replacement
                               keys, alpha-to-coverage cut-outs when the target is multisampled; 0 = today's output exactly */
    int raceLayout;         /* RHLEConfig.raceLayout: the widescreen race layout (hle_widescreen.c), set by the host in a race */
    int pixelFog;           /* RHLEConfig.pixelFog: with high quality, fog per pixel (1, the default) or per vertex (0) */
    int reflections;        /* RHLEConfig.reflections: with high quality, car paint reflections (1, the default; RUSH_REFLECTIONS=0 off) */
    int roundSky;           /* RHLEConfig.roundSky: with high quality, the sky drawn round (hle_sky.c; 1, the default; RUSH_ROUND_SKY=0 off) */
    int skySeams;           /* RHLEConfig.skySeams: with the round sky, clamped panels from padded textures (1; RUSH_SKY_SEAMS=0 off) */
} HleConfig;

/* ---- the round sky (hle_sky.c, RHLESkyDome.swift, RHLESkySeams.swift) ---- */
typedef struct {            /* one of the game's sky triangles (RHLESkyTriangle) */
    float st[3][2], world[3][3];
    float axis[2];          /* its sky call's axis (x, z) */
    float angle[3];         /* the corners' angles about the axis, unwrapped about the first off the axis */
    int call, texture;      /* the sky call (one per view); the frame texture of its draw's tile 0 (-1 none) */
    int apex;               /* the corner on the axis (a lid's centre), -1 none */
} HleSkyTriangle;
typedef struct { int first, count, panel; } HleSkySpan;   /* vertices of one panel (-1: of no panel) in the dome's bytes */
typedef struct {
    uint8_t *bytes;         /* the rounded sky's vertices (RDLF records), appended after the frame's */
    size_t nbytes, capbytes;
    int *spanFirst, *spanCount;   /* per draw: its spans; spanCount -1 = not a sky draw */
    int capranges;
    HleSkySpan *spans;
    int nspans, capspans;
    HleSkyTriangle *tris;   /* the game's sky triangles, a panel's together */
    int ntris, captris;
    int *panelFirst, *panelCount;   /* panel k: triangles panelFirst[k] .. + panelCount[k] (one draw, texture, angle range) */
    int npanels, cappanels;
} HleSkyDome;
typedef struct {
    int valid;
    uint32_t object;        /* the sky object's model record */
    float centre[3];        /* the rings' centre in the model's space */
} HleSkyAxis;
struct HleRenderer;
/* the padded texture of a sky panel (RHLESkySeams), by plan key */
typedef struct { uint64_t key; GLuint tex; uint64_t lastFrame; } HleSkyPanelTexture;
enum { HLE_SKY_PADDING = 1 };   /* texels of padding on every side of a padded panel texture */
/* Round the sky draws of frame f (vertex data verts): 1 when the dome has any. */
int hle_sky_build(HleSkyDome *dome, HleSkyAxis *axis, const HleFrame *f, const uint8_t *verts);
/* The padded texture of panel `panel` (texture unit state not kept), made now when `mayMake` (else 0 until made); 0 = none. */
GLuint hle_sky_panel_texture(struct HleRenderer *r, const HleFrame *f, int panel, int mayMake, int *made);
void hle_sky_panels_end_frame(struct HleRenderer *r);
void hle_sky_free(struct HleRenderer *r);

/* ---- the widescreen race layout (hle_widescreen.c, RHLEWidescreen.swift) ---- */
typedef struct {
    int hasScale;           /* 1: x' = x * scale + offset (a stretched fill); 0: the 4:3 squeeze, then + offset (NDC) */
    float scale, offset;
    int hasScissor;         /* 1: the draw's scissor x range is sx0..sx1 target px (a widened view) */
    float sx0, sx1;
} HleWidePlacement;
typedef struct {
    HleWidePlacement *p;    /* per draw */
    int cap;
    float maxViewWidening;  /* the widest view relative to its 4:3 width (the interpreter's x clip must cover it) */
    uint64_t frame;         /* the frame (serial) / target size the placements are for (renderer cache) */
    int width, height, valid;
} HleWideLayout;
/* Lay out frame f (vertex data verts) on a width x height target; 1 = placements made, 0 = none (no 3D view, 4:3 target). */
int hle_wide_layout(HleWideLayout *L, const HleFrame *f, const uint8_t *verts, int width, int height, float squeeze);
void hle_wide_layout_free(HleWideLayout *L);

typedef struct {
    uint32_t first, n;
    int blend, zcmp, zupd;
    int sx, sy, sw, sh;     /* GL scissor (bottom-left origin) */
    GLuint tex[8], samp[8];
    int alphaToCoverage;
} HlePrepared;

/* ---- car paint reflections (hle_reflect.c, RHLEReflections.swift) ---- */
enum { HLE_ENV_FACE = 128, HLE_ENV_TEXTURE_UNIT = 8 };
typedef struct {
    float eye[3], right[3], up[3], forward[3];
} HleCamera;
/* what a frame's environment pass draws and from where */
typedef struct {
    int valid;
    HleCamera camera;
    float centre[3];
    int *draws;             /* the player's view's 3D draws, without the player's car / wheels and the HUD's 3D icons */
    int ndraws, capdraws;
    unsigned char *sheenCall;   /* per call: 1 = an N64 car's SHEEN shell */
    int capcalls;
    uint64_t frame;         /* the frame (serial) the scene is for */
} HleEnvScene;
typedef struct {
    GLuint cube;            /* HLE_ENV_FACE^2 RGBA8 cube map with mips; alpha = coverage */
    GLuint fbo, depthStencil;
    GLuint black;           /* 1 x 1 black cube: unit 8 whenever the environment is not sampled */
    GLuint coverageProg, coverageVao;
    int nextFace, facesRendered;
    int levels;             /* mip levels of the cube */
    int failed;             /* setup failed: no reflections */
    HleEnvScene scene;
} HleEnvMap;

/* sampler key bits: modeS (2) | modeT (2) | linear | mip | anisotropic | min mip level (4) */
#define HLE_SAMPLER_KEYS 1024

typedef struct HleRenderer {
    GLuint prog;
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
    HleWideLayout layout;   /* the last race layout (config.raceLayout) */
    float layoutViewWidening;   /* of the last frame encoded (1 = none): the host widens the interpreter's x clip to match */
    HleEnvMap env;          /* car paint reflections (high quality) */
    HleSkyDome sky;         /* the round sky of the frame being encoded (high quality) */
    HleSkyAxis skyAxis;     /* its axis, kept across frames */
    HleSkyPanelTexture *skyPanels;   /* its padded panel textures (RHLESkySeams) */
    int nskyPanels, capskyPanels;
    uint64_t skyFrame;      /* encodes so far (the padded textures' last use) */
    GLint envFaceVPLoc, envPassLoc;   /* uniforms of the program: the environment face's view-projection, 1 in the environment pass */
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

/* Car paint reflections. hle_env_scene: the scene of frame f (cached per frame), NULL without a player car.
 * hle_env_update: render `faces` faces of the environment cube around the player's car from frame f (the live path: one per
 * refresh; offscreen: six), then its mips; binds and restores its own framebuffer, viewport and GL state.
 * hle_env_ready: all six faces exist. hle_env_free: GL objects. */
const HleEnvScene *hle_env_scene(HleRenderer *r, const HleFrame *f, const uint8_t *verts);
void hle_env_update(HleRenderer *r, HleFrame *f, const uint8_t *verts, int faces);
int  hle_env_ready(const HleRenderer *r);
void hle_env_free(HleRenderer *r);
int  hle_env_reflecting(const HleRenderer *r);
/* the per-draw state the environment pass shares with the main pass (hle_render.c) */
typedef struct {
    HleDrawU u;
    int blend, zcmp, zupd, decal, linear, alphaToCoverage;
} HleDrawState;
void hle_draw_state(const HleRenderer *r, const HleDraw *d, float sx, HleDrawState *s);
/* tiles of draw d: textures / samplers into p, tile uniforms into s (no layout placement, fog or scissor) */
void hle_bind_tiles(HleRenderer *r, const HleFrame *f, const HleDraw *d, HleDrawState *s, HlePrepared *p);
void hle_set_blend(int kind);
/* glBindBufferRange(GL_UNIFORM_BUFFER, 0, ...) (loaded in hle_render.c) */
void hle_bind_uniform_range(GLuint ubo, GLintptr offset, GLsizeiptr size);

/* ---- shaders (RHLEShaders.swift) ---- */
GLuint hle_shaders_program(void);

#endif
