/* Rush2049-Win/src/hle_frame.c — "RDLF" v1 packed-frame parser (port of
 * Rush2049-Mac/Sources/RenderHLE/RHLEDrawList.swift, RHLEFrame(packed:)).
 * Byte offsets: game/render/rdl_pack.c. Little-endian, all offsets from
 * the blob start. Host code; runs on the HLE worker thread. */
#include "hle_internal.h"
#include <math.h>
#include "gcb.h"

#include <stdlib.h>
#include <string.h>

static uint8_t  u8(const uint8_t *b, size_t o) { return b[o]; }
static uint16_t u16(const uint8_t *b, size_t o) { return (uint16_t)(b[o] | b[o + 1] << 8); }
static uint32_t u32(const uint8_t *b, size_t o) { return (uint32_t)u16(b, o) | (uint32_t)u16(b, o + 2) << 16; }
static int32_t  s32(const uint8_t *b, size_t o) { return (int32_t)u32(b, o); }
static int16_t  s16(const uint8_t *b, size_t o) { return (int16_t)u16(b, o); }
static float    f32(const uint8_t *b, size_t o) { uint32_t v = u32(b, o); float f; memcpy(&f, &v, 4); return f; }

enum { HDR = 96, DRW = 336, TEX = 48, OBJ = 96, CALL = 288 };

static int range_ok(size_t off, size_t n, size_t sz, size_t len)
{
    if (off > len) return 0;
    if (sz && n > (len - off) / sz) return 0;
    return 1;
}

