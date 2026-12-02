/*
 * rdl_pack — serialises an RdlFrame into one contiguous blob for the Metal renderer.
 *
 * This is the seam between the game core (C) and the app (Swift): the app
 * hands the renderer a pointer and a length, with no JSON, no files and no
 * C header import on the Swift side.
 *
 * Format "RDLF" version 1, little-endian, all offsets from the blob start:
 *
 *  header (96 B)
 *    0 'R''D''L''F'   4 u32 version (1)   8 u32 header size (96)
 *   12 u16 fb_w      14 u16 fb_h        16 u32 nverts  20 u32 ndraws
 *   24 u32 ntex      28 u32 nobjs       32 u32 ncalls
 *   36 s16 vp_scale[4]                  44 s16 vp_trans[4]
 *   52 u32 off_verts 56 u32 off_draws   60 u32 off_tex 64 u32 off_objs
 *   68 u32 off_calls 72 u32 off_pixels  76 u32 dl_start
 *   80 u32 errors    84 u32 unknown_ops 88 u32 total length  92 u32 0
 *  vertex (40 B): f32 pos[4], f32 st[2], f32 world[3], u8 rgba[4]
 *  draw (336 B):
 *    0 u8 kind  1 u8 ntiles  2 u8 tex_on  3 u8 tex_tile  4 u8 tex_level
 *    8 u32 first_vertex  12 u32 nverts  16 u32 dl_addr  20 u32 geom
 *   24 u32 om_h  28 u32 om_l  32 u32 comb_w0  36 u32 comb_w1
 *   40 u8 prim[4] 44 env[4] 48 fogc[4] 52 blend[4]  56 u32 fill
 *   60 u8 prim_lod 61 u8 prim_min 62 u16 prim_z 64 u16 prim_dz 66 u16 cimg_w
 *   68 u16 scissor[4]  76 u32 cimg  80 u32 zimg  84 f32 tex_scale[2]
 *   92 u32 texprog  96 u32 object  100 s32 object_idx  104 s32 lod
 *  108 s32 call  112 s32 tex[8]
 *  144 tile[8] x 24 B: u8 fmt,siz,pal,cms,cmt,masks,maskt,shifts,shiftt,0,
 *                      u16 line,tmem,uls,ult,lrs,lrt, u16 0
 *  texture (48 B): 0 u64 key  8 u16 w  10 u16 h  12 u8 fmt 13 siz 14 mode_s
 *    15 mode_t 16 tlut_type 17 ok  18 u8 pixels elsewhere (0 here; 1: the blob
 *    carries no pixels for it, its receiver keeps them by key: the web build's
 *    frame transfer, web/src/web_frame_transfer.c)  20 u32 src 24 tlut_src
 *    28 rice_crc  32 uses  36 u32 pixel offset (from off_pixels)  40 u32 pixel
 *    bytes (w*h*4)
 *  object (96 B): 0 char name[16]  16 u32 entry  20 u32 draws  24 u8 source
 *    25 u8 nlods  28 u32 cmds[8]  60 f32 dist[8]
 *  call (288 B): 0 s32 object_idx 4 s32 lod 8 u32 stream 12 u32 dl_addr
 *    16 u32 first_draw 20 u32 ndraws 24 f32 mv[16] 88 f32 proj[16]
 *   152 s16 vp_scale[4] 160 s16 vp_trans[4] 168 f32 fog_mul 172 f32 fog_ofs
 *   176 u32 geom 180 u8 nlights 182 u16 paint_color[0] (TLUT entry 32) 184 f32 light_col[3][3] 220 f32 light_dir[3][3]
 *   256 f32 lookat[2][3] 280 u16 paint_color[1] (TLUT 64) 282 u16 paint_color[2] (TLUT 96) 284 pad
 *  pixels: RGBA8 per texture, concatenated
 *
 * ROM: none (C helper)
 */
#include "rdl.h"

#include <stdlib.h>
#include <string.h>

enum { HDR = 96, VTX = 40, DRW = 336, TEX = 48, OBJ = 96, CALL = 288 };

static void w8(uint8_t *p, uint8_t v) { *p = v; }
static void w16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void wf(uint8_t *p, float f) { uint32_t v; memcpy(&v, &f, 4); w32(p, v); }

