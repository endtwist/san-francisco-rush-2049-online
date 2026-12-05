/* tools/render/rdl_dump.c — run the game/render F3DEX2 interpreter on an
 * RDRAM dump and write the normalized draw list.
 *
 *   rdl_dump DUMP.bin [--task auto|0|1|ADDR] [--dl ADDR] [--out DIR] [-q]
 *   rdl_dump --census OUT.md DUMP.bin...      (both gfx tasks of every dump)
 *
 * --out DIR writes:
 *   DIR/frame.json   draws (state, provenance), textures, objects, stats
 *   DIR/verts.bin    per vertex: f32 pos[4] (fb clip), f32 st[2], f32 world[3],
 *                    u8 rgba[4]  (40 bytes, little-endian host floats)
 *   DIR/tex/<KEY>.png decoded textures (references/display-lists-and-textures.md key, 16 upper-case hex digits)
 */
#include "rdl.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

static uint8_t *load_dump(const char *path, uint32_t *size)
{
    gzFile f = gzopen(path, "rb");          /* reads plain and .gz dumps */
    if (!f) { perror(path); return NULL; }
    /* 8 MB, or 16 MB (RDL_MEM_SPACE): a runner frame dump with the online version's wide frame blocks past the console's 8 MB */
    uint8_t *d = calloc(1, RDL_MEM_SPACE);
    int n = gzread(f, d, RDL_MEM_SPACE);
    gzclose(f);
    if (n < 0x400000) { fprintf(stderr, "%s: short dump (%d bytes)\n", path, n); free(d); return NULL; }
    /* libultra exception vector at 0 starts 'lui k0,0x80xx' (0x3C1A80xx). */
    uint32_t be = ((uint32_t)d[0] << 24) | (d[1] << 16) | (d[2] << 8) | d[3];
    uint32_t le = ((uint32_t)d[3] << 24) | (d[2] << 16) | (d[1] << 8) | d[0];
    /* a frame dump of the native runner (tools/playable/run --frame-dump-at) holds only the pages the frame reads, in
     * N64 byte order: no exception vector, word 0 is zero */
    if (be != 0 && (be & 0xFFFFFF00u) != 0x3C1A8000u) {
        if ((le & 0xFFFFFF00u) != 0x3C1A8000u) {
            fprintf(stderr, "%s: cannot tell byte order (word0 %08x)\n", path, be);
            free(d); return NULL;
        }
        for (size_t i = 0; i + 4 <= 0x800000; i += 4) {
            uint8_t a = d[i], b = d[i + 1];
            d[i] = d[i + 3]; d[i + 1] = d[i + 2]; d[i + 2] = b; d[i + 3] = a;
        }
    }
    *size = n > 0x800000 ? RDL_MEM_SPACE : 0x800000;
    return d;
}

static uint32_t rd32(const uint8_t *r, uint32_t a)
{
    a &= 0x7FFFFF;
    return ((uint32_t)r[a] << 24) | (r[a + 1] << 16) | (r[a + 2] << 8) | r[a + 3];
}

/* Displayed-frame heuristic (V1). The VI shows the framebuffer the PREVIOUS
 * gfx task finished, so the frame matching a screenshot taken at the same
 * frame callback is the task whose colour image equals the VI's current
 * framebuffer. In this build the libultra VI context word at 0x80030A44 held
 * the displayed framebuffer in every paired capture (tools/render/capture.py;
 * also at 0x8002C404). The shipping renderer gets the origin directly from the
 * osViSwapBuffer host shim instead. Fallback: the scheduler's last task. */
static uint32_t task_cimg(const uint8_t *r, uint32_t size, uint32_t task)
{
    uint32_t dp, ds;
    RdlMemory *mem = rdl_mem_from_image(r, size);
    rdl_task_dl(mem, task, &dp, &ds, NULL, NULL);
    RdlParams p = { mem, dp, 0, 0, 0, NULL, 0, 0, NULL, 0, 0, 0, 0, 0, NULL, 0, 0 };
    RdlFrame fr;
    rdl_run_frame(&p, &fr);
    uint32_t c = fr.ndraws ? fr.draws[fr.ndraws - 1].cimg : 0;
    rdl_frame_free(&fr);
    rdl_mem_free(mem);
    return c;
}
static int pick_task(const uint8_t *r, uint32_t size, const uint32_t *tasks, int nt)
{
    uint32_t vi = rd32(r, 0x80030A44) | 0x80000000u;
    for (int i = 0; i < nt; i++) if (task_cimg(r, size, tasks[i]) == vi) return i;
    uint32_t last = rd32(r, 0x80034460);
    for (int i = 0; i < nt; i++) if (tasks[i] != last) return i;
    return 0;
}

/* ---- PNG writer (zlib) ---- */
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
typedef struct { uint8_t *p; size_t n, cap; } Buf;
static void buf_put(Buf *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) { b->cap = (b->n + n) * 2 + 4096; b->p = realloc(b->p, b->cap); }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void chunk(Buf *f, const char *type, const uint8_t *data, uint32_t n)
{
    uint8_t h[8]; put32(h, n); memcpy(h + 4, type, 4);
    buf_put(f, h, 8);
    if (n) buf_put(f, data, n);
    uLong crc = crc32(0, (const Bytef *)type, 4);
    if (n) crc = crc32(crc, data, n);
    uint8_t c[4]; put32(c, (uint32_t)crc); buf_put(f, c, 4);
}
/* RGBA8 -> PNG bytes (malloc'd in b->p) */
static void png_encode(Buf *f, const uint8_t *rgba, uint32_t w, uint32_t h)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    buf_put(f, sig, 8);
    uint8_t ihdr[13]; put32(ihdr, w); put32(ihdr + 4, h);
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    chunk(f, "IHDR", ihdr, 13);
    size_t raw_n = (size_t)(w * 4 + 1) * h;
    uint8_t *raw = malloc(raw_n);
    for (uint32_t y = 0; y < h; y++) {
        raw[y * (w * 4 + 1)] = 0;
        memcpy(raw + y * (w * 4 + 1) + 1, rgba + (size_t)y * w * 4, w * 4);
    }
    uLongf zn = compressBound(raw_n);
    uint8_t *z = malloc(zn);
    compress2(z, &zn, raw, raw_n, 6);
    chunk(f, "IDAT", z, (uint32_t)zn);
    chunk(f, "IEND", NULL, 0);
    free(raw); free(z);
}
static int write_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h)
{
    Buf b = { 0 };
    png_encode(&b, rgba, w, h);
    FILE *f = fopen(path, "wb");
    if (!f) { free(b.p); return -1; }
    fwrite(b.p, 1, b.n, f);
    fclose(f);
    free(b.p);
    return 0;
}

static void jstr(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) { if (*s == '"' || *s == '\\') fputc('\\', f); fputc(*s, f); }
    fputc('"', f);
}

