/*
 * rdl — high-level F3DEX2 display-list interpreter ("RDL" = render draw list).
 *
 * Input: the memory of the frame (RdlMemory: big-endian pages of game memory,
 * rdl_mem.c) plus the address of a frame display list (OSTask.data_ptr of the
 * game's gfx task). Output: a normalized draw list:
 * triangles with clip-space and world-space positions, texel-space ST, shade
 * colour and fog; per draw the full RDP state (combiner, othermode, colours,
 * tiles), texture references (decoded from an emulated 4 KB TMEM, keyed), and
 * the object (OBHD name and LOD) the geometry came from.
 *
 * The microcode is stock F3DEX2.NoN.fifo 2.08 (ucode text XXH3 =
 * 0x4C12DAE0534D7135, data = 0x3BE3FAD9073FEB78; both match RT64's GBI database
 * entry F3DEX2_NON_FIFO_2_08), so the command semantics are standard GBI
 * (F3DEX_GBI_2). Nothing here is ROM-derived data: every table the interpreter
 * uses (OBHD catalog, matrices, vertices, textures) is read from the frame's pages.
 *
 * ROM: none (C helper)
 */
#ifndef GC_RENDER_RDL_H
#define GC_RENDER_RDL_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- output records ------------------------------------------------- */

enum { RDL_KIND_TRIS = 0, RDL_KIND_TEXRECT = 1, RDL_KIND_FILLRECT = 2 };

typedef struct {
    float clip[4];   /* N64 clip space: v * MV * P (row vectors), z in [-w,w]   */
    float pos[4];    /* framebuffer clip space: viewport applied, x/w,y/w in
                        [-1,1] over the colour image (y up), z' = (z+w)/2       */
    float world[3];  /* v * MV (MV = model->world in this game)      */
    float st[2];     /* texel units after G_TEXTURE scale (before tile shift /
                        uls); rects: texel coords of the corner                 */
    uint8_t rgba[4]; /* shade colour (vertex colour or lit); a = fog when G_FOG */
} RdlVertex;

typedef struct {
    uint8_t fmt, siz, pal, cms, cmt, masks, maskt, shifts, shiftt;
    uint16_t line, tmem;          /* line in 64-bit words, tmem word address */
    uint16_t uls, ult, lrs, lrt;  /* 10.2 fixed                              */
} RdlTile;

typedef struct {
    uint64_t key;        /* texture key (first 8 bytes of SHA-256 of the
                            canonical tile image)                               */
    uint32_t src;        /* game address the covering TMEM load read from     */
    uint32_t tlut_src;   /* game address of the TLUT load (CI), else 0        */
    uint32_t rice_crc;   /* Rice texture CRC over the source rows (cross-
                            reference with Rice texture dumps)                   */
    uint16_t w, h;       /* effective dims (2^mask on wrapped axes, else tile) */
    uint8_t fmt, siz;    /* tile G_IM_FMT / G_IM_SIZ                           */
    uint8_t mode_s, mode_t; /* 0 wrap, 1 mirror, 2 clamp (effective)           */
    uint8_t tlut_type;   /* 0 none, 2 RGBA16, 3 IA16                           */
    uint8_t ok;          /* 1 decoded                                          */
    uint32_t uses;       /* draws referencing it                               */
    uint8_t *rgba;       /* w*h*4                                              */
    uint8_t rgba_shared; /* rgba lies in the texture cache (RdlParams.tex_cache), which keeps it
                            until the frame is freed: not the frame's to free   */
} RdlTexture;

