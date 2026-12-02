/*
 * rdl_internal — interpreter state shared by the rdl_*.c files.
 *
 * Constants (geometry-mode bits, buffer sizes) and the interpreter context
 * RdlCtx. Not part of the public API; see rdl.h.
 *
 * ROM: none (C helper)
 */
#ifndef GC_RENDER_RDL_INTERNAL_H
#define GC_RENDER_RDL_INTERNAL_H

#include "rdl.h"

/* The interpreter reads the RSP's inputs: a display list is a byte command stream whose address words are the console's (segment 0 =
 * KSEG0, resolved to a physical page of the frame's store, rdl_mem.c). The draw records name the list, image and texture a draw came from by
 * that word in its KSEG0 form (the form the game's own pointers have, so the tools match them against object records): RDL_KSEG0 is that
 * segment bit, set on a physical offset. */
#define RDL_KSEG0      (1u << 31)

#define RDL_VBUF       64   /* F3DEX2 has 32; 64 gives headroom        */
#define RDL_MSTACK     32
#define RDL_CALLSTACK  32   /* F3DEX2 DL stack is 18 deep                     */
#define RDL_MAXLIGHTS  7
#define RDL_TMEM_LOADS 64

/* geometry mode bits (F3DEX2) */
#define RDL_G_ZBUFFER            0x00000001u
#define RDL_G_SHADE              0x00000004u
#define RDL_G_CULL_FRONT         0x00000200u
#define RDL_G_CULL_BACK          0x00000400u
#define RDL_G_FOG                0x00010000u
#define RDL_G_LIGHTING           0x00020000u
#define RDL_G_TEXTURE_GEN        0x00040000u
#define RDL_G_TEXTURE_GEN_LINEAR 0x00080000u
#define RDL_G_LOD                0x00100000u
#define RDL_G_SHADING_SMOOTH     0x00200000u
#define RDL_G_CLIPPING           0x00800000u

typedef struct {
    float clip[4], world[3], st[2];
    uint8_t rgba[4];
    uint8_t cc, valid;
    float model[3];     /* model-space position                          */
    int32_t xf;         /* RdlFrame.xforms index at load                   */
} RdlVtxSlot;

#define RDL_INST_HASH 4096   /* instance occurrence counters (power of 2)   */
#define RDL_TEX_SLOTS 1024   /* the frame texture index (power of 2)        */
#define RDL_TEX_MEMO 2048    /* the frame's tile memo (power of 2)          */

typedef struct {
    uint8_t fmt, siz, pal, cms, cmt, masks, maskt, shifts, shiftt;
    uint16_t line, tmem, uls, ult, lrs, lrt;
} RdlTileState;

typedef struct { float col[3], dir[3]; } RdlLight;

/* One TMEM load (for provenance: source address of the bytes a tile reads). */
typedef struct {
    uint32_t src;          /* N64 address of the first loaded byte        */
    uint16_t tmem_lo, tmem_hi; /* byte range in TMEM [lo, hi)              */
    uint8_t  siz, kind;    /* timg size; 0 block, 1 tile, 2 tlut           */
    uint16_t timg_w, dxt;
    uint16_t rows;         /* LOADTILE rows                                */
    uint32_t row_bytes;    /* LOADTILE bytes per row in the source image   */
    uint32_t serial;
} RdlLoad;

typedef struct RdlObjIndex RdlObjIndex;

/* the page the interpreter read last (rdl_r8/16/32): most reads land on the page of the read before */
typedef struct { uint32_t page_no_plus1; const uint8_t *page; } RdlPageCursor;

