/*
 * rdl_interp — F3DEX2 (NoN.fifo 2.08) display-list interpreter producing a
 * normalized draw list; see rdl.h.
 *
 * Reads the display list from big-endian game memory (RdlMemory), executes the RSP
 * commands (matrices, vertex loads with lighting and fog, triangles, texture
 * and combiner state, rectangles) and records each draw with its transformed
 * vertices, RDP state, texture references and the object it came from.
 *
 * Conventions (F3DEX_GBI_2; N64 row-vector matrices):
 *   clip = v * MV * P ; MV/P are s15.16 Mtx (16 s16 int halves, 16 u16 fracs).
 *   Rush 2049 multiplies the camera into P (0xDA380007 loads P, 0xDA380005
 *   multiplies P), so MV maps model -> world and `world` = v * MV.
 *
 * ROM: none (C helper)
 */
#include "rdl_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- big-endian game memory access (rdl_mem.c) ------------------------- */

static inline uint32_t phys(uint32_t a) { return a & 0x00FFFFFFu; }

/* the page of physical address `a` through the context's cursor (NULL: reads as 0). Every RdlCtx is a writable object (a local or calloc),
 * so the readers' const context may update its cursor. */
static inline const uint8_t *page_at(const RdlCtx *c, uint32_t a)
{
    RdlPageCursor *k = (RdlPageCursor *)&c->cursor;
    uint32_t pn = a / RDL_MEM_PAGE;
    if (k->page_no_plus1 != pn + 1) {
        k->page = rdl_mem_page(c->mem, a);
        k->page_no_plus1 = k->page ? pn + 1 : 0;
    }
    return k->page;
}

uint8_t rdl_r8(const RdlCtx *c, uint32_t a)
{
    a = phys(a);
    const uint8_t *p = page_at(c, a);
    return p ? p[a % RDL_MEM_PAGE] : 0;
}
uint16_t rdl_r16(const RdlCtx *c, uint32_t a)
{
    a = phys(a);
    const uint8_t *p = page_at(c, a);
    if (p && a % RDL_MEM_PAGE <= RDL_MEM_PAGE - 2) { p += a % RDL_MEM_PAGE; return (uint16_t)((p[0] << 8) | p[1]); }
    return rdl_mem_r16(c->mem, a);
}
uint32_t rdl_r32(const RdlCtx *c, uint32_t a)
{
    a = phys(a);
    const uint8_t *p = page_at(c, a);
    if (p && a % RDL_MEM_PAGE <= RDL_MEM_PAGE - 4) {
        p += a % RDL_MEM_PAGE;
        return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    }
    return rdl_mem_r32(c->mem, a);
}
/* n bytes from a; the bytes of a page that reads as 0 are 0 */
void rdl_read(const RdlCtx *c, uint32_t a, uint8_t *dst, uint32_t n)
{
    a = phys(a);
    const uint8_t *p = page_at(c, a);
    if (p && a % RDL_MEM_PAGE <= RDL_MEM_PAGE - n) { memcpy(dst, p + a % RDL_MEM_PAGE, n); return; }
    for (uint32_t k = 0; k < n; k++) dst[k] = rdl_r8(c, a + k);
}

void rdl_error(RdlCtx *c, const char *fmt, uint32_t a, uint32_t b)
{
    c->f->stats.errors++;
    if (!c->f->stats.first_error[0])
        snprintf(c->f->stats.first_error, sizeof c->f->stats.first_error, fmt, a, b);
}

/* F3DEX2 segment resolution: seg[(a>>24)&15] + (a & 0xFFFFFF). KSEG0
 * pointers (0x80xxxxxx) land in segment 0 (= 0). */
uint32_t rdl_seg(const RdlCtx *c, uint32_t a)
{
    return (c->seg[(a >> 24) & 15] + (a & 0x00FFFFFFu)) & 0x00FFFFFFu;
}

/* ---- matrices ----------------------------------------------------------- */

static void mtx_read(const RdlCtx *c, uint32_t a, float m[4][4])
{
    for (int i = 0; i < 16; i++) {
        int16_t hi = (int16_t)rdl_r16(c, a + 2 * i);
        uint16_t lo = rdl_r16(c, a + 32 + 2 * i);
        int32_t v = (int32_t)(((uint32_t)(uint16_t)hi << 16) | lo);
        m[i >> 2][i & 3] = (float)v / 65536.0f;
    }
}
static void mtx_mul(float out[4][4], float a[4][4], float b[4][4])
{
    float r[4][4];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + a[i][3] * b[3][j];
    memcpy(out, r, sizeof r);
}
static void mvp_update(RdlCtx *c) { mtx_mul(c->mvp, c->mv, c->proj); c->mvp_dirty = 0; }

/* ---- draw batching ------------------------------------------------------ */

static void *grow(void *p, uint32_t *cap, uint32_t need, size_t elt)
{
    if (need <= *cap) return p;
    uint32_t n = *cap ? *cap : 256;
    while (n < need) n *= 2;
    void *q = realloc(p, n * elt);
    if (!q) return NULL;
    *cap = n;
    return q;
}

static RdlVertex *push_verts(RdlCtx *c, uint32_t n)
{
    RdlFrame *f = c->f;
    RdlVertex *v = grow(f->verts, &f->cap_verts, f->nverts + n, sizeof *v);
    if (!v) return NULL;
    f->verts = v;
    /* per-vertex transform provenance, parallel arrays */
    if (f->nverts + n > f->cap_vaux) {
        uint32_t cap = f->cap_verts;
        float (*m)[3] = realloc(f->vmodel, cap * sizeof *m);
        if (!m) return NULL;
        f->vmodel = m;
        int32_t *x = realloc(f->vxf, cap * sizeof *x);
        if (!x) return NULL;
        f->vxf = x;
        f->cap_vaux = cap;
    }
    RdlVertex *out = &f->verts[f->nverts];
    f->nverts += n;
    return out;
}

/* The innermost active object call (G_DL into an identified object stream). */
static void current_object(RdlCtx *c, uint32_t *obj, int32_t *idx, int32_t *lod, int32_t *call)
{
    *obj = 0; *idx = -1; *lod = -1; *call = -1;
    for (int i = c->call_depth - 1; i >= 0; i--) {
        int32_t ci = c->call_idx[i];
        if (ci >= 0) {
            const RdlObjCall *oc = &c->f->calls[ci];
            *obj = oc->stream; *idx = oc->object_idx; *lod = oc->lod; *call = ci;
            return;
        }
    }
}