typedef struct {
    int      kind;            /* RDL_KIND_*                                    */
    uint32_t first_vertex;    /* into RdlFrame.verts, 3 per triangle           */
    uint32_t nverts;
    uint32_t dl_addr;         /* first command that drew into this batch       */
    /* RSP state */
    uint32_t geom;            /* geometry mode                                 */
    uint8_t  tex_on, tex_tile, tex_level;
    float    tex_scale[2];
    /* RDP state */
    uint32_t om_h, om_l;      /* othermode high / low                          */
    uint32_t comb_w0, comb_w1;/* G_SETCOMBINE words (low 24 bits of w0)        */
    uint8_t  prim[4], env[4], fogc[4], blend[4];
    uint32_t fill;
    uint8_t  prim_lod, prim_min;
    uint16_t prim_z, prim_dz;
    uint8_t  key_center[3], key_scale[3]; /* chroma key (unused by game so far) */
    uint16_t scissor[4];      /* ulx uly lrx lry, 10.2                         */
    uint32_t cimg, zimg;      /* colour / depth image addresses                */
    uint16_t cimg_w;
    uint8_t  ntiles;          /* tiles sampled: 2, or level+1 with TEXLOD (<=8) */
    RdlTile  tile[8];         /* tiles tex_tile .. tex_tile+ntiles-1           */
    int32_t  tex[8];          /* RdlFrame.textures index, -1 = none            */
    /* provenance */
    uint32_t texprog;         /* last G_DL target that starts with G_SETTIMG   */
    uint32_t object;          /* innermost called stream found in the OBHD idx */
    int32_t  object_idx;      /* RdlFrame.objects index, -1 = none             */
    int32_t  lod;             /* LOD slot of `object` in its OBHD entry        */
    int32_t  call;            /* RdlFrame.calls index (object call), -1 = none */
} RdlDraw;

typedef struct {
    char     name[16];
    uint32_t entry;           /* OBHD record address                           */
    uint32_t cmds[8];         /* LOD streams (0 = none)                        */
    float    dist[8];         /* LOD switch distances                          */
    uint32_t draws;           /* draws attributed in this frame                */
    uint8_t  source;          /* RDL_OBJSRC_*: where the identity came from    */
} RdlObject;

/* Object identity provenance. */
enum {
    RDL_OBJSRC_SCAN   = 1,   /* OBHD-shaped record found by the memory scan
                                (labelled scaffolding: draw drivers whose DL
                                emission is not decompiled yet)              */
    RDL_OBJSRC_DRIVER = 2,   /* supplied by a decompiled draw driver via
                                RdlParams.objmap (e.g. the track scene-node
                                LOD select scene_node_model_draw, game/track)       */
    RDL_OBJSRC_EMIT   = 3    /* emission time: the G_DLs the decompiled scene
                                draw driver (render_view -> scene_walk ->
                                scene_node_model_draw) actually emitted this frame,
                                rdl_emit_objmap()                       */
};

/* One entry of a draw-driver object map: "a G_DL into `stream` draws level
 * `lod` of the model record at `record`" (record +0x00 = NUL-terminated
 * OBJS name; the OBHD model record). */
typedef struct {
    uint32_t stream;
    uint32_t record;
    int32_t  lod;
    uint32_t source;          /* RDL_OBJSRC_DRIVER (or SCAN for tools)         */
    char     name[16];        /* the record's name when the map knows it (the
                                 app's native map: the frame's memory need not
                                 hold the record); "" = read it at `record`   */
} RdlObjMapEntry;

/* One G_DL into an identified object stream, with the RSP state the game had
 * set up for it: what a per-object GLB substitute needs to be drawn with the
 * game's own transform, viewport, lights and fog. */
typedef struct {
    int32_t  object_idx;      /* RdlFrame.objects index                        */
    int32_t  lod;
    uint32_t stream;          /* called stream (virtual)                       */
    uint32_t dl_addr;         /* address of the G_DL command                   */
    uint32_t first_draw;      /* draws [first_draw, first_draw + ndraws) belong */
    uint32_t ndraws;          /*   to this call (batches split at call edges)  */
    float    mv[4][4];        /* MV at the call (row vectors, model -> world)  */
    float    proj[4][4];      /* P at the call (projection x camera)           */
    int16_t  vp_scale[4], vp_trans[4];
    float    fog_mul, fog_ofs;
    uint32_t geom;            /* geometry mode at the call                     */
    uint8_t  nlights;
    float    light_col[3][3]; /* light 0..nlights-1, then ambient              */
    float    light_dir[3][3];
    float    lookat[2][3];
    uint16_t paint_color[3];  /* TLUT entries 32, 64, 96 at the call (RGBA5551): for a car body, the
                                 primary, second and third colours of its paint palette
                                 (car_paint_palette_build) */
} RdlObjCall;