static void write_outputs(const char *dir, const char *dump, uint32_t task, const RdlFrame *fr)
{
    char p[1024];
    snprintf(p, sizeof p, "mkdir -p '%s'", dir);
    if (system(p) != 0) fprintf(stderr, "cannot create %s\n", dir);
    snprintf(p, sizeof p, "%s/tex", dir); mkdir(p, 0755);
    for (uint32_t i = 0; i < fr->ntextures; i++) {
        const RdlTexture *t = &fr->textures[i];
        snprintf(p, sizeof p, "%s/tex/%016llX.png", dir, (unsigned long long)t->key);
        write_png(p, t->rgba, t->w, t->h);
    }
    snprintf(p, sizeof p, "%s/verts.bin", dir);
    FILE *vb = fopen(p, "wb");
    for (uint32_t i = 0; i < fr->nverts; i++) {
        const RdlVertex *v = &fr->verts[i];
        fwrite(v->pos, 4, 4, vb); fwrite(v->st, 4, 2, vb); fwrite(v->world, 4, 3, vb); fwrite(v->rgba, 1, 4, vb);
    }
    fclose(vb);
    snprintf(p, sizeof p, "%s/frame.json", dir);
    FILE *f = fopen(p, "w");
    fprintf(f, "{\n \"dump\": "); jstr(f, dump);
    fprintf(f, ",\n \"task\": \"%08X\", \"dl_start\": \"%08X\", \"fb\": [%u, %u],\n", task, fr->dl_start, fr->fb_w, fr->fb_h);
    fprintf(f, " \"viewport\": {\"scale\": [%d,%d,%d,%d], \"trans\": [%d,%d,%d,%d]},\n",
            fr->vp_scale[0], fr->vp_scale[1], fr->vp_scale[2], fr->vp_scale[3],
            fr->vp_trans[0], fr->vp_trans[1], fr->vp_trans[2], fr->vp_trans[3]);
    const RdlStats *s = &fr->stats;
    fprintf(f, " \"stats\": {\"cmds\": %u, \"dl_calls\": %u, \"dl_branches\": %u, \"culldl_tested\": %u, \"culldl_culled\": %u, "
               "\"vtx_loaded\": %u, \"tris_in\": %u, \"tris_culled_face\": %u, \"tris_offscreen\": %u, \"mtx_loads\": %u, "
               "\"tmem_loadblock\": %u, \"tmem_loadtile\": %u, \"tmem_loadtlut\": %u, \"texrects\": %u, \"fillrects\": %u, "
               "\"unknown_ops\": %u, \"errors\": %u, \"first_error\": ",
            s->cmds, s->dl_calls, s->dl_branches, s->culldl_tested, s->culldl_culled, s->vtx_loaded, s->tris_in,
            s->tris_culled_face, s->tris_offscreen, s->mtx_loads, s->tmem_loadblock, s->tmem_loadtile, s->tmem_loadtlut,
            s->texrects, s->fillrects, s->unknown_ops, s->errors);
    jstr(f, s->first_error);
    fprintf(f, ",\n  \"ops\": {");
    int first = 1;
    for (int op = 0; op < 256; op++) if (s->op_count[op]) {
        fprintf(f, "%s\"%02X %s\": %u", first ? "" : ", ", op, rdl_op_name((uint8_t)op), s->op_count[op]);
        first = 0;
    }
    fprintf(f, "}},\n \"textures\": [\n");
    for (uint32_t i = 0; i < fr->ntextures; i++) {
        const RdlTexture *t = &fr->textures[i];
        fprintf(f, "  {\"key\": \"%016llX\", \"w\": %u, \"h\": %u, \"fmt\": %u, \"siz\": %u, \"tlut\": %u, "
                   "\"mode_s\": %u, \"mode_t\": %u, \"src\": \"%08X\", \"tlut_src\": \"%08X\", \"rice_crc\": \"%08X\", \"uses\": %u}%s\n",
                (unsigned long long)t->key, t->w, t->h, t->fmt, t->siz, t->tlut_type, t->mode_s, t->mode_t, t->src,
                t->tlut_src, t->rice_crc, t->uses, i + 1 < fr->ntextures ? "," : "");
    }
    fprintf(f, " ],\n \"objects\": [\n");
    int fo = 1;
    for (uint32_t i = 0; i < fr->nobjects; i++) {
        const RdlObject *o = &fr->objects[i];
        if (!o->draws) continue;
        fprintf(f, "%s  {\"idx\": %u, \"name\": \"%s\", \"entry\": \"%08X\", \"source\": \"%s\", \"draws\": %u, \"lods\": [",
                fo ? "" : ",\n", i, o->name, o->entry, o->source == RDL_OBJSRC_EMIT ? "emit" : o->source == RDL_OBJSRC_DRIVER ? "driver" : "scan", o->draws);
        for (int l = 0; l < 8 && o->cmds[l]; l++)
            fprintf(f, "%s{\"cmds\": \"%08X\", \"dist\": %.3f}", l ? ", " : "", o->cmds[l], o->dist[l]);
        fprintf(f, "]}");
        fo = 0;
    }
    fprintf(f, "\n ],\n \"objects_indexed\": %u,\n \"object_calls\": [", fr->nobjects);
    for (uint32_t i = 0; i < fr->nobj_calls; i++)
        fprintf(f, "%s\"%s\"", i ? ", " : "", fr->objects[fr->obj_calls[i]].name);
    fprintf(f, "],\n \"calls\": [\n");
    for (uint32_t i = 0; i < fr->ncalls; i++) {
        const RdlObjCall *c = &fr->calls[i];
        fprintf(f, "  {\"object\": \"%s\", \"source\": \"%s\", \"lod\": %d, \"stream\": \"%08X\", \"dl\": \"%08X\", "
                   "\"first_draw\": %u, \"ndraws\": %u, \"mv_t\": [%.3f, %.3f, %.3f]}%s\n",
                fr->objects[c->object_idx].name, fr->objects[c->object_idx].source == RDL_OBJSRC_EMIT ? "emit" : fr->objects[c->object_idx].source == RDL_OBJSRC_DRIVER ? "driver" : "scan",
                c->lod, c->stream, c->dl_addr, c->first_draw, c->ndraws, c->mv[3][0], c->mv[3][1], c->mv[3][2],
                i + 1 < fr->ncalls ? "," : "");
    }
    fprintf(f, " ],\n \"draws\": [\n");
    for (uint32_t i = 0; i < fr->ndraws; i++) {
        const RdlDraw *d = &fr->draws[i];
        char cs[200], bs[128];
        rdl_combiner_str(d->comb_w0, d->comb_w1, cs, sizeof cs);
        rdl_blender_str(d->om_l, bs, sizeof bs);
        fprintf(f, "  {\"kind\": %d, \"first\": %u, \"n\": %u, \"dl\": \"%08X\", \"geom\": \"%08X\", \"tex_on\": %u, "
                   "\"tex_tile\": %u, \"tex_scale\": [%.6f, %.6f], \"om_h\": \"%08X\", \"om_l\": \"%08X\", "
                   "\"comb\": [\"%06X\", \"%08X\"], \"comb_str\": ",
                d->kind, d->first_vertex, d->nverts, d->dl_addr, d->geom, d->tex_on, d->tex_tile,
                d->tex_scale[0], d->tex_scale[1], d->om_h, d->om_l, d->comb_w0, d->comb_w1);
        jstr(f, cs);
        fprintf(f, ", \"blend_str\": "); jstr(f, bs);
        fprintf(f, ", \"prim\": [%u,%u,%u,%u], \"env\": [%u,%u,%u,%u], \"fogc\": [%u,%u,%u,%u], \"blendc\": [%u,%u,%u,%u], "
                   "\"fill\": \"%08X\", \"prim_lod\": %u, \"prim_z\": %u, \"scissor\": [%u,%u,%u,%u], \"cimg\": \"%08X\", \"cimg_w\": %u, ",
                d->prim[0], d->prim[1], d->prim[2], d->prim[3], d->env[0], d->env[1], d->env[2], d->env[3],
                d->fogc[0], d->fogc[1], d->fogc[2], d->fogc[3], d->blend[0], d->blend[1], d->blend[2], d->blend[3],
                d->fill, d->prim_lod, d->prim_z, d->scissor[0], d->scissor[1], d->scissor[2], d->scissor[3], d->cimg, d->cimg_w);
        fprintf(f, "\"tiles\": [");
        for (int k = 0; k < d->ntiles; k++) {
            const RdlTile *t = &d->tile[k];
            fprintf(f, "%s{\"fmt\": %u, \"siz\": %u, \"line\": %u, \"tmem\": %u, \"pal\": %u, \"cms\": %u, \"cmt\": %u, "
                       "\"masks\": %u, \"maskt\": %u, \"shifts\": %u, \"shiftt\": %u, \"uls\": %u, \"ult\": %u, \"lrs\": %u, \"lrt\": %u}",
                    k ? ", " : "", t->fmt, t->siz, t->line, t->tmem, t->pal, t->cms, t->cmt, t->masks, t->maskt,
                    t->shifts, t->shiftt, t->uls, t->ult, t->lrs, t->lrt);
        }
        fprintf(f, "], \"tex\": [");
        for (int k = 0; k < d->ntiles; k++) fprintf(f, "%s%d", k ? ", " : "", d->tex[k]);
        fprintf(f, "], \"tex_level\": %u, \"texprog\": \"%08X\", \"object\": \"%08X\", \"object_name\": ",
                d->tex_level, d->texprog, d->object);
        jstr(f, d->object_idx >= 0 ? fr->objects[d->object_idx].name : "");
        fprintf(f, ", \"lod\": %d, \"call\": %d}%s\n", d->lod, d->call, i + 1 < fr->ndraws ? "," : "");
    }
    fprintf(f, " ]\n}\n");
    fclose(f);
}