HleFrame *hle_frame_parse(uint8_t *b, size_t len)
{
    if (!b) return NULL;
    /* the Swift parser traps on out-of-range reads; here every section is
     * checked against the blob length and a bad blob is rejected */
    if (len < HDR || memcmp(b, "RDLF", 4) != 0 || u32(b, 4) != 1 || u32(b, 88) > len) { gcb_hle_free(b); return NULL; }
    static uint64_t serials;
    HleFrame *f = calloc(1, sizeof *f);
    if (f) f->serial = ++serials;
    if (!f) { gcb_hle_free(b); return NULL; }
    f->refs = 1;
    f->blob = b; f->len = len;
    f->fbW = u16(b, 12); f->fbH = u16(b, 14);
    uint32_t nv = u32(b, 16), nd = u32(b, 20), nt = u32(b, 24), no = u32(b, 28), nc = u32(b, 32);
    uint32_t oV = u32(b, 52), oD = u32(b, 56), oT = u32(b, 60), oO = u32(b, 64), oC = u32(b, 68);
    f->pixelBase = u32(b, 72);
    f->dlStart = u32(b, 76); f->errors = (int)u32(b, 80);
    if (!range_ok(oV, nv, HLE_VERTEX_STRIDE, len) || !range_ok(oD, nd, DRW, len) || !range_ok(oT, nt, TEX, len) ||
        !range_ok(oO, no, OBJ, len) || !range_ok(oC, nc, CALL, len) || f->pixelBase > len)
        goto bad;
    f->nverts = (int)nv; f->ndraws = (int)nd; f->ntex = (int)nt; f->nobjs = (int)no; f->ncalls = (int)nc;
    f->verts = b + oV;

    /* the parsed arrays in one block (the host's memory is the web build's view zone: one block per frame, not four, keeps its free
     * space in large pieces) */
#define ALIGN16(n) (((n) + 15) & ~(size_t)15)
    size_t drawBytes = ALIGN16(sizeof *f->draws * (nd ? nd : 1)), texBytes = ALIGN16(sizeof *f->tex * (nt ? nt : 1));
    size_t objBytes = ALIGN16(sizeof *f->objects * (no ? no : 1)), callBytes = sizeof *f->calls * (nc ? nc : 1);
#undef ALIGN16
    uint8_t *arrays = calloc(1, drawBytes + texBytes + objBytes + callBytes);
    if (!arrays) goto bad;
    f->draws = (HleDraw *)arrays;                                              /* each array at a 16-byte boundary */
    f->tex = (HleTexInfo *)(arrays + drawBytes);
    f->objects = (HleObject *)(arrays + drawBytes + texBytes);
    f->calls = (HleCall *)(arrays + drawBytes + texBytes + objBytes);
    for (uint32_t i = 0; i < nd; i++) {
        size_t p = (size_t)oD + (size_t)i * DRW;
        HleDraw *d = &f->draws[i];
        int ntl = u8(b, p + 1);
        if (ntl > 8) ntl = 8;     /* the record holds 8 tiles */
        d->kind = u8(b, p);
        d->ntiles = ntl;
        d->texOn = u8(b, p + 2) != 0; d->texTile = u8(b, p + 3); d->texLevel = u8(b, p + 4);
        d->first = u32(b, p + 8); d->n = u32(b, p + 12);
        d->dlAddr = u32(b, p + 16); d->geomBits = u32(b, p + 20);
        d->omH = u32(b, p + 24); d->omL = u32(b, p + 28);
        d->combW0 = u32(b, p + 32); d->combW1 = u32(b, p + 36);
        memcpy(d->prim, b + p + 40, 4); memcpy(d->env, b + p + 44, 4);
        memcpy(d->fogc, b + p + 48, 4); memcpy(d->blendc, b + p + 52, 4);
        d->fillColor = u32(b, p + 56);
        d->primLod = u8(b, p + 60);
        d->primZ = u16(b, p + 62);
        d->cimgW = u16(b, p + 66);
        for (int k = 0; k < 4; k++) d->scissor[k] = (int32_t)u16(b, p + 68 + 2 * k);
        d->cimgAddr = u32(b, p + 76); d->zimgAddr = u32(b, p + 80);
        d->texScale[0] = f32(b, p + 84); d->texScale[1] = f32(b, p + 88);
        d->object = u32(b, p + 96);
        d->objectIndex = s32(b, p + 100); d->lod = s32(b, p + 104); d->call = s32(b, p + 108);
        for (int k = 0; k < 8; k++) {
            d->tex[k] = k < ntl ? s32(b, p + 112 + 4 * k) : -1;
            size_t t = p + 144 + 24 * (size_t)k;
            HleTile *tl = &d->tiles[k];
            tl->fmt = u8(b, t); tl->siz = u8(b, t + 1); tl->pal = u8(b, t + 2); tl->cms = u8(b, t + 3);
            tl->cmt = u8(b, t + 4); tl->masks = u8(b, t + 5); tl->maskt = u8(b, t + 6);
            tl->shifts = u8(b, t + 7); tl->shiftt = u8(b, t + 8); tl->line = u16(b, t + 10);
            tl->tmem = u16(b, t + 12); tl->uls = u16(b, t + 14); tl->ult = u16(b, t + 16);
            tl->lrs = u16(b, t + 18); tl->lrt = u16(b, t + 20);
        }
    }
    for (uint32_t i = 0; i < nt; i++) {
        size_t p = (size_t)oT + (size_t)i * TEX;
        HleTexInfo *t = &f->tex[i];
        t->key = (uint64_t)u32(b, p) | (uint64_t)u32(b, p + 4) << 32;
        t->w = u16(b, p + 8); t->h = u16(b, p + 10);
        t->fmt = u8(b, p + 12); t->siz = u8(b, p + 13);
        t->modeS = u8(b, p + 14); t->modeT = u8(b, p + 15);
        t->tlut = u8(b, p + 16); t->ok = u8(b, p + 17) != 0;
        t->src = u32(b, p + 20); t->tlutSrc = u32(b, p + 24); t->riceCRC = u32(b, p + 28);
        t->uses = u32(b, p + 32);
        t->pixelOffset = u32(b, p + 36); t->pixelBytes = u32(b, p + 40);
        t->pixelsElsewhere = u8(b, p + 18) != 0;
    }
    for (uint32_t i = 0; i < no; i++) {
        size_t p = (size_t)oO + (size_t)i * OBJ;
        HleObject *o = &f->objects[i];
        memcpy(o->name, b + p, 16);   /* NUL-terminated within 16 bytes, or 16 characters (name[16] stays 0) */
        o->entry = u32(b, p + 16);
        o->draws = (int)u32(b, p + 20);
        o->source = u8(b, p + 24);
    }
    for (uint32_t i = 0; i < nc; i++) {
        size_t p = (size_t)oC + (size_t)i * CALL;
        HleCall *c = &f->calls[i];
        c->objectIndex = s32(b, p); c->lod = s32(b, p + 4); c->stream = u32(b, p + 8);
        c->firstDraw = (int)u32(b, p + 16); c->drawCount = (int)u32(b, p + 20);
        for (int k = 0; k < 16; k++) { c->mv[k] = f32(b, p + 24 + 4 * (size_t)k); c->proj[k] = f32(b, p + 88 + 4 * (size_t)k); }
        for (int k = 0; k < 4; k++) { c->vpScale[k] = s16(b, p + 152 + 2 * (size_t)k); c->vpTrans[k] = s16(b, p + 160 + 2 * (size_t)k); }
        c->fogMul = f32(b, p + 168); c->fogOfs = f32(b, p + 172);
        c->geom = u32(b, p + 176);
        c->nlights = u8(b, p + 180);
        for (int l = 0; l < 3; l++)
            for (int k = 0; k < 3; k++) {
                c->lightCol[l][k] = f32(b, p + 184 + 12 * (size_t)l + 4 * (size_t)k);
                c->lightDir[l][k] = f32(b, p + 220 + 12 * (size_t)l + 4 * (size_t)k);
            }
        c->paintColor[0] = u16(b, p + 182); c->paintColor[1] = u16(b, p + 280); c->paintColor[2] = u16(b, p + 282);
        /* a call whose draws lie outside the draw list is kept, with no draws (the renderer reads draws[firstDraw ..]) */
        if (c->firstDraw < 0 || c->drawCount < 0 || (int64_t)c->firstDraw + c->drawCount > (int64_t)nd) { c->firstDraw = 0; c->drawCount = 0; }
    }
    /* per-pixel fog (RHLEPixelFog.swift): the fog mul / ofs of the draw's object call (or the last call's), kept for a fogged draw
     * only when they reproduce every vertex's fog alpha, clamp(z/w * mul + ofs, 0, 255), within 1 */
    int haveFog = 0;
    float mul = 0, ofs = 0;
    for (uint32_t i = 0; i < nd; i++) {
        HleDraw *d = &f->draws[i];
        if (d->call >= 0 && (uint32_t)d->call < nc) {
            size_t p = (size_t)oC + (size_t)d->call * CALL;
            mul = f32(b, p + 168); ofs = f32(b, p + 172); haveFog = 1;
        }
        if (d->kind != 0 || !(d->geomBits & 0x10000u) || !haveFog || d->n == 0 || (uint64_t)d->first + d->n > nv) continue;
        int agrees = 1;
        for (uint32_t v = d->first; v < d->first + d->n && agrees; v++) {
            const uint8_t *vp = f->verts + (size_t)v * HLE_VERTEX_STRIDE;
            float pos[4];
            memcpy(pos, vp, sizeof pos);
            if (!(pos[3] > 0)) continue;   /* behind the eye: never on screen */
            float zw = 2 * pos[2] / pos[3] - 1, e = zw * mul + ofs;
            if (e < 0) e = 0;
            if (e > 255) e = 255;
            if (fabsf(e - (float)vp[39]) > 1.5f) agrees = 0;
        }
        if (agrees) { d->pixelFog = 1; d->fogMul = mul; d->fogOfs = ofs; }
    }
    return f;
bad:
    free(f->draws);   /* the block of every parsed array */
    gcb_hle_free(f->blob);
    free(f);
    return NULL;
}