typedef struct {
    uint32_t op_count[256];   /* executed commands per opcode                  */
    uint32_t unknown_ops;     /* opcodes without a handler (logged)            */
    uint32_t cmds;            /* total executed                                */
    uint32_t dl_calls, dl_branches, culldl_tested, culldl_culled;
    uint32_t vtx_loaded, tris_in, tris_culled_face, tris_offscreen;
    uint32_t mtx_loads, mtx_pushes, mtx_pops, mtx_mul;
    uint32_t tmem_loadblock, tmem_loadtile, tmem_loadtlut;
    /* rdl_tex_for_tile: tiles looked up, found by their state since the last load, found in the frame's memo, keyed and found in
     * the texture cache, decoded */
    uint32_t tex_lookups, tex_state_hits, tex_memo_hits, tex_cache_hits, tex_decodes;
    uint32_t texrects, fillrects;
    uint32_t errors;
    char     first_error[160];
} RdlStats;

/* Draw-time interpolation support. One record per distinct
 * vertex transform state the interpreter used (a new one at every matrix /
 * viewport change and at every DL-call edge): what rdl_blend needs to
 * re-transform a vertex with a blend of two frames' matrices. Presentation
 * only: nothing here is written back to the game. */
typedef struct {
    float    mv[4][4];        /* modelview at G_VTX (model -> world)               */
    float    proj[4][4];      /* projection x camera                               */
    float    mvp[4][4];       /* the product the vertices were transformed with    */
    float    pload[4][4];     /* last G_MTX LOAD|PROJECTION                        */
    float    pmul[4][4];      /* product of the G_MTX MUL|PROJECTION since it      */
                              /*   (proj = pmul * pload; identity when none)       */
    int16_t  vp_scale[4], vp_trans[4];
    uint32_t mv_src;          /* address of the G_MTX that last changed mv (0 none) */
    uint32_t key_obj;         /* identity: OBHD record of the innermost object call,*/
                              /*   else the innermost G_DL target, 0 top level     */
    uint32_t key_occ;         /* occurrence of key_obj among this frame's instances */
    uint32_t key_sub;         /* transform ordinal inside that instance            */
    int32_t  call;            /* RdlFrame.calls index, -1 none                     */
    uint8_t  pmul_n;          /* number of projection MULs folded into pmul        */
    uint8_t  forced_mvp;      /* G_MV_MATRIX forced the MVP: not decomposable      */
    uint8_t  ortho;           /* pload has no perspective divide (2D / HUD)        */
    uint8_t  hud;             /* created inside the HUD list (RdlParams.hud_lo/hi) */
} RdlXform;

typedef struct {
    RdlVertex  *verts;   uint32_t nverts,   cap_verts;
    RdlDraw    *draws;   uint32_t ndraws,   cap_draws;
    RdlTexture *textures;uint32_t ntextures,cap_textures;
    RdlObject  *objects; uint32_t nobjects, cap_objects;
    int32_t    *obj_calls; uint32_t nobj_calls, cap_obj_calls; /* object index per G_DL into an
                                         OBHD stream, in execution order       */
    RdlObjCall *calls;   uint32_t ncalls,   cap_calls;     /* same calls, full records */
    RdlStats    stats;
    uint32_t    dl_start;
    uint16_t    fb_w, fb_h;  /* framebuffer dims used for pos[] (scissor)  */
    /* viewport as last set (s16, 1/4 px) */
    int16_t     vp_scale[4], vp_trans[4];
    /* --- per-vertex transform provenance (append-only) --- */
    RdlXform   *xforms;  uint32_t nxforms,  cap_xforms;
    float     (*vmodel)[3];   /* per vertex (parallel to verts): model-space x,y,z */
    int32_t    *vxf;          /* per vertex: xforms index, -1 = screen space (rects) */
    uint32_t    cap_vaux;
    struct RdlTexCache *tex_cache_hold; /* the cache whose texels the frame's textures share (released by rdl_frame_free) */
} RdlFrame;