/* ---- GLB export of one object call ----------------------
 * Writes the game's own geometry of call `ci` as a glTF 2.0 binary in OBJECT
 * space (world = v * MV, so v = world * MV^-1), one primitive per draw, the
 * draw's TEXEL0 texture embedded as PNG, COLOR_0 = the shade colour the RSP
 * produced (lit / vertex colour; alpha 1 where the alpha carried fog), UV in
 * the decoded texture's normalized space (tile shift/uls and the bilinear
 * half-texel already applied). Material extras carry rhle_draw = draw index
 * within the call, so the renderer applies that draw's combiner/render mode.
 * This is the round-trip fixture of the substitution path: substituting an
 * object with its own export must reproduce the original frame. */
static int inv4(const float m[4][4], float o[4][4])
{
    double a[4][8];
    for (int i = 0; i < 4; i++) for (int j = 0; j < 8; j++) a[i][j] = j < 4 ? m[i][j] : (j - 4 == i);
    for (int c = 0; c < 4; c++) {
        int pv = c;
        for (int r = c + 1; r < 4; r++) if (fabs(a[r][c]) > fabs(a[pv][c])) pv = r;
        if (fabs(a[pv][c]) < 1e-12) return -1;
        for (int j = 0; j < 8; j++) { double t = a[c][j]; a[c][j] = a[pv][j]; a[pv][j] = t; }
        double d = a[c][c];
        for (int j = 0; j < 8; j++) a[c][j] /= d;
        for (int r = 0; r < 4; r++) if (r != c) {
            double k = a[r][c];
            for (int j = 0; j < 8; j++) a[r][j] -= k * a[c][j];
        }
    }
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) o[i][j] = (float)a[i][j + 4];
    return 0;
}
static float shiftf(int sh) { return sh == 0 ? 1.f : sh <= 10 ? 1.f / (float)(1 << sh) : (float)(1 << (16 - sh)); }