/* Record an object call with the RSP state a GLB substitute needs. */
static int32_t new_call(RdlCtx *c, uint32_t tgt, int32_t oi, int32_t ol, uint32_t at)
{
    RdlFrame *f = c->f;
    RdlObjCall *q = grow(f->calls, &f->cap_calls, f->ncalls + 1, sizeof *q);
    if (!q) return -1;
    f->calls = q;
    RdlObjCall *oc = &f->calls[f->ncalls];
    memset(oc, 0, sizeof *oc);
    oc->object_idx = oi; oc->lod = ol;
    oc->stream = tgt | RDL_KSEG0; oc->dl_addr = at | RDL_KSEG0;
    oc->first_draw = f->ndraws; oc->ndraws = 0;
    memcpy(oc->mv, c->mv, sizeof oc->mv);
    memcpy(oc->proj, c->proj, sizeof oc->proj);
    memcpy(oc->vp_scale, c->vp_scale, sizeof oc->vp_scale);
    memcpy(oc->vp_trans, c->vp_trans, sizeof oc->vp_trans);
    oc->fog_mul = c->fog_mul; oc->fog_ofs = c->fog_ofs;
    oc->geom = c->geom;
    oc->nlights = (uint8_t)(c->nlights > 2 ? 2 : c->nlights);
    for (int l = 0; l < oc->nlights; l++) {
        memcpy(oc->light_col[l], c->light[l].col, sizeof oc->light_col[l]);
        memcpy(oc->light_dir[l], c->light[l].dir, sizeof oc->light_dir[l]);
    }
    memcpy(oc->light_col[oc->nlights], c->light[c->nlights].col, sizeof oc->light_col[0]);   /* ambient */
    memcpy(oc->lookat, c->lookat, sizeof oc->lookat);
    for (int k = 0; k < 3; k++)   /* TLUT entry i at 0x800 + 8 i */
        oc->paint_color[k] = (uint16_t)(c->tmem[0x800 + 8 * 32 * (k + 1)] << 8 | c->tmem[0x800 + 8 * 32 * (k + 1) + 1]);
    c->state_dirty = 1;           /* draws never straddle a call edge */
    return (int32_t)f->ncalls++;
}

/* Start a new draw if state changed (or kind changed). */
static RdlDraw *batch(RdlCtx *c, int kind, uint32_t at)
{
    RdlFrame *f = c->f;
    uint32_t obj; int32_t oidx, lod, call;
    current_object(c, &obj, &oidx, &lod, &call);
    if (!c->state_dirty && f->ndraws && f->draws[f->ndraws - 1].kind == kind &&
        f->draws[f->ndraws - 1].call == call && kind == RDL_KIND_TRIS)
        return &f->draws[f->ndraws - 1];
    RdlDraw *d = grow(f->draws, &f->cap_draws, f->ndraws + 1, sizeof *d);
    if (!d) return NULL;
    f->draws = d;
    d = &f->draws[f->ndraws++];
    memset(d, 0, sizeof *d);
    d->kind = kind;
    d->first_vertex = f->nverts;
    d->dl_addr = at | RDL_KSEG0;
    d->geom = c->geom;
    d->tex_on = c->tex_on; d->tex_tile = c->tex_tile; d->tex_level = c->tex_level;
    d->tex_scale[0] = c->tex_sc; d->tex_scale[1] = c->tex_tc;
    d->om_h = c->om_h; d->om_l = c->om_l;
    d->comb_w0 = c->comb_w0; d->comb_w1 = c->comb_w1;
    memcpy(d->prim, c->prim, 4); memcpy(d->env, c->env, 4);
    memcpy(d->fogc, c->fogc, 4); memcpy(d->blend, c->blendc, 4);
    d->fill = c->fill; d->prim_lod = c->prim_lod; d->prim_min = c->prim_min;
    d->prim_z = c->prim_z; d->prim_dz = c->prim_dz;
    memcpy(d->scissor, c->scissor, sizeof d->scissor);
    d->cimg = c->cimg | RDL_KSEG0; d->zimg = c->zimg | RDL_KSEG0; d->cimg_w = c->cimg_w;
    d->texprog = c->texprog ? c->texprog | RDL_KSEG0 : 0;
    d->object = obj; d->object_idx = oidx; d->lod = lod; d->call = call;
    if (oidx >= 0) f->objects[oidx].draws++;
    if (call >= 0) {
        RdlObjCall *oc = &f->calls[call];
        if (!oc->ndraws) oc->first_draw = f->ndraws - 1;
        oc->ndraws = f->ndraws - oc->first_draw;
    }
    /* textures: the tiles the draw samples. Rects use their own tile.
     * Two-cycle + G_TL_LOD (om_h bit 16): mip chain tile..tile+level
     * (G_TEXTURE level field = levels - 1); otherwise TEXEL0/TEXEL1. */
    int t0 = kind == RDL_KIND_TEXRECT ? c->rect_tile : c->tex_tile;
    int texturing = kind == RDL_KIND_TEXRECT ||
                    (kind == RDL_KIND_TRIS && c->tex_on);
    int lodmode = kind == RDL_KIND_TRIS && ((c->om_h >> 20) & 3) == 1 && (c->om_h & 0x10000);
    int nt = lodmode ? c->tex_level + 1 : 2;
    if (nt < 2) nt = 2;
    if (nt > 8) nt = 8;
    d->ntiles = (uint8_t)nt;
    for (int k = 0; k < 8; k++) d->tex[k] = -1;
    for (int k = 0; k < nt; k++) {
        const RdlTileState *ts = &c->tile[(t0 + k) & 7];
        RdlTile *o = &d->tile[k];
        o->fmt = ts->fmt; o->siz = ts->siz; o->pal = ts->pal; o->cms = ts->cms; o->cmt = ts->cmt;
        o->masks = ts->masks; o->maskt = ts->maskt; o->shifts = ts->shifts; o->shiftt = ts->shiftt;
        o->line = ts->line; o->tmem = ts->tmem; o->uls = ts->uls; o->ult = ts->ult;
        o->lrs = ts->lrs; o->lrt = ts->lrt;
        int need = lodmode ? rdl_combiner_uses_texel(c->comb_w0, c->comb_w1, c->om_h, 0) ||
                              rdl_combiner_uses_texel(c->comb_w0, c->comb_w1, c->om_h, 1)
                           : rdl_combiner_uses_texel(c->comb_w0, c->comb_w1, c->om_h, k);
        if (texturing && need)
            d->tex[k] = c->decode ? rdl_tex_for_tile(c, (t0 + k) & 7) : -1;
    }
    c->state_dirty = 0;
    return d;
}

/* ---- vertex processing --------------------------------------------------- */

static uint8_t clamp8f(float v) { return v <= 0.f ? 0 : v >= 255.f ? 255 : (uint8_t)(v + 0.5f); }

static void fb_pos(const RdlCtx *c, const float clip[4], float out[4])
{
    /* screen x = vt_x + ndc_x*vs_x ; screen y = vt_y - ndc_y*vs_y (pixels).
     * fb NDC (y up): X = 2 xs/W - 1 ; Y = 1 - 2 ys/H. Linear in clip, so: */
    float W = c->f->fb_w ? c->f->fb_w : 320.f, H = c->f->fb_h ? c->f->fb_h : 240.f;
    float vsx = c->vp_scale[0] / 4.f, vsy = c->vp_scale[1] / 4.f;
    float vtx = c->vp_trans[0] / 4.f, vty = c->vp_trans[1] / 4.f;
    float x = clip[0], y = clip[1], z = clip[2], w = clip[3];
    out[0] = (2.f * vsx / W) * x + (2.f * vtx / W - 1.f) * w;
    out[1] = (2.f * vsy / H) * y + (1.f - 2.f * vty / H) * w;
    out[2] = 0.5f * (z + w);
    out[3] = w;
}

