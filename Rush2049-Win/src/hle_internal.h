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
    int pixelsElsewhere;    /* the blob carries no pixels for it: the texel source keeps them by key (hle_frame_set_texel_source) */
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
    HleObject *objects;     /* nobjs: the GLB substitutes, smoothed bodies and car reflections find objects by name */
    HleCall *calls;         /* ncalls */
    /* the views the frame was drawn with (gcb_hle_snapshot_views; RHLEFrame.viewEyes): each view's eye in game units, in the order the
     * frame draws them; the frame's world positions are (position - eye) * 16, x negated unless mirrored. nviewEyes 0: not known */
    float viewEyes[4][3];
    int nviewEyes, mirrored;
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
    int sharedFile;         /* high quality: index + 1 of the replacement file whose texture this key shares (0 = own image) */
    int upscaled;           /* the replacement is larger than the N64 texture (a high-resolution pack), not the game's own
                               texels at their own size (the resources folder holds every extracted texture as a same-size PNG) */
    int provisional;        /* drawn from the frame's own texels while its replacement file waits for a frame with time left (the
                               per-frame budget of file loads, HLE_TEX_FILE_BUDGET_MS); resolved again on a later frame */
    float material;         /* high quality: the look's surface class from the N64 texels (hle_material.c, HLE_MATERIAL_*) */
} HleTexEntry;

/* the look's surface classes (hle_material.c), as HleDrawU.look.w: plain, road (asphalt), emissive + its strength (0..1) */
#define HLE_MATERIAL_PLAIN 0.0f
#define HLE_MATERIAL_ROAD 1.0f
#define HLE_MATERIAL_EMISSIVE 2.0f
float hle_material_classify(uint64_t key, const uint8_t *rgba, int w, int h);

/* the look's scenery dressing (hle_dress.c): tubes and signs drawn into the scene targets, and the road material's zone */
enum { HLE_DRESS_MAX_ROAD = 8, HLE_DRESS_MAX_LIGHTS = 12 };
typedef struct HleDress HleDress;
typedef struct {
    float relToTrack[16];                 /* draw list -> dressing coordinates (column-major) */
    float box[HLE_DRESS_MAX_ROAD][4];     /* a road segment: centre x, z, half length, half width */
    float dir[HLE_DRESS_MAX_ROAD][4];     /* its direction x, z */
    int count;
    GLuint tex;                           /* the wet asphalt material (dress/road.png) */
    float light[HLE_DRESS_MAX_LIGHTS][4]; /* the signs' and shop windows' light on what is near them: draw-list position, reach */
    float lightColour[HLE_DRESS_MAX_LIGHTS][4];
    int nlights;
} HleDressRoad;
HleDress *hle_dress_new(const char *resources);
void hle_dress_free(HleDress *d);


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
    int deferred;                 /* replacement loads put off to a later frame (the per-frame budget) */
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
    int highQuality;        /* CPU mip chains for every texture, replacements shared per file (hle_tex_set_high_quality) */
    HleFileTex *files;
    int nfiles, capfiles;
    double frameFileMs;     /* this frame's time reading + uploading replacement files (the budget's) */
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
    int glass;              /* the glTF material is glass (its name: WIND, WINS, BKWS, GLASS): reflects more, sharper */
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
    int objectsHidden, callsSubstituted, trianglesSmoothed;
    int carBodies, carBodiesDrawn;   /* car body calls with a GLB substitute and a draw in the pass; those whose substitute was drawn */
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
    int32_t ext[4];         /* GL port only: x = decal (depth bias in the shader); y = near fade of a smoke puff (hle_render.c smoke_near_fade:
                               the combined alpha times y / 1024; 0 = none) */
    float xf[4];            /* GL port only: x' = x * xf.x + xf.y * w (the 4:3 squeeze, or the widescreen race layout's placement) */
    float fogp[4];          /* per-pixel fog (high quality, RHLEPixelFog): x > 0.5 on, y mul, z ofs */
    float refl[4];          /* car paint reflection (high quality, hle_reflect.c): x mode (0 off, 1 GLB body, 2 N64 SHEEN shell), y strength,
                               z Fresnel reflectance at normal incidence, w environment mip level (blur) */
    float eye[4];           /* the camera's position in the draw list's world space; w: the environment's top mip level */
    float camRight[4], camUp[4], camFwd[4];   /* the camera's axes; camRight.w / camUp.w: 1 / (512 * the shell's G_TEXTURE scale s / t) */
    float look[4];          /* the look's scene pass (hle_look.c): colour gain, material (1 car, 2 world, 3 sky), writes normal / motion */
} HleDrawU;