static int export_glb(const RdlFrame *fr, uint32_t ci, const char *path)
{
    const RdlObjCall *c = &fr->calls[ci];
    float inv[4][4];
    if (inv4(c->mv, inv)) { fprintf(stderr, "export: singular MV\n"); return -1; }
    Buf bin = { 0 }, js = { 0 };
    char tmp[4096];
#define JS(...) do { int _n = snprintf(tmp, sizeof tmp, __VA_ARGS__); buf_put(&js, tmp, (size_t)_n); } while (0)
    /* per draw: accessor block of 3 (pos, uv, col), buffer views of 3 + image view */
    int nprim = 0;
    uint32_t prim_draw[256]; size_t view_off[256][4]; size_t view_len[256][4]; uint32_t prim_n[256];
    float bmin[256][3], bmax[256][3];
    int prim_tex[256]; size_t img_off[256], img_len[256];
    for (uint32_t k = 0; k < c->ndraws && nprim < 256; k++) {
        const RdlDraw *d = &fr->draws[c->first_draw + k];
        if (d->kind != RDL_KIND_TRIS || d->nverts == 0) continue;
        int t = d->tex[0];
        const RdlTexture *tx = (t >= 0 && fr->textures[t].ok) ? &fr->textures[t] : NULL;
        int lin = ((d->om_h >> 12) & 3) == 2 && ((d->om_h >> 20) & 3) != 2;
        float sh_s = shiftf(d->tile[0].shifts), sh_t = shiftf(d->tile[0].shiftt);
        float uls = d->tile[0].uls / 4.f, ult = d->tile[0].ult / 4.f;
        int p = nprim++;
        prim_draw[p] = k; prim_n[p] = d->nverts; prim_tex[p] = tx ? t : -1;
        for (int a = 0; a < 3; a++) { bmin[p][a] = 1e30f; bmax[p][a] = -1e30f; }
        while (bin.n & 3) buf_put(&bin, "", 1);
        view_off[p][0] = bin.n;
        for (uint32_t v = 0; v < d->nverts; v++) {
            const RdlVertex *vx = &fr->verts[d->first_vertex + v];
            float w[4] = { vx->world[0], vx->world[1], vx->world[2], 1.f }, o[3];
            for (int j = 0; j < 3; j++) o[j] = w[0] * inv[0][j] + w[1] * inv[1][j] + w[2] * inv[2][j] + w[3] * inv[3][j];
            for (int a = 0; a < 3; a++) { if (o[a] < bmin[p][a]) bmin[p][a] = o[a]; if (o[a] > bmax[p][a]) bmax[p][a] = o[a]; }
            buf_put(&bin, o, 12);
        }
        view_len[p][0] = bin.n - view_off[p][0];
        view_off[p][1] = bin.n;
        for (uint32_t v = 0; v < d->nverts; v++) {
            const RdlVertex *vx = &fr->verts[d->first_vertex + v];
            float uv[2] = { 0, 0 };
            if (tx) {
                uv[0] = (vx->st[0] * sh_s - uls + (lin ? 0.5f : 0.f)) / (float)tx->w;
                uv[1] = (vx->st[1] * sh_t - ult + (lin ? 0.5f : 0.f)) / (float)tx->h;
            }
            buf_put(&bin, uv, 8);
        }
        view_len[p][1] = bin.n - view_off[p][1];
        view_off[p][2] = bin.n;
        for (uint32_t v = 0; v < d->nverts; v++) {
            const RdlVertex *vx = &fr->verts[d->first_vertex + v];
            float col[4] = { vx->rgba[0] / 255.f, vx->rgba[1] / 255.f, vx->rgba[2] / 255.f,
                             (d->geom & 0x10000) ? 1.f : vx->rgba[3] / 255.f };
            buf_put(&bin, col, 16);
        }
        view_len[p][2] = bin.n - view_off[p][2];
        img_off[p] = img_len[p] = 0;
        if (tx) {
            int dup = -1;
            for (int q = 0; q < p; q++) if (prim_tex[q] == t) { dup = q; break; }
            if (dup >= 0) { img_off[p] = img_off[dup]; img_len[p] = img_len[dup]; }
            else {
                while (bin.n & 3) buf_put(&bin, "", 1);
                img_off[p] = bin.n;
                png_encode(&bin, tx->rgba, tx->w, tx->h);
                img_len[p] = bin.n - img_off[p];
            }
        }
    }
    while (bin.n & 3) buf_put(&bin, "", 1);
    const char *name = fr->objects[c->object_idx].name;
    JS("{\"asset\":{\"version\":\"2.0\",\"generator\":\"rdl_dump --export-glb\"},"
       "\"extras\":{\"rhle_object\":\"%s\",\"rhle_lod\":%d},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
       "\"nodes\":[{\"mesh\":0,\"name\":\"%s\"}],\"meshes\":[{\"name\":\"%s\",\"primitives\":[", name, c->lod, name, name);
    for (int p = 0; p < nprim; p++)
        JS("%s{\"attributes\":{\"POSITION\":%d,\"TEXCOORD_0\":%d,\"COLOR_0\":%d},\"material\":%d}", p ? "," : "", 3 * p, 3 * p + 1, 3 * p + 2, p);
    JS("]}],\"materials\":[");
    for (int p = 0; p < nprim; p++) {
        JS("%s{\"name\":\"draw%u\",\"extras\":{\"rhle_draw\":%u},\"pbrMetallicRoughness\":{", p ? "," : "", prim_draw[p], prim_draw[p]);
        if (prim_tex[p] >= 0) JS("\"baseColorTexture\":{\"index\":%d},", p);
        JS("\"metallicFactor\":0,\"roughnessFactor\":1}}");
    }
    JS("],\"accessors\":[");
    for (int p = 0; p < nprim; p++)
        JS("%s{\"bufferView\":%d,\"componentType\":5126,\"count\":%u,\"type\":\"VEC3\",\"min\":[%g,%g,%g],\"max\":[%g,%g,%g]},"
           "{\"bufferView\":%d,\"componentType\":5126,\"count\":%u,\"type\":\"VEC2\"},"
           "{\"bufferView\":%d,\"componentType\":5126,\"count\":%u,\"type\":\"VEC4\"}",
           p ? "," : "", 4 * p, prim_n[p], bmin[p][0], bmin[p][1], bmin[p][2], bmax[p][0], bmax[p][1], bmax[p][2],
           4 * p + 1, prim_n[p], 4 * p + 2, prim_n[p]);
    JS("],\"bufferViews\":[");
    for (int p = 0; p < nprim; p++)
        JS("%s{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu},{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu},"
           "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu},{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu}",
           p ? "," : "", view_off[p][0], view_len[p][0], view_off[p][1], view_len[p][1], view_off[p][2], view_len[p][2],
           img_len[p] ? img_off[p] : view_off[p][0], img_len[p] ? img_len[p] : view_len[p][0]);
    JS("],\"images\":[");
    for (int p = 0; p < nprim; p++) JS("%s{\"bufferView\":%d,\"mimeType\":\"image/png\"}", p ? "," : "", 4 * p + 3);
    JS("],\"samplers\":[");
    for (int p = 0; p < nprim; p++) {
        const RdlDraw *d = &fr->draws[c->first_draw + prim_draw[p]];
        int t = prim_tex[p];
        int ms = t >= 0 ? fr->textures[t].mode_s : 2, mt = t >= 0 ? fr->textures[t].mode_t : 2;
        int lin = ((d->om_h >> 12) & 3) == 2;
        static const int wrapc[3] = { 10497, 33648, 33071 };
        JS("%s{\"magFilter\":%d,\"minFilter\":%d,\"wrapS\":%d,\"wrapT\":%d}", p ? "," : "", lin ? 9729 : 9728, lin ? 9729 : 9728,
           wrapc[ms % 3], wrapc[mt % 3]);
    }
    JS("],\"textures\":[");
    for (int p = 0; p < nprim; p++) JS("%s{\"source\":%d,\"sampler\":%d}", p ? "," : "", p, p);
    JS("],\"buffers\":[{\"byteLength\":%zu}]}", bin.n);
#undef JS
    while (js.n & 3) buf_put(&js, " ", 1);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return -1; }
    uint32_t hdr[3] = { 0x46546C67u, 2, (uint32_t)(12 + 8 + js.n + 8 + bin.n) };
    fwrite(hdr, 4, 3, f);
    uint32_t ch[2] = { (uint32_t)js.n, 0x4E4F534Au };
    fwrite(ch, 4, 2, f); fwrite(js.p, 1, js.n, f);
    uint32_t cb[2] = { (uint32_t)bin.n, 0x004E4942u };
    fwrite(cb, 4, 2, f); fwrite(bin.p, 1, bin.n, f);
    fclose(f);
    free(js.p); free(bin.p);
    printf("exported %s LOD%d (call %u, %d primitives) -> %s\n", name, c->lod, ci, nprim, path);
    return 0;
}

/* ---- draw-driver identity check --------------------------------------------
 * Every call attributed by the driver map must be a level the decompiled LOD
 * select (tools/track/mirror trk_node_lod_select, 0x8009C8F0 front half) chooses
 * for some scene node of that model in this frame. Run on a private copy of
 * the RDRAM (the LOD select writes its distance global). */