typedef struct RdlCtx {
    RdlMemory *mem;
    RdlPageCursor cursor;   /* reads only: the readers take a const RdlCtx and update it (rdl_interp.c page_at) */
    RdlFrame *f;
    int decode, no_culldl, touch, no_rice_crc;
    struct RdlTexCache *tex_cache;  /* RdlParams.tex_cache */   /* touch: a TMEM load takes the pages of its source (RdlParams.touch_sources) */
    uint32_t seg[16];
    /* RSP */
    float mv[4][4], proj[4][4], mvp[4][4];
    float stack[RDL_MSTACK][4][4];
    uint32_t stack_src[RDL_MSTACK];     /* mv_src per pushed matrix  */
    int sp, mvp_dirty;
    RdlVtxSlot vbuf[RDL_VBUF];
    uint32_t geom;
    float tex_sc, tex_tc;
    uint8_t tex_on, tex_tile, tex_level;
    int16_t vp_scale[4], vp_trans[4];
    RdlLight light[RDL_MAXLIGHTS + 1];
    float lookat[2][3];
    int nlights;
    float fog_mul, fog_ofs;
    uint32_t ret[RDL_CALLSTACK], call_target[RDL_CALLSTACK];
    int32_t  call_idx[RDL_CALLSTACK];   /* RdlFrame.calls index per stack level, -1 */
    float    clip_x;                    /* x clip-plane scale (widescreen), 1 = N64 */
    float    clip_y;                    /* y clip-plane scale (the look's FOV kick), 1 = N64 */
    int call_depth;
    uint32_t texprog;
    /* RDP */
    uint32_t om_h, om_l, comb_w0, comb_w1;
    uint8_t prim[4], env[4], fogc[4], blendc[4];
    uint32_t fill, key_r, key_gb;
    uint8_t prim_lod, prim_min;
    uint16_t prim_z, prim_dz;
    uint16_t scissor[4];
    int fb_h_set;
    uint32_t cimg, zimg; uint16_t cimg_w; uint8_t cimg_siz;
    uint32_t timg; uint16_t timg_w; uint8_t timg_fmt, timg_siz;
    RdlTileState tile[8];
    int rect_tile;
    uint8_t tmem[4096];
    uint32_t tmem_word_load[512];   /* serial of the load that last wrote each word (0 never) */
    uint64_t tmem_word_ident[512];  /* what the load that last wrote each word read: its command and the state it read (load_ident) */
    uint64_t load_ident;            /* the running load's: a load of the same ident in the same frame writes the same bytes */
    RdlLoad loads[RDL_TMEM_LOADS]; int nloads; uint32_t load_serial;
    int state_dirty;
    uint32_t tcache_sig[64][6]; int32_t tcache_idx[64]; int tcache_n, tcache_pos;
    int32_t tex_slot[RDL_TEX_SLOTS];   /* the frame's textures by key (open addressing): index + 1, 0 empty (rdl_tex_for_tile) */
    /* the frame's tiles by what their TMEM holds (rdl_tex_for_tile's memo, open addressing): the tile state and the loads' idents of
     * its words -> the frame's texture index, and the decode's errors to count again; key 0 empty */
    uint64_t memo_key[RDL_TEX_MEMO]; int32_t memo_idx[RDL_TEX_MEMO]; uint32_t memo_errors[RDL_TEX_MEMO]; uint32_t memo_n;
    RdlObjIndex *objidx;
    /* transform provenance */
    float pload[4][4], pmul[4][4];
    int pmul_n, forced_mvp, xf_dirty;
    int32_t xf_cur;
    uint32_t mv_src;
    uint32_t inst_key[RDL_CALLSTACK], inst_occ[RDL_CALLSTACK], inst_sub[RDL_CALLSTACK];
    uint32_t top_sub;
    uint32_t hud_lo, hud_hi;            /* physical, [lo, hi) */
    uint32_t occ_key[RDL_INST_HASH], occ_cnt[RDL_INST_HASH];
} RdlCtx;

uint8_t  rdl_r8 (const RdlCtx *c, uint32_t a);   /* game memory through c->mem, big-endian */
void     rdl_read(const RdlCtx *c, uint32_t a, uint8_t *dst, uint32_t n);   /* n bytes (n <= RDL_MEM_PAGE) */
uint16_t rdl_r16(const RdlCtx *c, uint32_t a);
uint32_t rdl_r32(const RdlCtx *c, uint32_t a);
uint32_t rdl_seg(const RdlCtx *c, uint32_t a);
void     rdl_error(RdlCtx *c, const char *fmt, uint32_t a, uint32_t b);

/* rdl_tmem.c */
void    rdl_tmem_loadblock(RdlCtx *c, uint32_t w0, uint32_t w1);
void    rdl_tmem_loadtile (RdlCtx *c, uint32_t w0, uint32_t w1);
void    rdl_tmem_loadtlut (RdlCtx *c, uint32_t w0, uint32_t w1);
int32_t rdl_tex_for_tile  (RdlCtx *c, int tile);

/* rdl_obj.c */
void rdl_object_index_build(RdlCtx *c);
void rdl_object_apply_map(RdlCtx *c, const RdlObjMapEntry *m, uint32_t n);
int  rdl_object_lookup(const RdlCtx *c, uint32_t stream, int32_t *obj, int32_t *lod);
void rdl_ctx_free(RdlCtx *c);

/* rdl_util.c */
int  rdl_combiner_uses_texel(uint32_t w0, uint32_t w1, uint32_t om_h, int texel);

#endif