/* ---- the memory a frame is read from (rdl_mem.c) ---------------------
 * A set of 4 KB pages of big-endian game memory. A page is taken the first time it is read (from the fill function, or from an
 * image for the tools); a frozen store takes no more pages, so a build on another thread reads only what the recording pass copied.
 * Addresses are the game's (KSEG0 or physical); the store covers the 24-bit range the commands' address words reach (RDL_MEM_SPACE): the
 * console's 8 MB (RDL_MEM_SIZE, the images of the tools) and, past it, the online version's wide frame blocks (native/gfx3d.h). */
#define RDL_MEM_PAGE 4096u
#define RDL_MEM_SIZE 0x800000u
#define RDL_MEM_SPACE 0x1000000u
typedef struct RdlMemory RdlMemory;
typedef void (*RdlPageFill)(void *user, uint32_t phys, uint8_t page[RDL_MEM_PAGE]);
RdlMemory *rdl_mem_new(RdlPageFill fill, void *user);
RdlMemory *rdl_mem_from_image(const uint8_t *image, uint32_t size);   /* tools: pages are copied from the image on first read */
void     rdl_mem_free(RdlMemory *m);
void     rdl_mem_freeze(RdlMemory *m);
uint32_t rdl_mem_pages(const RdlMemory *m);
void     rdl_mem_touch(RdlMemory *m, uint32_t addr, uint32_t len);    /* take every page of [addr, addr + len) */
const uint8_t *rdl_mem_page(RdlMemory *m, uint32_t addr);         /* the RDL_MEM_PAGE bytes of addr's page (taken now if new), NULL: reads as 0 */
uint8_t  rdl_mem_r8 (RdlMemory *m, uint32_t addr);
uint16_t rdl_mem_r16(RdlMemory *m, uint32_t addr);
uint32_t rdl_mem_r32(RdlMemory *m, uint32_t addr);
void     rdl_mem_read(RdlMemory *m, uint32_t addr, void *dst, uint32_t n);
void     rdl_mem_to_image(const RdlMemory *m, uint8_t *image);        /* RDL_MEM_SIZE bytes, untaken pages 0 (snapshot files of the tests) */

/* ---- API ------------------------------------------------------------ */

typedef struct {
    RdlMemory     *mem;       /* the frame's memory                            */
    uint32_t       dl_start;  /* frame DL (virtual 0x80xxxxxx or physical)     */
    int            build_objects; /* object identity: bit0 = draw-driver tables
                                     (the caller's objmap; a tool's image map through rdl_image_objmap),
                                     bit1 = OBHD memory scan (scaffolding) */
    int            decode_textures;
    uint32_t       max_cmds;  /* 0 -> 2,000,000                                */
    void          *trace;     /* FILE*: one line per executed command, or NULL */
    int            no_culldl; /* validation: ignore G_CULLDL (walk every object) */
    /* --- append-only; zero = default behaviour --- */
    float          clip_x_scale;  /* widescreen: x frustum planes at |x| <= k*w for
                                     G_CULLDL and off-screen triangle rejection
                                     (k = target aspect / (4/3); 0 or 1 = N64)  */
    const RdlObjMapEntry *objmap; /* draw-driver object identity; when set, the
                                     OBHD scan only fills streams the map lacks */
    uint32_t       nobjmap;
    int            no_scan;       /* with objmap: do not run the OBHD scan at all */
    /* --- append-only --- */
    int            touch_sources; /* recording pass: every TMEM load takes the pages of its source (and of the rows a texture
                                     CRC reads) into `mem`, so a build of the same frame on frozen pages finds them */
    uint32_t       hud_lo, hud_hi;/* the game's 2D / HUD list [lo, hi) (live build:
                                     buffer the frame end called); transform states created
                                     inside a call into it are marked hud (never blended) */
    /* --- append-only --- */
    struct RdlTexCache *tex_cache; /* decoded textures kept across frames (rdl_tex_cache_new), or NULL */
    /* --- append-only --- */
    float          clip_y_scale;  /* y frustum planes at |y| <= k*w for G_CULLDL and off-screen triangle rejection
                                     (the high-quality look's FOV kick and shake widen the view; 0 or 1 = N64) */
    /* --- append-only --- */
    int            no_rice_crc;   /* the textures' rice_crc left 0: no renderer reads it (it cross-references Rice texture
                                     dumps, tools/render/rdl_dump), and it reads every new texture's source rows per frame */
} RdlParams;