/* Instance identity of the innermost DL call. */
static void inst_enter(RdlCtx *c, int depth, uint32_t key)
{
    uint32_t h = (key * 2654435761u) >> 20 & (RDL_INST_HASH - 1);
    for (uint32_t k = 0; k < RDL_INST_HASH; k++, h = (h + 1) & (RDL_INST_HASH - 1)) {
        if (c->occ_cnt[h] == 0 || c->occ_key[h] == key) {
            c->occ_key[h] = key;
            c->inst_key[depth] = key;
            c->inst_occ[depth] = c->occ_cnt[h]++;
            c->inst_sub[depth] = 0;
            break;
        }
    }
    c->xf_dirty = 1;
}

/* A new transform-state record when matrices / viewport / instance changed. */
static void xform_snapshot(RdlCtx *c)
{
    RdlFrame *f = c->f;
    RdlXform *x = grow(f->xforms, &f->cap_xforms, f->nxforms + 1, sizeof *x);
    if (!x) { c->xf_cur = -1; return; }
    f->xforms = x;
    x = &f->xforms[f->nxforms];
    memset(x, 0, sizeof *x);
    memcpy(x->mv, c->mv, sizeof x->mv);
    memcpy(x->proj, c->proj, sizeof x->proj);
    memcpy(x->mvp, c->mvp, sizeof x->mvp);
    memcpy(x->pload, c->pload, sizeof x->pload);
    memcpy(x->pmul, c->pmul, sizeof x->pmul);
    memcpy(x->vp_scale, c->vp_scale, sizeof x->vp_scale);
    memcpy(x->vp_trans, c->vp_trans, sizeof x->vp_trans);
    x->mv_src = c->mv_src;
    x->pmul_n = (uint8_t)(c->pmul_n > 255 ? 255 : c->pmul_n);
    x->forced_mvp = (uint8_t)c->forced_mvp;
    /* no perspective divide: w column of the loaded projection = (0,0,0,1) */
    x->ortho = c->pload[0][3] == 0.f && c->pload[1][3] == 0.f && c->pload[2][3] == 0.f && c->pload[3][3] != 0.f;
    for (int k = 0; k < c->call_depth && c->hud_hi > c->hud_lo; k++)
        if (c->call_target[k] >= c->hud_lo && c->call_target[k] < c->hud_hi) { x->hud = 1; break; }
    int d = c->call_depth - 1;
    if (d >= 0) { x->key_obj = c->inst_key[d]; x->key_occ = c->inst_occ[d]; x->key_sub = c->inst_sub[d]++; }
    else        { x->key_obj = 0; x->key_occ = 0; x->key_sub = c->top_sub++; }
    uint32_t o; int32_t oi, lod, call;
    current_object(c, &o, &oi, &lod, &call);
    x->call = call;
    c->xf_cur = (int32_t)f->nxforms++;
    c->xf_dirty = 0;
}