typedef struct {
    float aspect;           /* output width/height; 4/3 = original */
    int highQuality;        /* RHLEConfig.highQuality: mip chains, trilinear + anisotropic filtering, per-level replacement
                               keys, alpha-to-coverage cut-outs when the target is multisampled; 0 = today's output exactly */
    int substituteModels;   /* draw models/<OBJ>_LOD<n>.glb / <OBJ>.glb instead of the game's geometry (1) */
    int modelLodBias;       /* a call the game drew at level n takes the substitute of level max(0, n - bias) when there is one (0) */
    int smoothBodies;       /* high quality only: round the allowlisted N64 car bodies the game draws with its own model (1) */
    int raceLayout;         /* RHLEConfig.raceLayout: the widescreen race layout (hle_widescreen.c), set by the host in a race */
    int pixelFog;           /* RHLEConfig.pixelFog: with high quality, fog per pixel (1, the default) or per vertex (0) */
    int reflections;        /* RHLEConfig.reflections: with high quality, car paint reflections (1, the default; RUSH_REFLECTIONS=0 off) */
    int roundSky;           /* RHLEConfig.roundSky: with high quality, the sky drawn round (hle_sky.c; 1, the default; RUSH_ROUND_SKY=0 off) */
    int skySeams;           /* RHLEConfig.skySeams: with the round sky, clamped panels from padded textures (1; RUSH_SKY_SEAMS=0 off) */
    int trees3D;            /* RHLEConfig.trees3D: with high quality, volumetric trees and forest walls (hle_forest.c; 1, the default;
                               RUSH_TREES3D=0 keeps the game's crossed cards and flat strips) */
    int backdrop;           /* RHLEConfig.backdrop: with high quality on a target wider than 4:3, outside the race layout, how the sides
                               of a front-end screen with a full-screen background are filled from it, blurred (1; hle_backdrop.c) */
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

/* ---- volumetric trees and forest walls (hle_forest.c, RHLEForest.swift, RHLEForestShaders.swift) ---- */
enum { HLE_TREE_PINE = 0, HLE_TREE_LEAFY = 1 };
enum { HLE_FOREST_NONE = 0, HLE_FOREST_TREE = 1, HLE_FOREST_WALL = 2 };
enum { HLE_TREE_LEVELS = 3, HLE_TREE_VARIANTS = 4, HLE_TREE_VERTEX_FLOATS = 14 };
/* levels of detail by the tree's screen height (a share of the view's height): finer above lodNear / lodFar, the finer level
 * dissolving into the coarser over a factor lodBand above each switch */
#define HLE_FOREST_LOD_NEAR 0.11f
#define HLE_FOREST_LOD_FAR 0.035f
#define HLE_FOREST_LOD_BAND 1.3f
/* A tree / wall draw of frame f: HLE_FOREST_TREE (crossed cards) or _WALL (a forest strip), *shape its trees' HLE_TREE_*; else NONE. */
int hle_forest_kind(const HleFrame *f, const HleDraw *d, int *shape);
/* the deterministic generator (RHLEForestRandom, SplitMix64) and hash: the same trees on every machine and every frame */
typedef struct { uint64_t state; } HleForestRandom;
void hle_forest_random_init(HleForestRandom *r, uint64_t seed);
uint64_t hle_forest_random_next(HleForestRandom *r);
float hle_forest_random_unit(HleForestRandom *r);                     /* 0 ..< 1 */
float hle_forest_random_range(HleForestRandom *r, float a, float b);
uint64_t hle_forest_hash(const int64_t *values, int n);
/* a tree texture's silhouette in game texels, t = 0 at the ground (RHLETreeSilhouette) */
typedef struct {
    int width, height;      /* the image's size (its rows are the silhouette's rows) */
    float scale;            /* image pixels per game texel (a replacement image larger than the game's texture), 1 the game's own */
    float trunkS, trunkRadius;
    float canopyBottom, canopyTop;
    float *radius;          /* per row: the canopy's half width (smoothed over 3 rows) */
    float *rowMin, *rowMax; /* per row: the opaque texels' first and last column (-1: an empty row) */
} HleTreeSilhouette;
/* from an RGBA image (bytes long) w x h, `scale` image pixels per game texel. 0 = out of memory. */
int hle_tree_silhouette_from_rgba(HleTreeSilhouette *s, const uint8_t *rgba, size_t bytes, int w, int h, float scale);
void hle_tree_silhouette_free(HleTreeSilhouette *s);
/* a species' meshes: variants x levels in one array of HLE_TREE_VERTEX_FLOATS-float vertices (position, volume normal, texel, card
 * (the trunk's column, the shell's slide), ambient occlusion, kind, seed, size); the canopy ellipsoid (centre height, vertical
 * radius, horizontal radius) and the tree's top, texel units */
typedef struct {
    float *floats;
    int nfloats, cap;
    int first[HLE_TREE_VARIANTS][HLE_TREE_LEVELS], count[HLE_TREE_VARIANTS][HLE_TREE_LEVELS];
    float canopy[4];
} HleTreeMeshes;
int hle_tree_meshes_build(HleTreeMeshes *m, int shape, const HleTreeSilhouette *s, uint64_t seed);
/* one tree to draw (10 vec4, per-instance attributes 5..14): its base (world) and seed, its axes (world units per texel unit;
 * axisX.w the level dissolve), its colours at the ground and the top (the game's vertex colours), its canopy ellipsoid; a leafy
 * tree's two game cards' vertex colours (RGBA8, r in the low byte: bottom left, bottom right, top left, top right) and its second
 * game card (its trunk point x, z in the tree's texel units from the base, its angle) */
typedef struct {
    float base[4], axisX[4], axisY[4], axisZ[4], colourBottom[4], colourTop[4], canopy[4];
    uint32_t cornersA[4], cornersB[4];
    float secondCard[4];
} HleTreeInstance;
/* std140 uniform block "ForestU" (binding 1; RHLEForestU, strip last), 272 bytes */
typedef struct {
    float clip[16];         /* world -> framebuffer clip (the call's, fitted from its vertices), column-major */
    float prevClip[16];     /* world now -> framebuffer clip 1/60 s earlier (the look's motion) */
    float xform[4];         /* x scale, x shift (the 4:3 squeeze or the race layout's placement), 1 = prevClip valid, frame number */
    float sun[4];           /* toward the sun (world), strength */
    float sunTint[4];       /* the sun's tint, the diffuse wrap */
    float sky[4];           /* ambient from above, how much occlusion darkens */
    float ground[4];        /* ambient from below, back-light translucency */
    float tile0[4];         /* the draw's tile 0: shift factors, uls / ult (texels) */
    float eye[4];           /* the camera (world) */
    float prevEye[4];       /* the camera 1/60 s earlier (the eye-facing clusters' previous corners) */
    float strip[4];         /* a wall's understory: cut line t, ragged amplitude, darkening (RHLEForestU.strip) */
} HleForestU;
typedef struct { int species, variant, level, firstInstance, instanceCount; } HleForestBatch;
/* ---- model trees (hle_forest_models.c, RHLEForestModels.swift): the pack's models/trees/trees.json ---- */
/* one mesh part of a model level: its buffers (HleGlbVertex), index count (indexed) or vertex count, texture, foliage or bark */
typedef struct { GLuint vbo, ibo; int count; GLuint texture; int foliage; } HleTreeModelPart;
typedef struct {
    char *id;
    int state;              /* 0 not loaded yet, 1 loaded, -1 failed */
    HleTreeModelPart *parts[2];   /* LOD0, LOD1: bark first, then the cut-out foliage */
    int nparts[2];
    int triangles[2];
    float radius, crownBottom, crownRadius;   /* model units (the model is 1 tall); crownRadius: 85% of LOD0's foliage vertices nearer */
    GLuint impostorColor, impostorNormal;     /* 4 x 2 views; colour (keepCoverage mips), normal + foliage mask */
    float impostorSize, impostorBottom;
    int mixed;              /* trunk and foliage in one texture (no bark material): bark told from foliage per texel */
    float foliageMean[3], barkMean[3];        /* mean texel colours (stored values, 0..1) */
} HleTreeModel;
typedef struct { uint64_t key; int *models; int n; } HleTreeModelMap;   /* a texture key -> model indices */
typedef struct {
    char *folder;           /* <pack or resources>/models/trees */
    void *json;             /* the parsed trees.json (Js), its model entries read on first use */
    HleTreeModel *models;
    int nmodels;
    HleTreeModelMap *maps[3];   /* trees, walls, walls_far */
    int nmaps[3];
    int gl;                 /* upload to GL (0: the CPU tests) */
} HleTreeModelLibrary;
enum { HLE_TREE_MAP_TREES = 0, HLE_TREE_MAP_WALLS = 1, HLE_TREE_MAP_WALLS_FAR = 2 };
/* the library of folder (NULL: none: no trees.json, or RUSH_TREE_MODELS=0) */
HleTreeModelLibrary *hle_tree_models_open(const char *folder, int gl);
void hle_tree_models_free(HleTreeModelLibrary *lib);
/* the model indices a texture key maps to (map HLE_TREE_MAP_*), NULL none */
const HleTreeModelMap *hle_tree_models_map(const HleTreeModelLibrary *lib, int map, uint64_t key);
/* model k, loaded on first use; NULL when it does not load */
HleTreeModel *hle_tree_model(HleTreeModelLibrary *lib, int k);
int hle_tree_model_index(const HleTreeModelLibrary *lib, const char *id);
/* An RGBA image's mip chain (RHLETreeModelLibrary.texture): box-filtered levels down to 1 x 1; keepCoverage: each level's alpha
 * scaled so that as many texels pass the 0.5 cut as in the full image. level(ctx, k, w, h, rgba) gets each level; 0 = out of memory. */
int hle_tree_mip_chain(const uint8_t *rgba, int w, int h, int keepCoverage, void (*level)(void *ctx, int k, int w, int h, const uint8_t *px), void *ctx);
/* the palette a model tree is tinted toward (RHLETreePalette): from an image whose rows run from the ground up; band >= 0: a wall
 * strip's band (its first row with sky) */
typedef struct { float foliage[3], bark[3]; } HleTreePalette;
void hle_tree_palette(HleTreePalette *p, const uint8_t *rgba, int w, int h, float band);
/* one model tree to draw (8 vec4, RHLETreeModelInstance): the trunk's foot (world) and a seed; the model's axes in the world (scaled;
 * x.w the level fade, y.w the crown's bottom, z.w the model's radius, model units); the foliage's and the bark's palette colours (w:
 * the model's mean brightness); the game's vertex colours at the bottom and top */
typedef struct { float base[4], axisX[4], axisY[4], axisZ[4], foliage[4], bark[4], colourBottom[4], colourTop[4]; } HleTreeModelInstance;
/* level 0 LOD0, 1 LOD1, 2 impostor; the first shadowCount instances cast a shadow (HLE_TREE_SHADOW_RADIUS) */
typedef struct { int model, level, firstInstance, instanceCount, shadowCount; } HleTreeModelBatch;
/* A wall column's model trees kept in world space across frames (RHLEForest.WallTree / WallTreeColumn): the game culls a strip on its
 * own 4:3 view and swaps objects by distance, so a strip beside the view or one the camera is passing stops being drawn while its
 * trees are still in sight. Drawn whenever one of them is in a view (each view's frustum, as every model tree is tested), however long
 * ago the game drew their strip; dropped when none of them has been in a view for HLE_WALL_TREE_LIFE refreshes, when another column
 * stands where they do, or when the track changes. */
typedef struct { int model; HleTreeModelInstance instance; float height; int finest; } HleWallTree;
/* Where a frame's world positions are in the game's world (RHLEFrameSpace): (game - eye) * 16, x negated unless the track is mirrored */
typedef struct { float eye[3]; float xSign; } HleFrameSpace;
#define HLE_FRAME_SPACE_SCALE 16.0f
/* the space of view `view` of frame f (eyes: the refresh's interpolated eyes, NULL the frame's own); 0 when the frame's views are not known */
int hle_frame_space(const HleFrame *f, int view, const float (*eyes)[3], int neyes, HleFrameSpace *out);
void hle_frame_space_game(const HleFrameSpace *s, const float p[3], float out[3]);
void hle_frame_space_frame(const HleFrameSpace *s, const float g[3], float out[3]);
/* the look's dressing (hle_dress.c) of the venue into the bound scene targets, placed by the frame space (vp: draw list -> the look's
 * clip; jitter: TAA, NDC); fills road (the road material's zone); 1 if drawn */
int hle_dress_draw(HleDress *d, const HleFrameSpace *space, int venue, const float vp[16], const float jitter[2], HleDressRoad *road);
/* the rebuilt stretch (hle_rebuild.c): drawn instead of the N64 scenery inside its corridor (high quality, one view) */
typedef struct HleRebuild HleRebuild;
HleRebuild *hle_rebuild_new(const char *resources);
void hle_rebuild_free(HleRebuild *b);
int hle_rebuild_active(HleRebuild *b, int venue, float aniso);   /* loads the venue's stretch; 1 when it has one */
/* a copy of the frame's vertices with the stretch's N64 triangles collapsed (NULL: nothing hidden); its trees' draws set in hidden */
const uint8_t *hle_rebuild_hide(HleRebuild *b, const HleFrame *f, const uint8_t *verts, const unsigned char *scene, const unsigned char *carCall,
                                unsigned char *hidden, const HleFrameSpace *space);
int hle_rebuild_draw(HleRebuild *b, const HleFrameSpace *space, const float vp[16], const float jitter[2]);
int hle_rebuild_origin(const HleRebuild *b, float out[3]);              /* the stretch's origin (game feet); 0 when none is loaded */
int hle_rebuild_covers(const HleRebuild *b, float gx, float gz);        /* a point (game feet) is inside the corridor or its vista */
int hle_rebuild_in_corridor(const HleRebuild *b, float gx, float gz);   /* inside the corridor itself (the vista keeps the N64 roads) */
/* render2, the remastered world's WebGPU renderer (hle_render2.c): RUSH_RENDER=wgpu and render2 ready */
int hle_render2_enabled(void);
void hle_render2_game_frame(void);   /* the look drew a race frame itself (render2 on, outside the stretch): render2's canvas hides */
/* a column's trees and ends where they were planted, and that view's space (the frame's positions move with the eye) */
typedef struct { uint64_t key; HleWallTree *trees; int n, cap; int inView; float a[2], b[2]; HleFrameSpace space; } HleWallTreeColumn;
enum { HLE_WALL_TREE_LIFE = 180 };
#define HLE_TREE_MODEL_NEAR 0.2f
#define HLE_TREE_MODEL_FAR 0.06f
/* how far past its widest vertex a tree's leaves reach into the view when the eye is beside them (their cards, the near plane): the
 * eye-inside dissolve starts there (RHLEForest.leafReach) */
#define HLE_TREE_LEAF_REACH 1.1f
/* a model tree whose shadow stays farther than this from the camera (world units, across the ground) casts none; a shadow is
 * taken to reach at most HLE_TREE_SHADOW_REACH (RHLEForest.modelShadowRadius, modelShadowReach) */
#define HLE_TREE_SHADOW_RADIUS 1200.0f
#define HLE_TREE_SHADOW_REACH 3200.0f
/* no model tree's foot nearer the track's paths than HLE_TREE_ROAD_CLEARANCE (frame units, 16 to a game unit: half the road and a margin) or farther than
 * HLE_TREE_BACKDROP_DISTANCE (a backdrop strip: nothing is drawn between the road and its foot); a wall whose column ends are all
 * past it keeps the game's strip (RHLEForest.roadClearance, backdropDistance) */
#define HLE_TREE_ROAD_CLEARANCE 450.0f
#define HLE_TREE_BACKDROP_DISTANCE 8000.0f
/* a wall tree's height above its strip art's opaque top, at most (a share of that top) */
#define HLE_WALL_CANOPY_MARGIN 1.12f
#define HLE_TRACK_PATH_CELL 1024.0f
/* The track's paths across the ground (RHLETrackPaths): their segments (ax, az, bx, bz) in a grid of HLE_TRACK_PATH_CELL cells over
 * their bounds (cellStart[c] .. cellStart[c + 1] index cellSegments). */
typedef struct {
    float *segments; int nsegments;
    int *cellStart, *cellSegments; int cellsX, cellsZ; float x0, z0;
    uint64_t signature;
} HleTrackPaths;
/* what a tree / wall draw draws: its uniforms, its instance batches; a wall's layers (vertices in the layer records); its model
 * trees' batches; a wall with model trees draws its strip (vertices first .. first + n) as the understory at their feet */
typedef struct {
    HleForestU u; int wall; int layerFirst, layerCount; int firstBatch, nbatches, instances;
    int firstModelBatch, nmodelBatches, understory;
    uint32_t first, n;
} HleForestPlan;
typedef struct { uint64_t key; float band; } HleWallBand;
/* a strip texture's opaque top per texel column: one past its highest opaque row (row 0 at the ground), 0 where the column is clear;
 * n 0 when its texels are not known */
typedef struct { uint64_t key; float *tops; int n; } HleWallTops;
/* a species: its silhouette, its meshes (their floats freed once in vbo: only the ranges stay) */
typedef struct { uint64_t key; int shape; HleTreeSilhouette silhouette; HleTreeMeshes meshes; GLuint vbo; } HleForestSpecies;
typedef struct {
    HleForestSpecies *species;
    int nspecies, capspecies;
    int32_t (*joinedEnds)[4];   /* wall ends seen joined to another wall quad (model corner, object): they never taper */
    int njoined, capjoined;
    HleWallBand *wallBands; /* forest strip textures' canopy bands (texel rows), by key */
    int nwallBands, capwallBands;
    HleWallTops *wallTops;  /* forest strip textures' opaque tops per texel column, by key */
    int nwallTops, capwallTops;
    /* model trees (hle_forest_models.c): the library (NULL none), wall quads' sides away from the road (by quad seed, fixed when
     * first seen), tree / strip palettes by key; the last prepare's model instances and batches */
    HleTreeModelLibrary *library;
    int libraryTried;
    char *resources, *pack;  /* where models/trees/trees.json is looked for (the pack's first) */
    struct HleWallSide { uint64_t seed; float side; } *wallSides;
    int nwallSides, capwallSides;
    struct HleForestPalette { uint64_t key; int ok; HleTreePalette p; } *palettes;
    int npalettes, cappalettes;
    HleTreeModelInstance *modelInstances;
    int nmodelInstances, capmodelInstances;
    HleTreeModelBatch *modelBatches;
    int nmodelBatches, capmodelBatches;
    HleWallTreeColumn *wallTreeColumns;   /* the wall columns' cached trees (keyed by texture, object and model-space foot) */
    int nwallTreeColumns, capwallTreeColumns;
    float sunDirection[3], sunColor[3];   /* the sun (the look's venue) */
    HleTrackPaths paths;                  /* the track's paths (hle_forest_set_track_paths, game units): the model trees keep off the road */
    float shownEyes[4][3];                /* the views' eyes this refresh's vertices were drawn at (the host's interpolation; RHLEForest.shownEyes) */
    int nshownEyes;                       /* 0: the frame's own */
    int frameNumber;        /* the refresh number (the host's, every refresh: the dither and the kept wall trees' clock) */
    /* the last prepare: per draw its plan + 1 (0 none), the plans, batches and instances */
    int cacheValid;
    uint64_t cacheSerial, cacheKey;
    int *planOf;
    int capPlanOf;
    HleForestPlan *plans;
    int nplans, capplans;
    HleForestBatch *batches;
    int nbatches, capbatches;
    HleTreeInstance *instances;
    int ninstances, capinstances;
    uint8_t *layerBytes, *layerPrevBytes;   /* the walls' layers: RDLF vertex records, and the same 1/60 s earlier */
    size_t nlayerBytes, caplayerBytes;
    /* GL: made on first use */
    int failed;
    GLuint vao, instanceVbo, ubo;
    size_t uboStride;
    GLuint treeProg, treeLookProg, shadowProg;
    GLint treeLookLoc[2], shadowLightLoc;
    /* model trees' GL objects (made on first use): programs [mesh, impostor] x [normal, look], the shadow program, the understory
     * [normal, look]; their u_part / look uniforms; vertex arrays, the instance buffer, the sampler, a white texture */
    int modelFailed;
    GLuint modelProg[2][2], modelShadowProg, understoryProg[2];
    GLint modelPartLoc[2][2], modelLookLoc[2][2][2], modelShadowLightLoc, understoryLookLoc[2][3];
    GLuint modelVao, impostorVao, modelInstanceVbo, modelSampler, whiteTexture;
} HleForest;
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
/* The draws of frame f (vertex data verts) that make its full-screen background (RHLEWidescreenBackdrop.draws): the first run of
 * consecutive texture rectangles with one render state that tile the framebuffer, the runs before it that tile it without writing
 * depth, and the full-framebuffer fills before it. 1: keep[i] (ndraws entries) set for them; 0: no such background. */
int hle_wide_backdrop_draws(const HleFrame *f, const uint8_t *verts, unsigned char *keep);

/* the vertex program of a GLB substitute's draws: its uniforms (RHLEGlbU) */
typedef struct {
    float mvpf[16];         /* object -> framebuffer clip (column-major) */
    float mv[16];           /* object -> world (normals: upper 3x3) */
    float factor[4];        /* baseColorFactor */
    float lightCol[3][4];   /* lights then ambient (0..255) */
    float lightDir[3][4];
    int flags[4];           /* x: use COLOR_0, y: lit, z: fog, w: nlights */
    float fog[4];           /* mul, ofs, x scale (the 4:3 squeeze or the race layout's), x offset (race layout; NDC) */
} HleGlbU;

enum { HLE_SOURCE_FRAME = 0, HLE_SOURCE_SMOOTH = 1, HLE_SOURCE_MODEL = 2, HLE_SOURCE_FOREST = 3 };

typedef struct {
    uint32_t first, n;      /* FRAME: vertices of the frame; SMOOTH: first vertex in the smoothing buffer, triangles */
    int source;             /* HLE_SOURCE_* */
    const HleModelPrimitive *primitive;   /* MODEL */
    int glb;                /* MODEL: index in the frame's HleGlbU list */
    int blend, zcmp, zupd;
    int call;               /* the draw's object call (the look: a GLB / smoothed call's motion), -1 none */
    int forestPlan;         /* FOREST: the draw's plan in HleRenderer.forest (hle_forest_draw) */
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
    unsigned char *bodyCall;    /* per call: 1 = a car body (CAR<n>FRAME / HOOD): its GLB substitute reflects (mode 1) */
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

/* ---- the high-quality look (hle_look.c, RHLELook.swift) ---- */
enum { HLE_PASS_NORMAL = 0, HLE_PASS_LOOK_SCENE = 1, HLE_PASS_LOOK_SHADOW = 2 };
/* the uniforms of a GLB vertex program */
typedef struct {
    GLint mvpf, mv, factor, lightCol, lightDir, flags, fog;
    GLint viewKick, viewJitter, viewMotion, light;   /* the look's programs */
} HleGlbLocations;
typedef struct HleLook HleLook;
/* what an encode draws (hle_renderer_encode): the pass, which draws (filter[i] == filterKeep; NULL: all), the draws left out (the
 * game's blob shadows while the look draws real ones), the vertex programs' view, the draw-list vertices' positions 1/60 s earlier
 * (prevVbo, 0: none), each call's screen motion (GLB / smoothed draws) and the car calls (material). Zeroed: the normal pass. */
typedef struct {
    int pass;
    const unsigned char *filter;
    int filterKeep;
    const unsigned char *hidden;
    const unsigned char *carCall;
    const float (*callMotion)[2];
    float kick[4], jitter[4];
    float light[16];        /* world -> the sun's clip (column-major; the shadow pass) */
    float lightGain;        /* the game's additive light in HDR */
    GLuint prevVbo;
    const uint8_t *prevVerts;   /* the frame's vertex records 1/60 s earlier (encode uploads them into prevVbo, the round sky after them) */
    int hasFirstScene;      /* out: the x placement of the first 3D draw encoded */
    float firstSceneScale, firstSceneOffset;
} HleEncodePass;

/* ---- the front end's background on a wider target (hle_backdrop.c, RHLEBackdrop.swift) ---- */
typedef struct {
    GLuint prog, vao;
    GLint locPicture, locBlur, locShade;
    GLuint fbo, art, depth;     /* the 4:3 background picture (RGBA8, mipmapped) and its depth */
    int artW, artH, levels;
    unsigned char *keep;        /* per draw of keepFrame: 1 = a background draw */
    int keepCap, keepFound, keepValid;
    uint64_t keepFrame;
    int ready;                  /* the picture is drawn for readyFrame at readyW x readyH */
    uint64_t readyFrame;
    int readyW, readyH;
    int encoding;               /* the background is being encoded into the picture */
    int failed;
} HleBackdrop;

/* sampler key bits: modeS (2) | modeT (2) | linear | mip | anisotropic */
#define HLE_SAMPLER_KEYS 128

typedef struct HleRenderer {
    GLuint prog;
    /* GLB substitutes: their vertex program (the same combiner) and its uniform locations */
    GLuint glbProg;
    GLint loc_glb_mvpf, loc_glb_mv, loc_glb_factor, loc_glb_lightCol, loc_glb_lightDir, loc_glb_flags, loc_glb_fog;
    HleModelLibrary models;
    HleBodySmoothing smoothing;
    int (*paintIndex)(uint16_t color);   /* the N64 paint colour index of an RGBA5551 colour (-1 none): gcb_paint_index */
    /* this frame's substitutes and smoothed draws */
    const HleModel **callModel;          /* per call: its substitute, or NULL */
    unsigned char *callModelDrawn;       /* per call: its substitute prepared in this pass (at the first of its draws the pass draws) */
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
    uint8_t *glyph_verts;   /* the frame's vertices with glyphs drawn from their cells (hle_glyph_fit) */
    size_t glyph_verts_cap;
    size_t ustage_cap;
    HlePrepared *prep;
    int prep_cap;
    HleRenderStats stats;
    HleConfig config;
    HleTexCache textures;
    HleWideLayout layout;   /* the last race layout (config.raceLayout) */
    float layoutViewWidening;   /* of the last frame encoded (1 = none): the host widens the interpreter's x clip to match */
    HleEnvMap env;          /* car paint reflections (high quality) */
    HleEncodePass pass;     /* the look's passes (hle_look.c); zeroed = the normal pass */
    GLuint lookProg, lookGlbProg, shadowProg, shadowGlbProg;   /* made on the look's first use */
    HleGlbLocations lookGlbLoc, shadowGlbLoc;
    GLint lookLoc[3], shadowLoc;   /* the look program's u_viewKick / u_viewJitter / u_viewMotion; the shadow program's u_light */
    HleSkyDome sky;         /* the round sky of the frame being encoded (high quality) */
    HleSkyAxis skyAxis;     /* its axis, kept across frames */
    HleSkyPanelTexture *skyPanels;   /* its padded panel textures (RHLESkySeams) */
    int nskyPanels, capskyPanels;
    uint64_t skyFrame;      /* encodes so far (the padded textures' last use) */
    HleForest forest;       /* the volumetric trees (high quality, config.trees3D): species, wall joins, the encode's instances */
    GLint envFaceVPLoc, envPassLoc;   /* uniforms of the program: the environment face's view-projection, 1 in the environment pass */
    HleBackdrop backdrop;   /* the front end's background across a wider target's sides (high quality, config.backdrop) */
} HleRenderer;
/* High quality, a front-end screen on a target wider than 4:3 (config.backdrop): its background drawn alone into the 4:3 picture
 * (hle_renderer_encode, before its pass); then the sides of the target from it (before the frame's draws). */
void hle_backdrop_prepare(HleRenderer *r, HleFrame *f, int width, int height, const uint8_t *verts);
void hle_backdrop_draw_sides(HleRenderer *r, const HleFrame *f, int width, int height);
void hle_backdrop_free(HleRenderer *r);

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
/* the look (RHLE_LOOK defined: the scene pass's normal / motion targets and view transform), and its shadow pass */
GLuint hle_shaders_look_program(void);
GLuint hle_shaders_look_glb_program(void);
GLuint hle_shaders_shadow_program(void);
GLuint hle_shaders_shadow_glb_program(void);
/* the volumetric trees (hle_forest.c; RHLEForestShaders): a tree mesh per instance (look 1: the look's scene pass), the trees in the
 * look's shadow map */
GLuint hle_shaders_tree_program(int look);
GLuint hle_shaders_tree_shadow_program(void);
/* the model trees (RHLEForestModels): a mesh level or the impostor per instance (look 1: the look's scene pass), their shadow (meshes
 * only), a wall's strip cut down to the understory */
GLuint hle_shaders_tree_model_program(int impostor, int look);
GLuint hle_shaders_tree_model_shadow_program(void);
GLuint hle_shaders_understory_program(int look);
/* the GLB substitutes' program: rhle_vs_glb with the same combiner (attributes 0 position, 1 TEXCOORD_0, 2 COLOR_0, 3 normal) */
GLuint hle_shaders_glb_program(void);

/* ---- the volumetric forest's frame (hle_forest.c) ----
 * hle_forest_prepare: the plans of the tree / wall draws the pass draws (filter[i] == filterKeep; NULL all) from this refresh's
 * vertex records and those 1/60 s earlier (NULL: no motion); 1 = some (cached while the frame, pass and vertices stay).
 * The tree species' silhouettes come from `textures`' replacement images when they are larger. hle_forest_plan: draw i's plan,
 * -1 none. hle_forest_gl_ready: the GL objects and programs (made on first use); 0 = the forest
 * cannot be drawn here. hle_forest_upload: the encode's instances and uniforms into their buffers. hle_forest_draw: one tree plan
 * with the bound draw uniforms, textures and render state (program and vertex array left changed); a wall's layers are drawn by
 * the caller from F->layerBytes, appended after the frame's vertices. */
int  hle_forest_prepare(HleForest *F, HleTexCache *textures, const HleFrame *f, const uint8_t *vertices, const uint8_t *previous, const unsigned char *filter,
                        int filterKeep, const HleWidePlacement *placements, float squeeze);
int  hle_forest_plan(const HleForest *F, int draw);
int  hle_forest_gl_ready(HleRenderer *r);
void hle_forest_upload(HleRenderer *r);
void hle_forest_draw(HleRenderer *r, int planIndex);
/* the model trees of a plan (hle_forest_models.c), after its trees / understory, with the bound draw uniforms and render state;
 * binds its own textures and samplers on units 0 and 1 */
void hle_forest_draw_models(HleRenderer *r, const HleForestPlan *plan);
void hle_forest_models_free(HleForest *F);
void hle_forest_models_upload(HleRenderer *r);
/* a wall plan's strip as the understory (the frame's vertex array and buffer bound after it) */
void hle_forest_draw_understory(HleRenderer *r, const HleForestPlan *plan);
void hle_forest_free(HleForest *F);
/* The track's paths (x / z pairs: paths[k] with counts[k] points, path 0 the minimap's route, a loop; none without it, an arena): kept as they are when unchanged
 * (RHLEForest.setTrackPaths); the wall sides decided before are forgotten when they change. */
void hle_forest_set_track_paths(HleForest *F, const float *const *paths, const int *counts, int npaths);
/* The nearest path point within `reach` of (x, z): 1 and its point and distance, 0 when none (RHLETrackPaths.nearest). */
int hle_track_paths_nearest(const HleTrackPaths *p, float x, float z, float reach, float *px, float *pz, float *distance);
/* The track's paths as one view of a frame sees them (RHLETrackPathsInView): (x, z), reach, the point and distance in the frame's world
 * units; nothing near when `space` is NULL (the frame's place in the world is not known). */
typedef struct { const HleTrackPaths *paths; const HleFrameSpace *space; } HleTrackPathsInView;
int hle_track_paths_in_view_empty(const HleTrackPathsInView *p);
int hle_track_paths_in_view_nearest(const HleTrackPathsInView *p, float x, float z, float reach, float *px, float *pz, float *distance);

/* ---- the look (hle_look.c) ----
 * hle_look_new: the GL objects (NULL: the look cannot run here: no float render targets or float blending). hle_look_draw: the frame's
 * 3D view with the look (shadow map, scene, post-processing) into its own targets, then the result and the HUD into the framebuffer that
 * was bound (width x height, cleared); 0 = nothing drawn (no 3D view): draw the frame without the look. verts / prev: this refresh's
 * vertex records (NULL: the frame's) and the same 1/60 s earlier (NULL: no motion). */
typedef struct {
    int venue;              /* gcb_view_look */
    float speed;            /* world units per second */
    int boosting;
    double refreshInterval; /* seconds since the last refresh */
    float shownFields;      /* how far the shown picture moved since the last refresh, in 1/60 s (TAA) */
} HleLookInputs;
HleLook *hle_look_new(HleRenderer *r);
void hle_look_free(HleLook *L);
int  hle_look_draw(HleLook *L, HleRenderer *r, HleFrame *f, const uint8_t *verts, const uint8_t *prev, int width, int height,
                   const HleLookInputs *in);
/* the interpreter's clip margin while the look is on (gcb_hle_set_view_margin) */
float hle_look_view_margin(void);

/* hands render2 this frame's camera, cars (their lights, wheels) and the game's own track (the scene draws of sceneVerts: the stretch's
 * N64 triangles collapsed; scene, hidden: the look's analysis) on a venue with a rebuilt stretch (cur: this refresh's vertex records,
 * the space the view-projection vp was fitted in; venue: gcb_view_look's);
 * 1 when render2 drew the frame */
int hle_render2_frame(HleRebuild *rebuild, const HleRenderer *r, const HleFrame *f, const uint8_t *cur, const uint8_t *sceneVerts,
                      const unsigned char *scene, const unsigned char *hidden, const unsigned char *carCall, const HleFrameSpace *space,
                      const float vp[16], int venue);

#endif