/* The decoded-texture cache of decode_textures passes (rdl_tmem.c): a tile whose state, TMEM and load pattern a pass decoded before
 * is copied instead of decoded again. Safe to share between threads. */
typedef struct RdlTexCache RdlTexCache;
RdlTexCache *rdl_tex_cache_new(void);
void rdl_tex_cache_free(RdlTexCache *k);
void rdl_tex_cache_stats(const RdlTexCache *k, uint64_t *hits, uint64_t *misses);
uint64_t rdl_tex_cache_resets(const RdlTexCache *k);   /* the times a full arena started over */
void rdl_tex_cache_hold(RdlTexCache *k);      /* a frame shares the cache's texels until rdl_tex_cache_release */
void rdl_tex_cache_release(RdlTexCache *k);

/* Interpret one frame display list. Returns 0 on success (frame->stats.errors
 * may still be non-zero for recoverable problems); <0 on fatal error. */
int  rdl_run_frame(const RdlParams *p, RdlFrame *frame);
void rdl_frame_free(RdlFrame *frame);

/* OBHD scan (also used by rdl_run_frame when build_objects): every record of
 * the shape (NUL-terminated [A-Z0-9_]{2,15} name,
 * +0x20 LOD0 stream whose first opcode is a known F3DEX2 command, LOD records
 * of 16 B from +0x1C). Returns the number of records found. */
uint32_t rdl_scan_objects(RdlMemory *mem, RdlFrame *frame);

/* Locate the game's gfx OSTask pair (type 1, F3DEX2 ucode) in the memory.
 * out[i] = task address; data_ptr/data_size via rdl_task_dl(). Returns count. */
int  rdl_find_gfx_tasks(RdlMemory *mem, uint32_t out[4]);
void rdl_task_dl(RdlMemory *mem, uint32_t task, uint32_t *data_ptr, uint32_t *data_size,
                 uint32_t *ucode, uint32_t *ucode_data);

/* Draw-driver object map for the track scene (scene nodes + model
 * tables): every model record reachable from the scene nodes, all levels.
 * Uses the decompiled LOD select's data layout (game/track/track_render.h).
 * Writes up to `cap` entries, returns the count. */
uint32_t rdl_driver_track_objmap(RdlMemory *mem, RdlObjMapEntry *out, uint32_t cap);
/* The app passes the map made from its typed native state (rdl_live_track_objmap, rdl_live.h) as RdlParams.objmap. A tool that reads a
 * memory image gets the map of rdl_driver_track_objmap through this hook when it links rdl_driver_image.c and asks for build_objects bit 0
 * without an objmap; NULL otherwise (no driver map). */
extern uint32_t (*rdl_image_objmap)(RdlMemory *mem, RdlObjMapEntry *out, uint32_t cap);

/* Emission-time object identity. `dl` is the display list
 * the scene draw driver just emitted (big-endian Gfx words, `dl_bytes` long:
 * in production the bytes between the gfx cursor gfxp before and after
 * the per-view render_view loop). Every G_DL whose target is a level stream
 * of a scene node's model record becomes one entry (record = the record whose
 * level table holds it, lod = its index; first occurrence, source
 * RDL_OBJSRC_EMIT). Streams held by two different records are counted in
 * *ambiguous (0 on every capture so far) and attributed to the first. Pass
 * the result as RdlParams.objmap. Returns the entry count. */
uint32_t rdl_emit_objmap(RdlMemory *mem, const uint8_t *dl, uint32_t dl_bytes,
                         RdlObjMapEntry *out, uint32_t cap, uint32_t *ambiguous);

/* Host view parameters for game-side culling (widescreen).
 * The N64 game culls for a 4:3 view in two places: the RSP frustum (G_CULLDL
 * and triangle clip, handled here by RdlParams.clip_x_scale) and the CPU-side
 * per-road-stretch scenery mask (game/track
 * trk_scenery_cull(vp, eye, force_all)). Game-side culling ports read this
 * block; the default (aspect 4/3) reproduces the ROM exactly. */