#include "../track/mirror/track_render.h"
static void driver_check(const uint8_t *r, uint32_t size, const RdlFrame *fr, const char *json_path)
{
    uint8_t *img = malloc(0x800000);
    memcpy(img, r, size < 0x800000 ? size : 0x800000);
    trk_mem_attach(img);
    uint32_t drv = 0, scan = 0, ok = 0, bad = 0, other = 0;   /* other: disagreeing calls that are not wheel/SHEEN child nodes */
    /* active viewports = distinct N64 viewports among the frame's object calls
     * (battle split screen: 2); camera k drives viewport k */
    int nvp = 0; int16_t vps[4][8];
    for (uint32_t i = 0; i < fr->ncalls && nvp < 4; i++) {
        int16_t v[8];
        memcpy(v, fr->calls[i].vp_scale, 8); memcpy(v + 4, fr->calls[i].vp_trans, 8);
        int seen = 0;
        for (int k = 0; k < nvp; k++) if (!memcmp(vps[k], v, sizeof v)) seen = 1;
        if (!seen) memcpy(vps[nvp++], v, sizeof v);
    }
    if (nvp == 0) nvp = 1;
    for (uint32_t i = 0; i < fr->ncalls; i++) {
        const RdlObjCall *c = &fr->calls[i];
        const RdlObject *o = &fr->objects[c->object_idx];
        if (o->source < RDL_OBJSRC_DRIVER) { scan++; continue; }
        drv++;
        int match = 0;
        for (uint32_t n = 0; n < 2048 && !match; n++) {
            uint32_t node = TRK_NODES + n * TRK_NODE_STRIDE;
            int zero = 1;
            for (uint32_t k = 0; k < TRK_NODE_STRIDE; k += 4) if (trk_r32(node + k)) { zero = 0; break; }
            if (zero) break;
            uint16_t id = trk_r16(node + 0x14);
            uint32_t tab = trk_r32(TRK_MODEL_TABS + (uint32_t)(id >> 10) * 8);
            if ((tab >> 24) != 0x80) continue;
            if ((tab + (uint32_t)(id & 0x3FF) * 0x58) != o->entry) continue;
            uint32_t obj = trk_r32(node + 8);
            if (obj < 0x80000000u || obj >= 0x80800000u) continue;
            /* any viewport camera (battle split screen draws the scene once per viewport) */
            for (int vp = 0; vp < nvp && !match; vp++) {
                int32_t lv = -1; float dist = 0;
                uint32_t dl = trk_node_lod_select(node, vp, &lv, &dist);
                if (dl == c->stream) match = 1;
                else if (trk_r32(node) & 4) match = (lv == c->lod);   /* forced-LOD helper nodes */
            }
        }
        if (match) ok++; else {
            bad++;
            if (getenv("RDL_VERBOSE")) printf("  disagree: %s lod %d stream %08X\n", o->name, c->lod, c->stream);
            if (!strstr(o->name, "WHEEL") && !strstr(o->name, "SHEEN")) other++;
        }
    }
    printf("driver identity: %u calls by driver map (%u agree with the decompiled LOD select, %u not), %u calls by OBHD scan\n",
           drv, ok, bad, scan);
    if (json_path) {
        FILE *f = fopen(json_path, "w");
        if (f) { fprintf(f, "{\"driver_calls\": %u, \"lod_select_agree\": %u, \"lod_select_disagree\": %u, \"disagree_not_child\": %u, \"scan_calls\": %u}\n",
                         drv, ok, bad, other, scan); fclose(f); }
    }
    free(img);
}

/* ---- widescreen audit of the game-side scenery mask ------------------------
 * The CPU-side per-road-stretch scenery mask (0x8009EBC0, trk_scenery_cull)
 * clears node flag bit31 only for scenery the stretch's 4:3 view can see.
 * Count scenery nodes the mask hides whose origin lies inside the widened
 * frustum but outside the 4:3 one (within their model's cull distance): what
 * trk_scenery_cull(vp, eye, force_all = RdlHostView.scenery_force_all) would
 * bring back. Camera: P of the frame's first object call (projection x camera
 * rotation) and the translation (pos - eye) * 16 the matrix builders use. */
/* the host view's scenery decision over the dump memory (the native one is rdl_hostcull.c, which reads the game's state) */
static int dump_host_scenery_cull(int vp, const float eye[3])
{
    const RdlHostView *v = rdl_host_view();
    int force = v->aspect > 4.0f / 3.0f + 1e-4f && v->scenery_force_all;

    return trk_scenery_cull_mirror(vp, eye, force);
}

static void ws_audit(const uint8_t *r, uint32_t size, const RdlFrame *fr, float k, const char *json_path)
{
    if (!fr->ncalls) { printf("ws-audit: no object calls\n"); return; }
    uint8_t *img = malloc(0x800000);
    memcpy(img, r, size < 0x800000 ? size : 0x800000);
    trk_mem_attach(img);
    const float (*P)[4] = fr->calls[0].proj;
    float eye[3];
    for (int a = 0; a < 3; a++) eye[a] = trk_rf(TRK_CAMERAS + 0x24 + 4 * (uint32_t)a);
    int track = (int8_t)trk_r8(TRK_TRACK_INDEX);
    int cnt = (track >= 0 && track < 19) ? trk_r8(TRK_SCENERY_CNT + (uint32_t)track) : 0;
    uint32_t first = TRK_NODES + (uint32_t)(int32_t)trk_rs16(TRK_SCENERY_FIRST) * TRK_NODE_STRIDE;
    int masked = 0, in43 = 0, in_wide_only = 0, enabled = 0;
    for (int i = 0; i < cnt; i++) {
        uint32_t node = first + (uint32_t)i * TRK_NODE_STRIDE;
        uint32_t fl = trk_r32(node);
        if (!(fl & 0x80000000u)) { enabled++; continue; }
        masked++;
        uint32_t obj = trk_r32(node + 8);
        if (obj < 0x80000000u || obj >= 0x80800000u) continue;
        float v[4] = { (trk_rf(obj + 0x24) - eye[0]) * 16, (trk_rf(obj + 0x28) - eye[1]) * 16, (trk_rf(obj + 0x2C) - eye[2]) * 16, 1 };
        float c[4];
        for (int j = 0; j < 4; j++) c[j] = v[0] * P[0][j] + v[1] * P[1][j] + v[2] * P[2][j] + v[3] * P[3][j];
        if (c[3] <= 0 || c[2] > c[3] || fabsf(c[1]) > c[3]) continue;
        if (fabsf(c[0]) <= c[3]) in43++;
        else if (fabsf(c[0]) <= c[3] * k) in_wide_only++;
    }
    /* the parameter path: host view wider than 4:3 -> the ROM mask with force_all */
    RdlHostView hv = { 16.f / 9.f, 1, 0 };
    rdl_set_host_view(&hv);
    dump_host_scenery_cull(0, eye);
    int after = 0;
    for (int i = 0; i < cnt; i++) if (trk_r32(first + (uint32_t)i * TRK_NODE_STRIDE) & 0x80000000u) after++;
    RdlHostView v43 = { 4.f / 3.f, 1, 0 };
    rdl_set_host_view(&v43);           /* 4:3: must be the ROM's own mask again */
    dump_host_scenery_cull(0, eye);
    int back = 0;
    for (int i = 0; i < cnt; i++) if (trk_r32(first + (uint32_t)i * TRK_NODE_STRIDE) & 0x80000000u) back++;
    rdl_set_host_view(NULL);
    printf("ws-audit (x%.3f): scenery nodes %d (mask on %d, off %d); masked with origin in 4:3 frustum %d, "
           "in the widened frustum only %d; host 16:9 path -> %d masked, host 4:3 path -> %d masked\n",
           k, cnt, enabled, masked, in43, in_wide_only, after, back);
    if (json_path) {
        FILE *f2 = fopen(json_path, "w");
        if (f2) { fprintf(f2, "{\"clip_x\": %.4f, \"scenery\": %d, \"enabled\": %d, \"masked\": %d, \"masked_in_43\": %d, \"masked_in_wide_only\": %d, "
                          "\"host169_masked\": %d, \"host43_masked\": %d}\n", k, cnt, enabled, masked, in43, in_wide_only, after, back); fclose(f2); }
        json_path = NULL;
    }
    if (json_path) {
        FILE *f = fopen(json_path, "w");
        if (f) { fprintf(f, "{\"clip_x\": %.4f, \"scenery\": %d, \"enabled\": %d, \"masked\": %d, \"masked_in_43\": %d, \"masked_in_wide_only\": %d}\n",
                         k, cnt, enabled, masked, in43, in_wide_only); fclose(f); }
    }
    free(img);
}