int rdl_pack_frame(const RdlFrame *f, uint8_t **out, size_t *len)
{
    size_t pix = 0;
    for (uint32_t i = 0; i < f->ntextures; i++)
        if (f->textures[i].rgba) pix += (size_t)f->textures[i].w * f->textures[i].h * 4;
    size_t o_v = HDR, o_d = o_v + (size_t)f->nverts * VTX, o_t = o_d + (size_t)f->ndraws * DRW;
    size_t o_o = o_t + (size_t)f->ntextures * TEX, o_c = o_o + (size_t)f->nobjects * OBJ;
    size_t o_p = o_c + (size_t)f->ncalls * CALL, total = o_p + pix;
    if (total > 0xFFFFFFFFu) return -1;
    uint8_t *b = malloc(total);
    if (!b) return -1;
    memset(b, 0, o_p);   /* the records' unwritten bytes read 0; the pixels below fill [o_p, total) whole */
    memcpy(b, "RDLF", 4);
    w32(b + 4, 1); w32(b + 8, HDR);
    w16(b + 12, f->fb_w); w16(b + 14, f->fb_h);
    w32(b + 16, f->nverts); w32(b + 20, f->ndraws); w32(b + 24, f->ntextures);
    w32(b + 28, f->nobjects); w32(b + 32, f->ncalls);
    for (int i = 0; i < 4; i++) { w16(b + 36 + 2 * i, (uint16_t)f->vp_scale[i]); w16(b + 44 + 2 * i, (uint16_t)f->vp_trans[i]); }
    w32(b + 52, (uint32_t)o_v); w32(b + 56, (uint32_t)o_d); w32(b + 60, (uint32_t)o_t);
    w32(b + 64, (uint32_t)o_o); w32(b + 68, (uint32_t)o_c); w32(b + 72, (uint32_t)o_p);
    w32(b + 76, f->dl_start); w32(b + 80, f->stats.errors); w32(b + 84, f->stats.unknown_ops);
    w32(b + 88, (uint32_t)total);

    for (uint32_t i = 0; i < f->nverts; i++) {
        uint8_t *p = b + o_v + (size_t)i * VTX;
        const RdlVertex *v = &f->verts[i];
        for (int k = 0; k < 4; k++) wf(p + 4 * k, v->pos[k]);
        wf(p + 16, v->st[0]); wf(p + 20, v->st[1]);
        for (int k = 0; k < 3; k++) wf(p + 24 + 4 * k, v->world[k]);
        memcpy(p + 36, v->rgba, 4);
    }
    for (uint32_t i = 0; i < f->ndraws; i++) {
        uint8_t *p = b + o_d + (size_t)i * DRW;
        const RdlDraw *d = &f->draws[i];
        w8(p, (uint8_t)d->kind); w8(p + 1, d->ntiles); w8(p + 2, d->tex_on); w8(p + 3, d->tex_tile); w8(p + 4, d->tex_level);
        w32(p + 8, d->first_vertex); w32(p + 12, d->nverts); w32(p + 16, d->dl_addr); w32(p + 20, d->geom);
        w32(p + 24, d->om_h); w32(p + 28, d->om_l); w32(p + 32, d->comb_w0); w32(p + 36, d->comb_w1);
        memcpy(p + 40, d->prim, 4); memcpy(p + 44, d->env, 4); memcpy(p + 48, d->fogc, 4); memcpy(p + 52, d->blend, 4);
        w32(p + 56, d->fill); w8(p + 60, d->prim_lod); w8(p + 61, d->prim_min); w16(p + 62, d->prim_z);
        w16(p + 64, d->prim_dz); w16(p + 66, d->cimg_w);
        for (int k = 0; k < 4; k++) w16(p + 68 + 2 * k, d->scissor[k]);
        w32(p + 76, d->cimg); w32(p + 80, d->zimg); wf(p + 84, d->tex_scale[0]); wf(p + 88, d->tex_scale[1]);
        w32(p + 92, d->texprog); w32(p + 96, d->object); w32(p + 100, (uint32_t)d->object_idx);
        w32(p + 104, (uint32_t)d->lod); w32(p + 108, (uint32_t)d->call);
        for (int k = 0; k < 8; k++) w32(p + 112 + 4 * k, (uint32_t)(k < d->ntiles ? d->tex[k] : -1));
        for (int k = 0; k < 8; k++) {
            uint8_t *t = p + 144 + 24 * k;
            const RdlTile *s = &d->tile[k];
            t[0] = s->fmt; t[1] = s->siz; t[2] = s->pal; t[3] = s->cms; t[4] = s->cmt;
            t[5] = s->masks; t[6] = s->maskt; t[7] = s->shifts; t[8] = s->shiftt;
            w16(t + 10, s->line); w16(t + 12, s->tmem); w16(t + 14, s->uls); w16(t + 16, s->ult);
            w16(t + 18, s->lrs); w16(t + 20, s->lrt);
        }
    }
    size_t po = 0;
    for (uint32_t i = 0; i < f->ntextures; i++) {
        uint8_t *p = b + o_t + (size_t)i * TEX;
        const RdlTexture *t = &f->textures[i];
        w32(p, (uint32_t)t->key); w32(p + 4, (uint32_t)(t->key >> 32));
        w16(p + 8, t->w); w16(p + 10, t->h);
        p[12] = t->fmt; p[13] = t->siz; p[14] = t->mode_s; p[15] = t->mode_t; p[16] = t->tlut_type; p[17] = t->ok;
        w32(p + 20, t->src); w32(p + 24, t->tlut_src); w32(p + 28, t->rice_crc); w32(p + 32, t->uses);
        size_t n = t->rgba ? (size_t)t->w * t->h * 4 : 0;
        w32(p + 36, (uint32_t)po); w32(p + 40, (uint32_t)n);
        if (n) memcpy(b + o_p + po, t->rgba, n);
        po += n;
    }
    for (uint32_t i = 0; i < f->nobjects; i++) {
        uint8_t *p = b + o_o + (size_t)i * OBJ;
        const RdlObject *o = &f->objects[i];
        memcpy(p, o->name, 16);
        w32(p + 16, o->entry); w32(p + 20, o->draws); p[24] = o->source;
        uint8_t nl = 0;
        for (int l = 0; l < 8; l++) { if (o->cmds[l]) nl = (uint8_t)(l + 1); w32(p + 28 + 4 * l, o->cmds[l]); wf(p + 60 + 4 * l, o->dist[l]); }
        p[25] = nl;
    }
    for (uint32_t i = 0; i < f->ncalls; i++) {
        uint8_t *p = b + o_c + (size_t)i * CALL;
        const RdlObjCall *c = &f->calls[i];
        w32(p, (uint32_t)c->object_idx); w32(p + 4, (uint32_t)c->lod); w32(p + 8, c->stream); w32(p + 12, c->dl_addr);
        w32(p + 16, c->first_draw); w32(p + 20, c->ndraws);
        for (int k = 0; k < 16; k++) { wf(p + 24 + 4 * k, c->mv[k >> 2][k & 3]); wf(p + 88 + 4 * k, c->proj[k >> 2][k & 3]); }
        for (int k = 0; k < 4; k++) { w16(p + 152 + 2 * k, (uint16_t)c->vp_scale[k]); w16(p + 160 + 2 * k, (uint16_t)c->vp_trans[k]); }
        wf(p + 168, c->fog_mul); wf(p + 172, c->fog_ofs); w32(p + 176, c->geom); p[180] = c->nlights; w16(p + 182, c->paint_color[0]);
        for (int l = 0; l < 3; l++)
            for (int k = 0; k < 3; k++) { wf(p + 184 + 12 * l + 4 * k, c->light_col[l][k]); wf(p + 220 + 12 * l + 4 * k, c->light_dir[l][k]); }
        for (int l = 0; l < 2; l++) for (int k = 0; k < 3; k++) wf(p + 256 + 12 * l + 4 * k, c->lookat[l][k]);
        w16(p + 280, c->paint_color[1]); w16(p + 282, c->paint_color[2]); w32(p + 284, 0);
    }
    *out = b;
    *len = total;
    return 0;
}