void hle_frame_retain(HleFrame *f) { if (f) f->refs++; }

void hle_frame_release(HleFrame *f)
{
    if (!f || --f->refs > 0) return;
    free(f->draws);   /* the block of every parsed array */
    gcb_hle_free(f->blob);
    free(f);
}

/* where the pixels of a frame's texture whose blob carries none are (pixelsElsewhere), by key: NULL when nothing keeps them */
static const uint8_t *(*g_texel_source)(uint64_t key, uint32_t *bytes);
void hle_frame_set_texel_source(const uint8_t *(*source)(uint64_t key, uint32_t *bytes)) { g_texel_source = source; }

const uint8_t *hle_frame_pixels(const HleFrame *f, int i, uint32_t *bytes)
{
    if (i < 0 || i >= f->ntex) return NULL;
    if (f->tex[i].pixelsElsewhere) {
        uint32_t n = 0;
        const uint8_t *px = g_texel_source ? g_texel_source(f->tex[i].key, &n) : NULL;
        if (!px || n != (uint32_t)f->tex[i].w * (uint32_t)f->tex[i].h * 4u) return NULL;
        if (bytes) *bytes = n;
        return px;
    }
    if (f->tex[i].pixelBytes == 0) return NULL;
    const HleTexInfo *t = &f->tex[i];
    size_t s = (size_t)f->pixelBase + t->pixelOffset;
    if (s > f->len || t->pixelBytes > f->len - s) return NULL;
    if (bytes) *bytes = t->pixelBytes;
    return f->blob + s;
}