static void summary(const char *dump, uint32_t task, const RdlFrame *fr)
{
    uint32_t tri_draws = 0, rect_draws = 0, fill_draws = 0, tris = 0, obj_draws = 0, objs = 0;
    for (uint32_t i = 0; i < fr->ndraws; i++) {
        const RdlDraw *d = &fr->draws[i];
        if (d->kind == RDL_KIND_TRIS) { tri_draws++; tris += d->nverts / 3; }
        else if (d->kind == RDL_KIND_TEXRECT) rect_draws++;
        else fill_draws++;
        if (d->object_idx >= 0) obj_draws++;
    }
    for (uint32_t i = 0; i < fr->nobjects; i++) if (fr->objects[i].draws) objs++;
    printf("%s task %08X dl %08X fb %ux%u: cmds %u, draws %u (tri %u / texrect %u / fill %u), tris %u, "
           "textures %u, objects %u (%u draws), culldl %u/%u, errors %u%s%s\n",
           dump, task, fr->dl_start, fr->fb_w, fr->fb_h, fr->stats.cmds, fr->ndraws, tri_draws, rect_draws, fill_draws,
           tris, fr->ntextures, objs, obj_draws, fr->stats.culldl_culled, fr->stats.culldl_tested, fr->stats.errors,
           fr->stats.errors ? " first: " : "", fr->stats.first_error);
}

/* ---- census across dumps ---- */
typedef struct { uint64_t k; uint32_t n; uint32_t files; int last_file; } Cnt;
typedef struct { Cnt *e; uint32_t n, cap; } Set;
static void set_add(Set *s, uint64_t k, int file)
{
    for (uint32_t i = 0; i < s->n; i++) if (s->e[i].k == k) {
        s->e[i].n++;
        if (s->e[i].last_file != file) { s->e[i].files++; s->e[i].last_file = file; }
        return;
    }
    if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 64; s->e = realloc(s->e, s->cap * sizeof *s->e); }
    s->e[s->n++] = (Cnt){ k, 1, 1, file };
}
static int cnt_desc(const void *a, const void *b) { const Cnt *x = a, *y = b; return x->n < y->n ? 1 : x->n > y->n ? -1 : 0; }

/* pipeline keys (combiner w0/w1, cycle type, render mode) for the shader
 * generator tools/render/gen_combiners.py */
typedef struct { uint32_t w0, w1, cyc, oml, kind, n; } Key;
static Key *g_keys; static uint32_t g_nkeys, g_capkeys;
static void key_add(const RdlDraw *d)
{
    uint32_t cyc = (d->om_h >> 20) & 3, oml = d->om_l & 0xFFFFFFF8u, kind = (uint32_t)d->kind;
    for (uint32_t i = 0; i < g_nkeys; i++) {
        Key *k = &g_keys[i];
        if (k->w0 == d->comb_w0 && k->w1 == d->comb_w1 && k->cyc == cyc && k->oml == oml && k->kind == kind) { k->n++; return; }
    }
    if (g_nkeys == g_capkeys) { g_capkeys = g_capkeys ? g_capkeys * 2 : 64; g_keys = realloc(g_keys, g_capkeys * sizeof *g_keys); }
    g_keys[g_nkeys++] = (Key){ d->comb_w0, d->comb_w1, cyc, oml, kind, 1 };
}