static void load_vertices(RdlCtx *c, uint32_t addr, int n, int v0)
{
    if (c->mvp_dirty) mvp_update(c);
    if (c->xf_dirty || c->xf_cur < 0) xform_snapshot(c);
    for (int i = 0; i < n; i++) {
        int slot = v0 + i;
        if (slot < 0 || slot >= RDL_VBUF) { rdl_error(c, "G_VTX slot %u out of range at %08x", slot, addr); return; }
        uint32_t a = addr + 16u * i;
        RdlVtxSlot *s = &c->vbuf[slot];
        float x = (int16_t)rdl_r16(c, a), y = (int16_t)rdl_r16(c, a + 2), z = (int16_t)rdl_r16(c, a + 4);
        float sc = (int16_t)rdl_r16(c, a + 8), tc = (int16_t)rdl_r16(c, a + 10);
        uint8_t r = rdl_r8(c, a + 12), g = rdl_r8(c, a + 13), b = rdl_r8(c, a + 14), al = rdl_r8(c, a + 15);
        float in[4] = { x, y, z, 1.f };
        s->model[0] = x; s->model[1] = y; s->model[2] = z;
        s->xf = c->xf_cur;
        for (int j = 0; j < 4; j++) {
            s->clip[j] = in[0] * c->mvp[0][j] + in[1] * c->mvp[1][j] + in[2] * c->mvp[2][j] + c->mvp[3][j];
            if (j < 3) s->world[j] = in[0] * c->mv[0][j] + in[1] * c->mv[1][j] + in[2] * c->mv[2][j] + c->mv[3][j];
        }
        /* colour / lighting */
        if (c->geom & RDL_G_LIGHTING) {
            float n[3] = { (int8_t)r, (int8_t)g, (int8_t)b }, nw[3];
            for (int j = 0; j < 3; j++) nw[j] = n[0] * c->mv[0][j] + n[1] * c->mv[1][j] + n[2] * c->mv[2][j];
            float len = sqrtf(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
            if (len > 0) { nw[0] /= len; nw[1] /= len; nw[2] /= len; }
            float col[3];
            for (int j = 0; j < 3; j++) col[j] = c->light[c->nlights].col[j];   /* ambient */
            for (int l = 0; l < c->nlights; l++) {
                float d = nw[0] * c->light[l].dir[0] + nw[1] * c->light[l].dir[1] + nw[2] * c->light[l].dir[2];
                if (d > 0) for (int j = 0; j < 3; j++) col[j] += d * c->light[l].col[j];
            }
            s->rgba[0] = clamp8f(col[0]); s->rgba[1] = clamp8f(col[1]); s->rgba[2] = clamp8f(col[2]);
            s->rgba[3] = al;
            if (c->geom & RDL_G_TEXTURE_GEN) {
                float lx = nw[0] * c->lookat[0][0] + nw[1] * c->lookat[0][1] + nw[2] * c->lookat[0][2];
                float ly = nw[0] * c->lookat[1][0] + nw[1] * c->lookat[1][1] + nw[2] * c->lookat[1][2];
                /* s10.5 before the G_TEXTURE scale. Calibrated on the libultra
                 * convention gSPTexture((w-1)<<6) for a w-texel sphere map:
                 * n.x in [-1,1] spans (scale/64) texels, i.e. s10.5 =
                 * (n.x+1) * 2^14 * scale/2^16 / ... -> (n.x+1)*16384. Checked
                 * visually on the CARnSHEEN layers (boot_8s pair). */
                if (c->geom & RDL_G_TEXTURE_GEN_LINEAR) {
                    sc = acosf(-lx) * 325.94931f * 32.f; tc = acosf(-ly) * 325.94931f * 32.f;
                } else {
                    sc = (lx + 1.f) * 16384.f; tc = (ly + 1.f) * 16384.f;
                }
            }
        } else {
            s->rgba[0] = r; s->rgba[1] = g; s->rgba[2] = b; s->rgba[3] = al;
        }
        /* fog: shade alpha <- clamp(z/w * fm + fo) */
        if ((c->geom & RDL_G_FOG) && s->clip[3] != 0.f) {
            float w = s->clip[3];
            float zw = s->clip[2] / w;
            if (w < 0) zw = -zw; /* behind the eye: ucode uses |w| */
            float fa = zw * c->fog_mul + c->fog_ofs;
            s->rgba[3] = clamp8f(fa);
        }
        /* texture coords: s10.5 * scale(0.16) -> texels */
        s->st[0] = sc * c->tex_sc / 32.f;
        s->st[1] = tc * c->tex_tc / 32.f;
        /* clip codes for CULLDL */
        float w = s->clip[3];
        s->cc = 0;
        if (s->clip[0] < -w * c->clip_x) s->cc |= 1;   /* clip_x > 1: widescreen */
        if (s->clip[0] > w * c->clip_x)  s->cc |= 2;
        if (s->clip[1] < -w * c->clip_y) s->cc |= 4;   /* clip_y > 1: the look's FOV kick */
        if (s->clip[1] > w * c->clip_y)  s->cc |= 8;
        if (s->clip[2] < -w) s->cc |= 16;   /* near */
        if (s->clip[2] > w)  s->cc |= 32;   /* far  */
        s->valid = 1;
        c->f->stats.vtx_loaded++;
    }
}

static void emit_tri(RdlCtx *c, int i0, int i1, int i2, uint32_t at)
{
    c->f->stats.tris_in++;
    if (i0 >= RDL_VBUF || i1 >= RDL_VBUF || i2 >= RDL_VBUF ||
        !c->vbuf[i0].valid || !c->vbuf[i1].valid || !c->vbuf[i2].valid) {
        rdl_error(c, "triangle references unloaded vertex at %08x (%u)", at, (uint32_t)i0);
        return;
    }
    const RdlVtxSlot *v[3] = { &c->vbuf[i0], &c->vbuf[i1], &c->vbuf[i2] };
    /* fully outside one frustum plane -> drop (the ucode clips these away) */
    /* F3DEX2.NoN = "no near clipping": the near plane (cc 16) neither clips
     * nor rejects (HUD 3D icons sit in front of it: stunt_a coins, z/w = -24);
     * the RDP clamps their depth (renderer: depth clip mode clamp). */
    if (v[0]->cc & v[1]->cc & v[2]->cc & 0x2F) { c->f->stats.tris_offscreen++; return; }
    /* face culling on the screen-space winding (only when all w > 0) */
    uint32_t cull = c->geom & (RDL_G_CULL_FRONT | RDL_G_CULL_BACK);
    if (cull && v[0]->clip[3] > 0 && v[1]->clip[3] > 0 && v[2]->clip[3] > 0) {
        float sx[3], sy[3];
        for (int k = 0; k < 3; k++) {
            sx[k] = v[k]->clip[0] / v[k]->clip[3];
            sy[k] = v[k]->clip[1] / v[k]->clip[3];
        }
        float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
        /* N64: y-up NDC, front = counter-clockwise (positive area). */
        if (((cull & RDL_G_CULL_BACK) && area < 0) || ((cull & RDL_G_CULL_FRONT) && area > 0) ||
            area == 0) {
            c->f->stats.tris_culled_face++;
            return;
        }
    }
    RdlDraw *d = batch(c, RDL_KIND_TRIS, at);
    RdlVertex *o = push_verts(c, 3);
    if (!d || !o) { rdl_error(c, "out of memory at %08x", at, 0); return; }
    uint32_t base = c->f->nverts - 3;
    for (int k = 0; k < 3; k++) {
        memcpy(c->f->vmodel[base + k], v[k]->model, sizeof v[k]->model);
        c->f->vxf[base + k] = v[k]->xf;
        memcpy(o[k].clip, v[k]->clip, sizeof o[k].clip);
        fb_pos(c, v[k]->clip, o[k].pos);
        memcpy(o[k].world, v[k]->world, sizeof o[k].world);
        o[k].st[0] = v[k]->st[0]; o[k].st[1] = v[k]->st[1];
        memcpy(o[k].rgba, v[k]->rgba, 4);
    }
    d->nverts += 3;
}

/* Screen-space rectangle (TEXRECT / FILLRECT) as two triangles. Coordinates
 * in framebuffer pixels; st per corner in texels. */
static void emit_rect(RdlCtx *c, int kind, float x0, float y0, float x1, float y1,
                      float s0, float t0, float s1, float t1, int flip, uint32_t at)
{
    RdlDraw *d = batch(c, kind, at);
    RdlVertex *o = push_verts(c, 6);
    if (!d || !o) { rdl_error(c, "out of memory at %08x", at, 0); return; }
    float W = c->f->fb_w ? c->f->fb_w : 320.f, H = c->f->fb_h ? c->f->fb_h : 240.f;
    float xs[4] = { x0, x1, x1, x0 }, ys[4] = { y0, y0, y1, y1 };
    float ss[4], ts[4];
    if (!flip) { ss[0] = s0; ss[1] = s1; ss[2] = s1; ss[3] = s0; ts[0] = t0; ts[1] = t0; ts[2] = t1; ts[3] = t1; }
    else       { ss[0] = s0; ss[1] = s0; ss[2] = s1; ss[3] = s1; ts[0] = t0; ts[1] = t1; ts[2] = t1; ts[3] = t0; }
    static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
    float z = (c->om_l & 4) ? (float)c->prim_z / 32767.f : 0.f;   /* G_ZS_PRIM */
    uint32_t base = c->f->nverts - 6;
    for (int k = 0; k < 6; k++) {
        int i = idx[k];
        RdlVertex *v = &o[k];
        c->f->vmodel[base + k][0] = c->f->vmodel[base + k][1] = c->f->vmodel[base + k][2] = 0.f;
        c->f->vxf[base + k] = -1;   /* screen space: never blended */
        memset(v, 0, sizeof *v);
        v->pos[0] = 2.f * xs[i] / W - 1.f;
        v->pos[1] = 1.f - 2.f * ys[i] / H;
        v->pos[2] = z;
        v->pos[3] = 1.f;
        memcpy(v->clip, v->pos, sizeof v->clip);
        v->world[0] = xs[i]; v->world[1] = ys[i]; v->world[2] = 0;
        v->st[0] = ss[i]; v->st[1] = ts[i];
        v->rgba[0] = v->rgba[1] = v->rgba[2] = v->rgba[3] = 255;
    }
    d->nverts += 6;
}

/* ---- command loop --------------------------------------------------------- */

static void othermode(RdlCtx *c, int high, uint32_t w0, uint32_t w1)
{
    uint32_t len = (w0 & 0xFF) + 1, sft = 32 - ((w0 >> 8) & 0xFF) - len;
    uint32_t mask = (len >= 32 ? 0xFFFFFFFFu : (1u << len) - 1u) << sft;
    if (high) c->om_h = (c->om_h & ~mask) | (w1 & mask);
    else      c->om_l = (c->om_l & ~mask) | (w1 & mask);
    c->state_dirty = 1;
}

static void movemem(RdlCtx *c, uint32_t w0, uint32_t w1)
{
    uint32_t idx = w0 & 0xFF, ofs = ((w0 >> 8) & 0xFF) * 8, len = ((w0 >> 19) & 0x1F) * 8 + 8;
    uint32_t a = rdl_seg(c, w1);
    (void)len;
    switch (idx) {
    case 8: /* G_MV_VIEWPORT */
        for (int i = 0; i < 4; i++) {
            c->vp_scale[i] = (int16_t)rdl_r16(c, a + 2 * i);
            c->vp_trans[i] = (int16_t)rdl_r16(c, a + 8 + 2 * i);
        }
        memcpy(c->f->vp_scale, c->vp_scale, sizeof c->vp_scale);
        memcpy(c->f->vp_trans, c->vp_trans, sizeof c->vp_trans);
        c->xf_dirty = 1;
        break;
    case 10: { /* G_MV_LIGHT: ofs 0 lookatX, 24 lookatY, (n+2)*24 light n */
        int n = (int)(ofs / 24);
        float col[3] = { rdl_r8(c, a), rdl_r8(c, a + 1), rdl_r8(c, a + 2) };
        float dir[3] = { (int8_t)rdl_r8(c, a + 8), (int8_t)rdl_r8(c, a + 9), (int8_t)rdl_r8(c, a + 10) };
        float len2 = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (len2 > 0) { dir[0] /= len2; dir[1] /= len2; dir[2] /= len2; }
        if (n < 2) { memcpy(c->lookat[n], dir, sizeof dir); }
        else if (n - 2 < RDL_MAXLIGHTS + 1) {
            memcpy(c->light[n - 2].col, col, sizeof col);
            memcpy(c->light[n - 2].dir, dir, sizeof dir);
        }
        break; }
    case 14: /* G_MV_MATRIX (force MVP) */
        mtx_read(c, a, c->mvp);
        c->mvp_dirty = 0;
        c->forced_mvp = 1; c->xf_dirty = 1;
        break;
    default:
        rdl_error(c, "G_MOVEMEM index %u unhandled (w1 %08x)", idx, w1);
    }
}

static void moveword(RdlCtx *c, uint32_t w0, uint32_t w1)
{
    uint32_t index = (w0 >> 16) & 0xFF, offset = w0 & 0xFFFF;
    switch (index) {
    case 6: /* G_MW_SEGMENT */
        c->seg[(offset >> 2) & 15] = w1 & 0x00FFFFFFu;
        break;
    case 2: /* G_MW_NUMLIGHT: w1 = n * 24 */
        c->nlights = (int)(w1 / 24);
        if (c->nlights > RDL_MAXLIGHTS) c->nlights = RDL_MAXLIGHTS;
        break;
    case 8: /* G_MW_FOG: mul (hi s16), ofs (lo s16) */
        c->fog_mul = (int16_t)(w1 >> 16);
        c->fog_ofs = (int16_t)(w1 & 0xFFFF);
        break;
    case 10: { /* G_MW_LIGHTCOL */
        int n = (int)(offset / 24);
        if (n < RDL_MAXLIGHTS + 1 && offset % 24 == 0) {
            c->light[n].col[0] = (w1 >> 24) & 0xFF; c->light[n].col[1] = (w1 >> 16) & 0xFF;
            c->light[n].col[2] = (w1 >> 8) & 0xFF;
        }
        break; }
    case 4:  /* G_MW_CLIP */
    case 14: /* G_MW_PERSPNORM */
        break;
    default:
        rdl_error(c, "G_MOVEWORD index %u unhandled (w1 %08x)", index, w1);
    }
}

static void set_tile(RdlCtx *c, uint32_t w0, uint32_t w1)
{
    RdlTileState *t = &c->tile[(w1 >> 24) & 7];
    t->fmt = (w0 >> 21) & 7; t->siz = (w0 >> 19) & 3;
    t->line = (w0 >> 9) & 0x1FF; t->tmem = w0 & 0x1FF;
    t->pal = (w1 >> 20) & 0xF; t->cmt = (w1 >> 18) & 3; t->maskt = (w1 >> 14) & 0xF;
    t->shiftt = (w1 >> 10) & 0xF; t->cms = (w1 >> 8) & 3; t->masks = (w1 >> 4) & 0xF;
    t->shifts = w1 & 0xF;
    c->state_dirty = 1;
}

/* G_ENDDL (and a culled list): returns to the caller's list; 1 when the frame's top-level list ends */
static int dl_return(RdlCtx *c, uint32_t *pc)
{
    if (c->call_depth == 0)
        return 1;
    c->call_depth--;
    c->xf_dirty = 1;   /* back in the parent instance */
    *pc = c->ret[c->call_depth];
    if (c->call_idx[c->call_depth] >= 0)
        c->state_dirty = 1;   /* call edge */
    c->call_idx[c->call_depth] = -1;
    return 0;
}

uint32_t (*rdl_image_objmap)(RdlMemory *mem, RdlObjMapEntry *out, uint32_t cap);

int rdl_run_frame(const RdlParams *p, RdlFrame *f)
{
    RdlCtx *c = calloc(1, sizeof *c);
    if (!c) return -1;
    memset(f, 0, sizeof *f);
    c->mem = p->mem; c->f = f;
    c->decode = p->decode_textures;
    c->tex_cache = p->tex_cache;
    if (c->tex_cache && c->decode) { rdl_tex_cache_hold(c->tex_cache); f->tex_cache_hold = c->tex_cache; }
    c->touch = p->touch_sources;
    c->no_culldl = p->no_culldl;
    c->no_rice_crc = p->no_rice_crc;
    c->clip_x = p->clip_x_scale > 1.0f ? p->clip_x_scale : 1.0f;
    c->clip_y = p->clip_y_scale > 1.0f ? p->clip_y_scale : 1.0f;
    for (int i = 0; i < RDL_CALLSTACK; i++) c->call_idx[i] = -1;
    f->dl_start = p->dl_start | RDL_KSEG0;
    f->fb_w = 320; f->fb_h = 240;
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) c->mv[i][j] = c->proj[i][j] = c->pload[i][j] = c->pmul[i][j] = i == j;
    c->mvp_dirty = 1;
    c->xf_cur = -1; c->xf_dirty = 1;
    if (p->hud_hi > p->hud_lo) { c->hud_lo = phys(p->hud_lo); c->hud_hi = phys(p->hud_lo) + (p->hud_hi - p->hud_lo); }
    c->tex_sc = c->tex_tc = 1.f;
    c->vp_scale[0] = 160 * 4; c->vp_scale[1] = 120 * 4; c->vp_trans[0] = 160 * 4; c->vp_trans[1] = 120 * 4;
    c->state_dirty = 1;
    /* object identity: caller map, else the track-scene draw
     * driver tables of the tool's image (rdl_image_objmap); the OBHD scan only on request (build_objects & 2) */
    if ((p->build_objects & 2) && !(p->objmap && p->no_scan)) rdl_scan_objects(p->mem, f);
    if (p->objmap && p->nobjmap) rdl_object_apply_map(c, p->objmap, p->nobjmap);
    else if ((p->build_objects & 1) && rdl_image_objmap) {   /* tools: the map of a recorded image */
        RdlObjMapEntry *m = malloc(8192 * sizeof *m);
        if (m) {
            uint32_t n = rdl_image_objmap(p->mem, m, 8192);
            rdl_object_apply_map(c, m, n);
            free(m);
        }
    }
    rdl_object_index_build(c);

    uint32_t pc = phys(p->dl_start);
    uint32_t maxc = p->max_cmds ? p->max_cmds : 2000000u;
    uint32_t rdphalf1 = 0, rdphalf2 = 0;
    int texrect_pending = 0;   /* 0 none; collecting E1/F1 after E4/E5 */
    uint32_t tr_w0 = 0, tr_w1 = 0;
    uint32_t tr_half[2] = { 0, 0 };
    int tr_flip = 0, tr_n = 0;

    int finished = 0;   /* the frame list returned from its top level */
    for (uint32_t n = 0; n < maxc && !finished; n++) {
        uint32_t w0 = rdl_r32(c, pc), w1 = rdl_r32(c, pc + 4);
        uint8_t op = (uint8_t)(w0 >> 24);
        uint32_t at = pc;
        f->stats.op_count[op]++;
        f->stats.cmds++;
        pc += 8;
        if (p->trace)
            fprintf((FILE *)p->trace, "%5u %*s%08X: %08X %08X %s\n", f->ndraws, 2 * c->call_depth, "",
                    at | RDL_KSEG0, w0, w1, rdl_op_name(op));

        if (texrect_pending) {
            /* F3DEX2 TEXRECT is followed by RDPHALF_1 (E1) and RDPHALF_2 (F1). */
            if (op == 0xE1 || op == 0xF1) {
                tr_half[tr_n++] = w1;
                if (tr_n < 2) continue;
                texrect_pending = 0;
                float lrx = ((tr_w0 >> 12) & 0xFFF) / 4.f, lry = (tr_w0 & 0xFFF) / 4.f;
                float ulx = ((tr_w1 >> 12) & 0xFFF) / 4.f, uly = (tr_w1 & 0xFFF) / 4.f;
                float s = (int16_t)(tr_half[0] >> 16) / 32.f, t = (int16_t)(tr_half[0] & 0xFFFF) / 32.f;
                float dsdx = (int16_t)(tr_half[1] >> 16) / 1024.f, dtdy = (int16_t)(tr_half[1] & 0xFFFF) / 1024.f;
                uint32_t cyc = (c->om_h >> 20) & 3;
                if (cyc >= 2) { lrx += 1; lry += 1; }   /* copy/fill: inclusive */
                if (cyc == 2) dsdx /= 4.f;              /* copy mode: 4 px/clk  */
                c->rect_tile = (tr_w1 >> 24) & 7;
                c->state_dirty = 1;
                float w = lrx - ulx, h = lry - uly;
                /* The RDP samples a rectangle's pixel at its top-left corner: s = S + dsdx * (x - ulx), the point filter
                 * taking texel floor(s), the bilinear filter texel s whole at an integer s. The renderers interpolate st
                 * to pixel centres (x + 0.5) and sample with texel centres at i + 0.5 (the shaders add 0.5 for the
                 * bilinear filter), so st moves by (point: 0.5 * min(|step|, 1); bilinear: 0) - 0.5 * step on each
                 * axis. A rectangle drawn with a positive step and the point filter is as before; one drawn upside down
                 * (dtdy < 0: the HUD's frames, bars, map, map dots and odometer) showed its texels a whole row late (its
                 * first row missing, its last one twice), and a bilinear one half a texel late. */
                int point = cyc >= 2 || ((c->om_h >> 12) & 3) != 2;
                float step_s = dsdx, step_t = dtdy;
                s += (point ? 0.5f * fminf(fabsf(step_s), 1.f) : 0.f) - 0.5f * step_s;
                t += (point ? 0.5f * fminf(fabsf(step_t), 1.f) : 0.f) - 0.5f * step_t;
                float s1, t1;
                if (!tr_flip) { s1 = s + dsdx * w; t1 = t + dtdy * h; }
                else          { s1 = s + dsdx * h; t1 = t + dtdy * w; }
                emit_rect(c, RDL_KIND_TEXRECT, ulx, uly, lrx, lry, s, t, s1, t1, tr_flip, at);
                f->stats.texrects++;
                c->state_dirty = 1;
                continue;
            }
            rdl_error(c, "TEXRECT not followed by RDPHALF at %08x (%08x)", at, w0);
            texrect_pending = 0;
        }

        switch (op) {
        case 0x00: /* G_NOOP */
        case 0xE0: /* G_SPNOOP */
            break;
        case 0x01: { /* G_VTX */
            int nv = (w0 >> 12) & 0xFF, v0 = (int)((w0 >> 1) & 0x7F) - nv;
            if (nv == 0 || v0 < 0 || v0 + nv > RDL_VBUF) { rdl_error(c, "bad G_VTX at %08x: %08x", at, w0); break; }
            load_vertices(c, rdl_seg(c, w1), nv, v0);
            break; }
        case 0x02: { /* G_MODIFYVTX */
            int where = (w0 >> 16) & 0xFF, vi = (w0 & 0xFFFF) / 2;
            if (vi < RDL_VBUF) {
                RdlVtxSlot *s = &c->vbuf[vi];
                if (where == 0x10) { s->rgba[0] = w1 >> 24; s->rgba[1] = w1 >> 16; s->rgba[2] = w1 >> 8; s->rgba[3] = w1; }
                else if (where == 0x14) { s->st[0] = (int16_t)(w1 >> 16) / 32.f; s->st[1] = (int16_t)(w1 & 0xFFFF) / 32.f; }
                else rdl_error(c, "G_MODIFYVTX where %02x at %08x", (uint32_t)where, at);
            }
            break; }
        case 0x03: { /* G_CULLDL */
            int a = (w0 & 0xFFFF) / 2, b = (w1 & 0xFFFF) / 2;
            uint8_t acc = 0x2F;          /* NoN: no near plane */
            int any = 0;
            for (int i = a; i <= b && i < RDL_VBUF; i++) { if (c->vbuf[i].valid) { acc &= c->vbuf[i].cc; any = 1; } }
            f->stats.culldl_tested++;
            if (any && acc && !c->no_culldl) {
                f->stats.culldl_culled++;
                finished = dl_return(c, &pc);
            }
            break; }
        case 0x04: { /* G_BRANCH_Z: rdphalf1 = target */
            int vi = (w0 & 0xFFF) / 2;
            if (vi < RDL_VBUF && c->vbuf[vi].valid) {
                const RdlVtxSlot *s = &c->vbuf[vi];
                float zs = s->clip[3] != 0 ? (s->clip[2] / s->clip[3]) * c->vp_scale[2] + c->vp_trans[2] : 0;
                if (zs * 32.f <= (float)(int32_t)w1 || s->clip[3] <= 0) {
                    pc = rdl_seg(c, rdphalf1);
                    f->stats.dl_branches++;
                }
            }
            break; }
        case 0x05: { /* G_TRI1 */
            emit_tri(c, ((w0 >> 16) & 0xFF) / 2, ((w0 >> 8) & 0xFF) / 2, (w0 & 0xFF) / 2, at);
            break; }
        case 0x06: /* G_TRI2 */
        case 0x07: /* G_QUAD (same encoding in F3DEX2) */
            emit_tri(c, ((w0 >> 16) & 0xFF) / 2, ((w0 >> 8) & 0xFF) / 2, (w0 & 0xFF) / 2, at);
            emit_tri(c, ((w1 >> 16) & 0xFF) / 2, ((w1 >> 8) & 0xFF) / 2, (w1 & 0xFF) / 2, at);
            break;
        case 0xD7: /* G_TEXTURE */
            c->tex_sc = (float)(w1 >> 16) / 65536.f;
            c->tex_tc = (float)(w1 & 0xFFFF) / 65536.f;
            if ((w1 >> 16) == 0xFFFF) c->tex_sc = 1.f;
            if ((w1 & 0xFFFF) == 0xFFFF) c->tex_tc = 1.f;
            c->tex_level = (w0 >> 11) & 7; c->tex_tile = (w0 >> 8) & 7; c->tex_on = (w0 & 0xFF) != 0;
            c->state_dirty = 1;
            break;
        case 0xD8: { /* G_POPMTX: w1 = bytes */
            uint32_t k = w1 / 64;
            if (k == 0) k = 1;
            while (k-- && c->sp > 0) { --c->sp; memcpy(c->mv, c->stack[c->sp], sizeof c->mv); c->mv_src = c->stack_src[c->sp]; f->stats.mtx_pops++; }
            c->mvp_dirty = 1;
            c->forced_mvp = 0; c->xf_dirty = 1;
            break; }
        case 0xD9: /* G_GEOMETRYMODE: clear ~w0 bits, set w1 */
            c->geom = (c->geom & (w0 | 0xFF000000u)) | w1;
            c->state_dirty = 1;
            break;
        case 0xDA: { /* G_MTX: p = params ^ G_MTX_PUSH */
            uint32_t pr = (w0 & 0xFF) ^ 1;
            float m[4][4];
            mtx_read(c, rdl_seg(c, w1), m);
            f->stats.mtx_loads++;
            if (pr & 4) {                      /* projection */
                if (pr & 2) {
                    memcpy(c->proj, m, sizeof m);
                    memcpy(c->pload, m, sizeof m);   /* proj = pmul * pload */
                    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) c->pmul[i][j] = i == j;
                    c->pmul_n = 0;
                } else {
                    mtx_mul(c->proj, m, c->proj); f->stats.mtx_mul++;
                    mtx_mul(c->pmul, m, c->pmul); c->pmul_n++;
                }
            } else {
                if (pr & 1) {
                    if (c->sp < RDL_MSTACK) { c->stack_src[c->sp] = c->mv_src; memcpy(c->stack[c->sp++], c->mv, sizeof c->mv); }
                    else rdl_error(c, "matrix stack overflow at %08x", at, 0);
                    f->stats.mtx_pushes++;
                }
                if (pr & 2) memcpy(c->mv, m, sizeof m);
                else { mtx_mul(c->mv, m, c->mv); f->stats.mtx_mul++; }
                c->mv_src = rdl_seg(c, w1) | RDL_KSEG0;
            }
            c->mvp_dirty = 1;
            c->forced_mvp = 0; c->xf_dirty = 1;
            break; }
        case 0xDB: moveword(c, w0, w1); break;
        case 0xDC: movemem(c, w0, w1); break;
        case 0xDD: /* G_LOAD_UCODE */
        case 0xD6: /* G_DMA_IO */
            rdl_error(c, "ucode/DMA command %08x at %08x", w0, at);
            break;
        case 0xDE: { /* G_DL: push when (w0>>16)&0xFF == 0 */
            uint32_t tgt = rdl_seg(c, w1);
            int push = ((w0 >> 16) & 0xFF) == 0;
            if ((rdl_r32(c, tgt) >> 24) == 0xFD) c->texprog = tgt;
            int32_t ci = -1;
            {
                int32_t oi, ol;
                if (rdl_object_lookup(c, tgt, &oi, &ol)) {
                    int32_t *q = grow(f->obj_calls, &f->cap_obj_calls, f->nobj_calls + 1, sizeof *q);
                    if (q) { f->obj_calls = q; f->obj_calls[f->nobj_calls++] = oi; }
                    ci = new_call(c, tgt, oi, ol, at);
                }
            }
            /* instance identity: object record when identified, else the target */
            uint32_t ikey = ci >= 0 && f->calls[ci].object_idx >= 0 ? f->objects[f->calls[ci].object_idx].entry
                                                                    : tgt | RDL_KSEG0;
            if (push) {
                if (c->call_depth >= RDL_CALLSTACK) {
                    rdl_error(c, "DL call stack overflow at %08x", at, 0);
                    finished = 1;
                    break;
                }
                c->ret[c->call_depth] = pc;
                c->call_target[c->call_depth] = tgt;
                c->call_idx[c->call_depth] = ci;
                inst_enter(c, c->call_depth, ikey);
                c->call_depth++;
                f->stats.dl_calls++;
            } else {
                f->stats.dl_branches++;
                /* a branch replaces the current list: keep the object tag of
                 * the frame, but record the target as the innermost list */
                if (c->call_depth > 0) {
                    c->call_target[c->call_depth - 1] = tgt;
                    if (ci >= 0) c->call_idx[c->call_depth - 1] = ci;
                    /* keep the instance of an identified object across its own branches */
                    if (ci >= 0 || c->call_idx[c->call_depth - 1] < 0) inst_enter(c, c->call_depth - 1, ikey);
                }
            }
            pc = tgt;
            break; }
        case 0xDF: /* G_ENDDL */
            finished = dl_return(c, &pc);
            break;
        case 0xE1: rdphalf1 = w1; break;          /* G_RDPHALF_1 */
        case 0xF1: rdphalf2 = w1; (void)rdphalf2; break; /* G_RDPHALF_2 */
        case 0xE2: othermode(c, 0, w0, w1); break;
        case 0xE3: othermode(c, 1, w0, w1); break;
        case 0xEF: /* G_RDPSETOTHERMODE */
            c->om_h = w0 & 0x00FFFFFFu; c->om_l = w1; c->state_dirty = 1;
            break;
        case 0xE4: case 0xE5: /* G_TEXRECT / G_TEXRECTFLIP */
            texrect_pending = 1; tr_w0 = w0; tr_w1 = w1; tr_n = 0; tr_flip = op == 0xE5;
            break;
        case 0xF6: { /* G_FILLRECT */
            float lrx = ((w0 >> 12) & 0xFFF) / 4.f, lry = (w0 & 0xFFF) / 4.f;
            float ulx = ((w1 >> 12) & 0xFFF) / 4.f, uly = (w1 & 0xFFF) / 4.f;
            uint32_t cyc = (c->om_h >> 20) & 3;
            if (cyc >= 2) { lrx += 1; lry += 1; }
            c->state_dirty = 1;
            emit_rect(c, RDL_KIND_FILLRECT, ulx, uly, lrx, lry, 0, 0, 0, 0, 0, at);
            f->stats.fillrects++;
            c->state_dirty = 1;
            break; }
        case 0xE6: case 0xE7: case 0xE8: case 0xE9: /* syncs */
            break;
        case 0xEA: c->key_gb = w1; break;          /* G_SETKEYGB */
        case 0xEB: c->key_r = w1; break;           /* G_SETKEYR  */
        case 0xEC: break;                          /* G_SETCONVERT (YUV) */
        case 0xED: /* G_SETSCISSOR */
            c->scissor[0] = (w0 >> 12) & 0xFFF; c->scissor[1] = w0 & 0xFFF;
            c->scissor[2] = (w1 >> 12) & 0xFFF; c->scissor[3] = w1 & 0xFFF;
            /* framebuffer height for pos[]: the frame's first full-width
             * scissor (the colour image carries no height). */
            if (!c->fb_h_set && c->scissor[3] >= 4 && c->scissor[0] == 0 && c->scissor[1] == 0) {
                f->fb_h = c->scissor[3] / 4; c->fb_h_set = 1;
            }
            c->state_dirty = 1;
            break;
        case 0xEE: /* G_SETPRIMDEPTH */
            c->prim_z = (uint16_t)(w1 >> 16); c->prim_dz = (uint16_t)w1; c->state_dirty = 1;
            break;
        case 0xF7: c->fill = w1; c->state_dirty = 1; break;
        case 0xF8: c->fogc[0] = w1 >> 24; c->fogc[1] = w1 >> 16; c->fogc[2] = w1 >> 8; c->fogc[3] = w1; c->state_dirty = 1; break;
        case 0xF9: c->blendc[0] = w1 >> 24; c->blendc[1] = w1 >> 16; c->blendc[2] = w1 >> 8; c->blendc[3] = w1; c->state_dirty = 1; break;
        case 0xFA: c->prim[0] = w1 >> 24; c->prim[1] = w1 >> 16; c->prim[2] = w1 >> 8; c->prim[3] = w1;
                   c->prim_min = (w0 >> 8) & 0x1F; c->prim_lod = w0 & 0xFF; c->state_dirty = 1; break;
        case 0xFB: c->env[0] = w1 >> 24; c->env[1] = w1 >> 16; c->env[2] = w1 >> 8; c->env[3] = w1; c->state_dirty = 1; break;
        case 0xFC: c->comb_w0 = w0 & 0x00FFFFFFu; c->comb_w1 = w1; c->state_dirty = 1; break;
        case 0xFD: /* G_SETTIMG */
            c->timg_fmt = (w0 >> 21) & 7; c->timg_siz = (w0 >> 19) & 3;
            c->timg_w = (w0 & 0xFFF) + 1; c->timg = rdl_seg(c, w1);
            break;
        case 0xFE: c->zimg = rdl_seg(c, w1); break;
        case 0xFF: /* G_SETCIMG */
            c->cimg = rdl_seg(c, w1); c->cimg_w = (w0 & 0xFFF) + 1; c->cimg_siz = (w0 >> 19) & 3;
            if (!c->fb_h_set) f->fb_w = c->cimg_w;
            c->state_dirty = 1;
            break;
        case 0xF5: set_tile(c, w0, w1); break;
        case 0xF2: { /* G_SETTILESIZE */
            RdlTileState *t = &c->tile[(w1 >> 24) & 7];
            t->uls = (w0 >> 12) & 0xFFF; t->ult = w0 & 0xFFF;
            t->lrs = (w1 >> 12) & 0xFFF; t->lrt = w1 & 0xFFF;
            c->state_dirty = 1;
            break; }
        case 0xF3: rdl_tmem_loadblock(c, w0, w1); f->stats.tmem_loadblock++; c->state_dirty = 1; break;
        case 0xF4: rdl_tmem_loadtile(c, w0, w1); f->stats.tmem_loadtile++; c->state_dirty = 1; break;
        case 0xF0: rdl_tmem_loadtlut(c, w0, w1); f->stats.tmem_loadtlut++; c->state_dirty = 1; break;
        default:
            f->stats.unknown_ops++;
            rdl_error(c, "unknown opcode at %08x: %08x", at, w0);
            break;
        }
    }
    if (!finished)
        rdl_error(c, "frame DL from %08x did not end within max_cmds (%u)", p->dl_start, maxc);
    rdl_ctx_free(c);
    return 0;
}