typedef struct {
    float aspect;             /* output width/height; 4/3 = N64               */
    int   scenery_force_all;  /* pass as trk_scenery_cull force_all when the
                                 view is wider than 4:3 (scenery the stretch
                                 mask hides may be inside the wider frustum)   */
    float margin;             /* the view-side widening of the clip on both axes (the high-quality look's FOV kick and
                                 shake show past the game's frustum); 0 or 1 = none */
} RdlHostView;
const RdlHostView *rdl_host_view(void);
void rdl_set_host_view(const RdlHostView *v);
/* NEW (online): where the host view is kept, for the view regions (gcb_view_regions): each machine sets it from its own window and look,
 * whenever it draws, so snapshots leave it out and the state hash skips it */
void rdl_host_view_region(const void **p, size_t *n);
/* The scenery-mask call the scene walker port makes (rdl_hostcull.c):
 * trk_scenery_cull(vp, eye, force_all) with force_all from the host view
 * (wider than 4:3 and scenery_force_all). Needs game/track at link time.
 * Returns the ROM function's stretch ordinal. */
int rdl_host_scenery_cull(int vp, const float eye[3]);
/* Same, for a call site that passes the ROM's own force_all argument
 * (render_view passes 0): force_all = rom_force_all || host decision. */
int rdl_host_scenery_cull_rom(int vp, const float eye[3], int rom_force_all);
/* x clip scale for RdlParams.clip_x_scale from the host aspect and margin (>= 1). */
float rdl_host_clip_x_scale(void);
/* y clip scale for RdlParams.clip_y_scale from the host margin (>= 1). */
float rdl_host_clip_y_scale(void);

/* ---- draw-time HLE interpolation (rdl_blend.c) ----------
 * The app keeps the last two interpreted game frames A (older) and B (newer)
 * and draws B with its vertices re-transformed by a blend of the two frames'
 * matrices at the present time t in [0,1] (tick-accumulator fraction):
 *   - every transform state of B is matched to one of A by identity
 *     (object record / DL target + occurrence + ordinal, i.e. the same object
 *     instance across LOD switches), else by matrix-pool slot (offset of the
 *     modelview G_MTX source below the frame DL) when the two matrices are
 *     close; an identified instance whose occurrence moved (emission order
 *     changed) or snaps is re-paired with the nearest blendable instance of
 *     the same object; unmatched states (pop-in) draw B unblended;
 *   - modelview: decomposed to translation + rotation quaternion + scale,
 *     lerp / slerp; projection: camera (pmul) decomposed the same way, the
 *     loaded projection lerped element-wise;
 *   - no blend (B exact) for screen-space rects, orthographic (2D / HUD)
 *     states, states inside the game's HUD list (3D HUD icons), forced MVPs, and snaps: translation / eye jump > the threshold
 *     or rotation > the angle (teleport, respawn, camera cut);
 *   - t <= 0 transforms with A's own MVP (bit-identical to frame A for the
 *     same model vertex), t >= 1 copies B's vertices (bit-identical to B).
 * Reads only the two frame copies; never touches game memory. */
typedef struct RdlBlendFrame RdlBlendFrame;
typedef struct {
    float move_snap;          /* world units; 0 -> 250                             */
    float rot_snap_deg;       /* degrees;     0 -> 150                             */
    float slot_close;         /* slot-fallback acceptance distance; 0 -> 20        */
} RdlBlendParams;
typedef struct {
    uint32_t xforms;          /* B's transform states                              */
    uint32_t by_identity, by_slot, unmatched, snapped, screen2d, forced;
    uint32_t verts, verts_blended;
    uint32_t by_nearest;      /* re-paired with the nearest instance of the same object */
    uint32_t verts_rect, verts_unmatched, verts_snapped;   /* drawn as B (rdl_blend_verts) */
} RdlBlendStats;
/* Copy what blending needs out of an interpreted frame (verts, xforms,
 * per-vertex provenance, fb size, dl_start). The RdlFrame may be freed. */