static int census(const char *out, int nfiles, char **files)
{
    uint64_t ops[256] = { 0 };
    uint32_t op_files[256] = { 0 };
    Set comb = { 0 }, oml = { 0 }, omh_cyc = { 0 }, texfmt = { 0 }, geom = { 0 }, blend = { 0 };
    uint64_t tot_draws = 0, tot_tris = 0, tot_rects = 0, tot_fills = 0, tot_err = 0, tot_unknown = 0;
    int frames = 0;
    FILE *f = fopen(out, "w");
    if (!f) { perror(out); return 1; }
    fprintf(f, "# F3DEX2 frame-DL census (tools/render/rdl_dump --census)\n\n");
    fprintf(f, "| dump | task | cmds | draws | tris | texrects | fillrects | textures | objects | errors |\n|---|---|---|---|---|---|---|---|---|---|\n");
    for (int fi = 0; fi < nfiles; fi++) {
        uint32_t size;
        uint8_t *r = load_dump(files[fi], &size);
        if (!r) continue;
        uint32_t tasks[4];
        RdlMemory *mem = rdl_mem_from_image(r, size);
        int nt = rdl_find_gfx_tasks(mem, tasks);
        uint8_t seen[256] = { 0 };
        for (int ti = 0; ti < nt; ti++) {
            uint32_t dp, ds;
            rdl_task_dl(mem, tasks[ti], &dp, &ds, NULL, NULL);
            RdlParams p = { mem, dp, 1, 1, 0, NULL, 0, 0, NULL, 0, 0, 0, 0, 0, NULL, 0, 0 };
            RdlFrame fr;
            rdl_run_frame(&p, &fr);
            frames++;
            uint32_t tris = 0, nobj = 0;
            for (uint32_t i = 0; i < fr.nobjects; i++) if (fr.objects[i].draws) nobj++;
            for (uint32_t i = 0; i < fr.ndraws; i++) {
                const RdlDraw *d = &fr.draws[i];
                if (d->kind == RDL_KIND_TRIS) tris += d->nverts / 3;
                if (d->kind == RDL_KIND_TEXRECT) tot_rects++;
                if (d->kind == RDL_KIND_FILLRECT) tot_fills++;
                set_add(&comb, ((uint64_t)d->comb_w0 << 32) | d->comb_w1, fi);
                key_add(d);
                set_add(&oml, d->om_l, fi);
                set_add(&omh_cyc, d->om_h, fi);
                set_add(&geom, d->geom, fi);
                set_add(&blend, d->om_l & 0xFFFFFFF8u, fi);
                for (int k = 0; k < d->ntiles; k++) if (d->tex[k] >= 0) {
                    const RdlTexture *t = &fr.textures[d->tex[k]];
                    set_add(&texfmt, ((uint64_t)(t->tlut_type ? 2 : t->fmt) << 16) | ((uint64_t)t->siz << 8) | t->tlut_type, fi);
                }
            }
            tot_draws += fr.ndraws; tot_tris += tris; tot_err += fr.stats.errors; tot_unknown += fr.stats.unknown_ops;
            for (int op = 0; op < 256; op++) if (fr.stats.op_count[op]) { ops[op] += fr.stats.op_count[op]; seen[op] = 1; }
            const char *base = strrchr(files[fi], '/');
            fprintf(f, "| %s | %08X | %u | %u | %u | %u | %u | %u | %u | %u%s%s |\n", base ? base + 1 : files[fi], tasks[ti],
                    fr.stats.cmds, fr.ndraws, tris, fr.stats.texrects, fr.stats.fillrects, fr.ntextures, nobj, fr.stats.errors,
                    fr.stats.errors ? " " : "", fr.stats.first_error);
            rdl_frame_free(&fr);
        }
        for (int op = 0; op < 256; op++) op_files[op] += seen[op];
        rdl_mem_free(mem);
        free(r);
    }
    fprintf(f, "\n%d frames, %llu draws, %llu tris, %llu texrects, %llu fillrects, %llu errors, %llu unknown opcodes.\n\n",
            frames, (unsigned long long)tot_draws, (unsigned long long)tot_tris, (unsigned long long)tot_rects,
            (unsigned long long)tot_fills, (unsigned long long)tot_err, (unsigned long long)tot_unknown);
    fprintf(f, "## Opcodes executed\n\n| op | name | executed | dumps |\n|---|---|---|---|\n");
    for (int op = 0; op < 256; op++) if (ops[op])
        fprintf(f, "| %02X | %s | %llu | %u |\n", op, rdl_op_name((uint8_t)op), (unsigned long long)ops[op], op_files[op]);
    qsort(comb.e, comb.n, sizeof *comb.e, cnt_desc);
    fprintf(f, "\n## Combiner modes (G_SETCOMBINE) per draw: %u unique\n\n| w0 | w1 | draws | dumps | formula |\n|---|---|---|---|---|\n", comb.n);
    for (uint32_t i = 0; i < comb.n; i++) {
        char cs[200];
        rdl_combiner_str((uint32_t)(comb.e[i].k >> 32), (uint32_t)comb.e[i].k, cs, sizeof cs);
        fprintf(f, "| %06X | %08X | %u | %u | `%s` |\n", (uint32_t)(comb.e[i].k >> 32), (uint32_t)comb.e[i].k, comb.e[i].n, comb.e[i].files, cs);
    }
    qsort(blend.e, blend.n, sizeof *blend.e, cnt_desc);
    fprintf(f, "\n## Othermode L (render mode, low 3 bits masked) per draw: %u unique\n\n| om_l | draws | dumps | blender / depth |\n|---|---|---|---|\n", blend.n);
    for (uint32_t i = 0; i < blend.n; i++) {
        char bs[128];
        rdl_blender_str((uint32_t)blend.e[i].k, bs, sizeof bs);
        fprintf(f, "| %08X | %u | %u | `%s` |\n", (uint32_t)blend.e[i].k, blend.e[i].n, blend.e[i].files, bs);
    }
    qsort(omh_cyc.e, omh_cyc.n, sizeof *omh_cyc.e, cnt_desc);
    static const char *cyc[4] = { "1CYC", "2CYC", "COPY", "FILL" };
    static const char *filt[4] = { "POINT", "?", "BILERP", "AVERAGE" };
    static const char *tt[4] = { "NONE", "?", "RGBA16", "IA16" };
    fprintf(f, "\n## Othermode H per draw: %u unique\n\n| om_h | draws | dumps | cycle | filter | tlut | persp | lod |\n|---|---|---|---|---|---|---|---|\n", omh_cyc.n);
    for (uint32_t i = 0; i < omh_cyc.n; i++) {
        uint32_t h = (uint32_t)omh_cyc.e[i].k;
        fprintf(f, "| %08X | %u | %u | %s | %s | %s | %u | %u |\n", h, omh_cyc.e[i].n, omh_cyc.e[i].files, cyc[(h >> 20) & 3],
                filt[(h >> 12) & 3], tt[(h >> 14) & 3], (h >> 19) & 1, (h >> 16) & 1);
    }
    qsort(geom.e, geom.n, sizeof *geom.e, cnt_desc);
    fprintf(f, "\n## Geometry modes per draw: %u unique\n\n| geom | draws | dumps | bits |\n|---|---|---|---|\n", geom.n);
    for (uint32_t i = 0; i < geom.n; i++) {
        uint32_t g = (uint32_t)geom.e[i].k;
        fprintf(f, "| %08X | %u | %u | %s%s%s%s%s%s%s%s%s |\n", g, geom.e[i].n, geom.e[i].files,
                g & 1 ? "ZBUF " : "", g & 4 ? "SHADE " : "", g & 0x200 ? "CULL_FRONT " : "", g & 0x400 ? "CULL_BACK " : "",
                g & 0x10000 ? "FOG " : "", g & 0x20000 ? "LIGHTING " : "", g & 0x40000 ? "TEXGEN " : "",
                g & 0x200000 ? "SMOOTH " : "", g & 0x800000 ? "CLIP" : "");
    }
    qsort(texfmt.e, texfmt.n, sizeof *texfmt.e, cnt_desc);
    static const char *fmts[8] = { "RGBA", "YUV", "CI", "IA", "I", "?5", "?6", "?7" };
    fprintf(f, "\n## Texture formats sampled (per draw-tile): %u unique\n\n| fmt | bits | tlut | uses | dumps |\n|---|---|---|---|---|\n", texfmt.n);
    for (uint32_t i = 0; i < texfmt.n; i++) {
        uint64_t k = texfmt.e[i].k;
        fprintf(f, "| %s | %u | %s | %u | %u |\n", fmts[(k >> 16) & 7], 4u << ((k >> 8) & 3), tt[k & 3], texfmt.e[i].n, texfmt.e[i].files);
    }
    fclose(f);
    {   /* pipeline keys for gen_combiners.py */
        char kp[1024];
        snprintf(kp, sizeof kp, "%s.keys.tsv", out);
        FILE *kf = fopen(kp, "w");
        if (kf) {
            fprintf(kf, "# w0\tw1\tcycle\tom_l(&~7)\tkind\tdraws  (tools/render/rdl_dump --census)\n");
            for (uint32_t i = 0; i < g_nkeys; i++)
                fprintf(kf, "%06X\t%08X\t%u\t%08X\t%u\t%u\n", g_keys[i].w0, g_keys[i].w1, g_keys[i].cyc, g_keys[i].oml,
                        g_keys[i].kind, g_keys[i].n);
            fclose(kf);
        }
    }
    printf("census: %d frames from %d dumps -> %s\n", frames, nfiles, out);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: rdl_dump DUMP [--task auto|0|1] [--dl ADDR] [--out DIR] [-q] [--pack] [--no-culldl]\n"
                        "               [--aspect W:H] [--driver | --driver-check] [--export-glb OBJ OUT.glb] [--trace F]\n"
                        "       rdl_dump --census OUT.md DUMP...\n");
        return 2;
    }
    if (!strcmp(argv[1], "--census")) return argc < 4 ? 2 : census(argv[2], argc - 3, argv + 3);
    const char *dump = argv[1], *out = NULL, *task_sel = "auto";
    uint32_t dl = 0;
    int quiet = 0;
    FILE *trace = NULL;
    int nocull = 0, pack = 0, use_driver = 0, check = 0, use_scan = 0, audit = 0;
    float clipx = 0;
    const char *export_obj = NULL, *export_path = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--task") && i + 1 < argc) task_sel = argv[++i];
        else if (!strcmp(argv[i], "--dl") && i + 1 < argc) dl = (uint32_t)strtoul(argv[++i], NULL, 16);
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "-q")) quiet = 1;
        else if (!strcmp(argv[i], "--no-culldl")) nocull = 1;
        else if (!strcmp(argv[i], "--trace") && i + 1 < argc) trace = fopen(argv[++i], "w");
        else if (!strcmp(argv[i], "--pack")) pack = 1;
        else if (!strcmp(argv[i], "--driver")) use_driver = 1;
        else if (!strcmp(argv[i], "--scan")) use_scan = 1;
        else if (!strcmp(argv[i], "--ws-audit")) audit = 1;
        else if (!strcmp(argv[i], "--driver-check")) { use_driver = 1; check = 1; }
        else if (!strcmp(argv[i], "--aspect") && i + 1 < argc) {
            float aw = 4, ah = 3;
            if (sscanf(argv[++i], "%f:%f", &aw, &ah) == 2 && ah > 0) clipx = (aw / ah) / (4.f / 3.f);
        }
        else if (!strcmp(argv[i], "--export-glb") && i + 2 < argc) { export_obj = argv[++i]; export_path = argv[++i]; }
    }
    uint32_t size;
    uint8_t *r = load_dump(dump, &size);
    if (!r) return 1;
    uint32_t tasks[4] = { 0 };
    RdlMemory *mem = rdl_mem_from_image(r, size);
    int nt = rdl_find_gfx_tasks(mem, tasks);
    uint32_t task = 0;
    /* --task ADDR (8 hex digits, 80xxxxxx): that OSTask, as the runner's FRAMEDUMP line names it (its record is not in the scan's layout) */
    uint32_t task_addr = strlen(task_sel) == 8 ? (uint32_t)strtoul(task_sel, NULL, 16) : 0;
    if (!dl) {
        if (!nt && (task_addr >> 24) != 0x80) { fprintf(stderr, "%s: no gfx OSTask found\n", dump); return 1; }
        int ti = !strcmp(task_sel, "auto") ? pick_task(r, size, tasks, nt) : atoi(task_sel);
        if (ti < 0 || ti >= nt) ti = 0;
        task = (task_addr >> 24) == 0x80 ? task_addr : tasks[ti];
        uint32_t ds, uc, ud;
        rdl_task_dl(mem, task, &dl, &ds, &uc, &ud);
        if (!quiet)
            printf("gfx tasks: %d (%08X %08X); using %08X: ucode %08X data %08X dl %08X size 0x%X\n", nt, tasks[0],
                   nt > 1 ? tasks[1] : 0, task, uc, ud, dl, ds);
    }
    RdlParams p = { mem, dl, 3, 1, 0, trace, nocull, 0, NULL, 0, 0, 0, 0, 0, NULL, 0, 0 };   /* identity: driver tables + labelled OBHD-scan fallback */
    p.clip_x_scale = clipx;
    if (use_scan) p.build_objects = 2;          /* phase-1 OBHD scan only (comparison) */
    static RdlObjMapEntry map[8192];
    if (use_driver) { p.nobjmap = rdl_driver_track_objmap(mem, map, 8192); p.objmap = map; }
    RdlFrame fr;
    if (rdl_run_frame(&p, &fr) < 0) { fprintf(stderr, "interpreter failed\n"); return 1; }
    summary(dump, task, &fr);
    if (!quiet) {
        printf("ops:");
        for (int op = 0; op < 256; op++) if (fr.stats.op_count[op]) printf(" %02X:%u", op, fr.stats.op_count[op]);
        printf("\n");
    }
    if (out) write_outputs(out, dump, task, &fr);
    if (out && pack) {
        uint8_t *blob; size_t blen;
        char pp[1024];
        snprintf(pp, sizeof pp, "%s/frame.rdlf", out);
        if (rdl_pack_frame(&fr, &blob, &blen) == 0) {
            FILE *pf = fopen(pp, "wb");
            if (pf) { fwrite(blob, 1, blen, pf); fclose(pf); }
            free(blob);
        }
    }
    if (check) {
        char cp[1024];
        if (out) snprintf(cp, sizeof cp, "%s/driver_check.json", out);
        driver_check(r, size, &fr, out ? cp : NULL);
    }
    if (audit) {
        char ap[1024];
        if (out) snprintf(ap, sizeof ap, "%s/ws_audit.json", out);
        ws_audit(r, size, &fr, clipx > 1 ? clipx : 4.f / 3.f, out ? ap : NULL);
    }
    if (export_obj) {
        int done = 0;
        for (uint32_t i = 0; i < fr.ncalls && !done; i++)
            if (!strcmp(fr.objects[fr.calls[i].object_idx].name, export_obj) && fr.calls[i].ndraws) {
                done = export_glb(&fr, i, export_path) == 0;
            }
        if (!done) { fprintf(stderr, "export: no drawn call of %s\n", export_obj); return 1; }
    }
    if (trace) fclose(trace);
    int err = fr.stats.unknown_ops ? 1 : 0;
    rdl_frame_free(&fr);
    rdl_mem_free(mem);
    free(r);
    return err;
}