void rdl_frame_free(RdlFrame *f)
{
    if (!f) return;
    for (uint32_t i = 0; i < f->ntextures; i++) if (!f->textures[i].rgba_shared) free(f->textures[i].rgba);
    if (f->tex_cache_hold) rdl_tex_cache_release(f->tex_cache_hold);
    free(f->verts); free(f->draws); free(f->textures); free(f->objects); free(f->obj_calls); free(f->calls);
    free(f->xforms); free(f->vmodel); free(f->vxf);
    memset(f, 0, sizeof *f);
}

/* ---- gfx task discovery ---------------------------------------------------- */

int rdl_find_gfx_tasks(RdlMemory *mem, uint32_t out[4])
{
    RdlCtx c = { 0 };
    c.mem = mem;
    int n = 0;
    for (uint32_t o = 0; o + 64 <= RDL_MEM_SIZE && n < 4; o += 4) {
        if (rdl_r32(&c, o) != 1) continue;                       /* M_GFXTASK */
        uint32_t boot = rdl_r32(&c, o + 8), bsz = rdl_r32(&c, o + 12);
        uint32_t uc = rdl_r32(&c, o + 16), ud = rdl_r32(&c, o + 24), uds = rdl_r32(&c, o + 28);
        uint32_t dp = rdl_r32(&c, o + 48), ds = rdl_r32(&c, o + 52);
        if ((boot >> 24) != 0x80 || bsz == 0 || bsz > 0x1000) continue;
        if ((uc >> 24) != 0x80 || (ud >> 24) != 0x80 || uds != 0x800) continue;
        if ((dp >> 24) != 0x80 || ds == 0 || ds > 0x100000 || (ds & 7)) continue;
        if ((rdl_r32(&c, dp + ds - 8) >> 24) != 0xDF) continue;      /* ends in G_ENDDL */
        out[n++] = RDL_KSEG0 | o;
    }
    return n;
}

void rdl_task_dl(RdlMemory *mem, uint32_t task, uint32_t *dp, uint32_t *ds, uint32_t *uc, uint32_t *ud)
{
    RdlCtx c = { 0 };
    c.mem = mem;
    if (dp) *dp = rdl_r32(&c, task + 48);
    if (ds) *ds = rdl_r32(&c, task + 52);
    if (uc) *uc = rdl_r32(&c, task + 16);
    if (ud) *ud = rdl_r32(&c, task + 24);
}