RdlBlendFrame *rdl_blend_keep(const RdlFrame *f);
void     rdl_blend_free(RdlBlendFrame *b);
uint32_t rdl_blend_nverts(const RdlBlendFrame *b);
/* The blend copy as bytes, for a frame built in one module instance and drawn in another (same build): rdl_blend_pack returns the
 * bytes it needs and writes them when cap is enough; rdl_blend_unpack makes a copy of its own (NULL: not a whole packed copy). */
size_t   rdl_blend_pack(const RdlBlendFrame *b, uint8_t *out, size_t cap);
RdlBlendFrame *rdl_blend_unpack(const uint8_t *in, size_t len);
/* Match B's transform states against A's (stored in B; A must stay alive while
 * B blends against it). a == NULL clears the match. */
void     rdl_blend_match(const RdlBlendFrame *a, RdlBlendFrame *b, const RdlBlendParams *p, RdlBlendStats *st);
/* B's vertices at time t as packed RDLF vertex records (40 B each, layout of
 * rdl_pack.c), out must hold rdl_blend_nverts(b) * 40 bytes. */
void     rdl_blend_verts(const RdlBlendFrame *a, const RdlBlendFrame *b, float t, uint8_t *out, RdlBlendStats *st);
/* the largest t rdl_blend_verts takes: past 1 it extrapolates (B's transforms carried on away from A's), past this it draws B as built */
#define RDL_BLEND_T_MAX 3.0f
/* Why B's matched state i is drawn unblended (diagnostics): 0 blended, -1
 * unmatched, else one of: */
enum { RDL_SNAP_2D = 1, RDL_SNAP_FORCED, RDL_SNAP_PROJ_SHAPE, RDL_SNAP_MV_NOT_TRS, RDL_SNAP_MOVE, RDL_SNAP_ROT,
       RDL_SNAP_CAM_NOT_TRS, RDL_SNAP_CAM_CUT, RDL_SNAP_PROJ_JUMP };
int      rdl_blend_snap_reason(const RdlBlendFrame *a, const RdlBlendFrame *b, uint32_t i, const RdlBlendParams *p);
/* Index of the A state matched to B's state i (-1 none), and whether it snaps. */
int32_t  rdl_blend_matched(const RdlBlendFrame *b, uint32_t i, int *snap);
/* Endpoint proof on a matched pair (the blend self-test):
 *   t1_*: rdl_blend_verts(t = 1) vs `packed_b_verts` (the RDLF vertex section
 *         rdl_pack_frame wrote for B; NULL = B's own vertices): bytes differing;
 *   t0_*: rdl_blend_verts(t = 0) vs frame A, over every matched, unsnapped
 *         state pair whose vertex runs hold the same model vertices in the same
 *         order (same geometry drawn under both): vertices compared / not
 *         bit-identical in pos[4];
 *   mid_nonfinite: non-finite values at t = 0.5. */
typedef struct {
    uint32_t t1_bytes, t1_diff;
    uint32_t t0_pairs, t0_verts, t0_diff;
    uint32_t mid_verts, mid_nonfinite;
} RdlBlendCheck;
void     rdl_blend_selfcheck(const RdlBlendFrame *a, const RdlBlendFrame *b, const uint8_t *packed_b_verts, RdlBlendCheck *o);

/* Serialise a frame into one contiguous little-endian blob ("RDLF" v1, layout
 * in rdl_pack.c) that the Metal renderer reads directly
 * (RHLEPackedFrame). *out is malloc'd. Returns 0 on success. */
int  rdl_pack_frame(const RdlFrame *f, uint8_t **out, size_t *len);

/* Decode helpers shared with the tools. */
const char *rdl_op_name(uint8_t op);
/* Human-readable combiner "(a-b)*c+d" per cycle; buf >= 160 bytes. */
void rdl_combiner_str(uint32_t w0, uint32_t w1, char *buf, size_t n);
/* Blender cycle string from othermode L; buf >= 96 bytes. */
void rdl_blender_str(uint32_t om_l, char *buf, size_t n);

#ifdef __cplusplus
}
#endif
#endif
