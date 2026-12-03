/* Rush2049-Win/src/hle_glyph.c — glyph cells: font glyphs drawn at their replacement's own size (port of
 * Rush2049-Mac/Sources/RenderHLE/RHLEGlyphCells.swift, which describes the format).
 *
 * textures/glyph_boxes.json (tools/remaster/fonts.py):
 *   {"<KEY>": {"scale": 8, "glyphs": [[x0, y0, x1, y1, u0, v0, u1, v1, left, top, right, bottom], ...]}, ...}
 * and "msdf": 1 or 2 on a page that is a distance field (tools/remaster/font_vectors.py; hle_internal.h HLE_MSDF_*).
 * A texture rectangle whose texture has glyph cells and that samples exactly one glyph box (s from x0 to x1 + 1, t from
 * y0 to y1 + 1, not mirrored or rotated) is drawn from the cell instead: its texture rectangle becomes the cell and its
 * screen rectangle grows by the same amount on each side. View only: the frame's vertices are copied, never changed. */
#include "hle_internal.h"
#include "util.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { FLOATS_PER_VERTEX = HLE_VERTEX_STRIDE / 4, POS_X = 0, POS_Y = 1, ST_S = 4, ST_T = 5, WORLD_X = 6, WORLD_Y = 7 };
static const float EPSILON = 1.0f / 256;   /* st are 10.5 fixed point, whole steps for glyphs */

static int cmp_cell(const void *a, const void *b)
{
    const HleGlyphCell *x = a, *y = b;
    if (x->x0 != y->x0) return x->x0 < y->x0 ? -1 : 1;
    if (x->y0 != y->y0) return x->y0 < y->y0 ? -1 : 1;
    if (x->x1 != y->x1) return x->x1 < y->x1 ? -1 : 1;
    return x->y1 < y->y1 ? -1 : x->y1 > y->y1;
}

static int cmp_page(const void *a, const void *b)
{
    uint64_t x = ((const HleGlyphPage *)a)->key, y = ((const HleGlyphPage *)b)->key;
    return x < y ? -1 : x > y;
}

static int parse_key(const char *s, uint64_t *out)
{
    size_t n = strlen(s);
    if (n == 0 || n > 16) return 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 16);
    if (!end || *end) return 0;
    *out = v;
    return 1;
}

int hle_glyph_pages_parse(const char *text, HleGlyphPage **pages)
{
    *pages = NULL;
    Js *j = json_parse(text);
    if (!j || j->type != JS_OBJ || j->n <= 0) { json_free(j); return 0; }
    HleGlyphPage *out = calloc((size_t)j->n, sizeof *out);
    int n = 0;
    for (int i = 0; out && i < j->n; i++) {
        const Js *m = &j->kids[i];
        const Js *glyphs = json_get(m, "glyphs");
        double scale = json_num(json_get(m, "scale"), 0);
        uint64_t key;
        if (!m->key || m->type != JS_OBJ || !parse_key(m->key, &key) || scale <= 0 || !glyphs || glyphs->type != JS_ARR)
            continue;
        HleGlyphPage *p = &out[n];
        p->key = key;
        p->scale = (float)scale;
        int msdf = (int)json_num(json_get(m, "msdf"), 0);
        p->msdf = msdf == HLE_MSDF_I4 || msdf == HLE_MSDF_IA8 ? msdf : 0;
        p->cells = calloc((size_t)(glyphs->n > 0 ? glyphs->n : 1), sizeof *p->cells);
        if (!p->cells) continue;
        for (int g = 0; g < glyphs->n; g++) {
            const Js *r = &glyphs->kids[g];
            if (r->type != JS_ARR || r->n != 12) continue;
            double v[12];
            for (int k = 0; k < 12; k++) v[k] = json_num(&r->kids[k], 0);
            HleGlyphCell *c = &p->cells[p->ncells++];
            c->x0 = (uint16_t)v[0]; c->y0 = (uint16_t)v[1]; c->x1 = (uint16_t)v[2]; c->y1 = (uint16_t)v[3];
            c->u0 = (float)v[4]; c->v0 = (float)v[5]; c->u1 = (float)v[6]; c->v1 = (float)v[7];
            c->left = (float)v[8]; c->top = (float)v[9]; c->right = (float)v[10]; c->bottom = (float)v[11];
        }
        qsort(p->cells, (size_t)p->ncells, sizeof *p->cells, cmp_cell);
        n++;
    }
    json_free(j);
    if (n == 0) { free(out); return 0; }
    qsort(out, (size_t)n, sizeof *out, cmp_page);
    *pages = out;
    return n;
}

void hle_glyph_pages_free(HleGlyphPage *pages, int n)
{
    for (int i = 0; i < n; i++) free(pages[i].cells);
    free(pages);
}

const HleGlyphPage *hle_glyph_page_find(const HleGlyphPage *pages, int n, uint64_t key)
{
    if (!pages || n <= 0) return NULL;
    HleGlyphPage probe;
    memset(&probe, 0, sizeof probe);
    probe.key = key;
    return bsearch(&probe, pages, (size_t)n, sizeof *pages, cmp_page);
}

const HleGlyphCell *hle_glyph_cell(const HleGlyphPage *page, int x0, int y0, int x1, int y1)
{
    if (x0 < 0 || y0 < 0 || x1 < 0 || y1 < 0 || x0 > 65535 || y0 > 65535 || x1 > 65535 || y1 > 65535) return NULL;
    HleGlyphCell probe;
    memset(&probe, 0, sizeof probe);
    probe.x0 = (uint16_t)x0; probe.y0 = (uint16_t)y0; probe.x1 = (uint16_t)x1; probe.y1 = (uint16_t)y1;
    return bsearch(&probe, page->cells, (size_t)page->ncells, sizeof *page->cells, cmp_cell);
}

/* One rectangle: 6 vertices (corners 0 1 2 / 0 2 3, as rdl_interp.c emit_rect writes them) from v. */
static void fit_rect(float *v, const HleGlyphPage *page, float half)
{
#define AT(k, field) v[(k) * FLOATS_PER_VERTEX + (field)]
    float s0 = AT(0, ST_S), t0 = AT(0, ST_T), s1 = AT(1, ST_S), t1 = AT(2, ST_T);
    if (!(s1 > s0 && t1 > t0) || fabsf(AT(1, ST_T) - t0) >= EPSILON || fabsf(AT(5, ST_S) - s0) >= EPSILON
        || fabsf(AT(5, ST_T) - t1) >= EPSILON) return;   /* mirrored or rotated */
    float x0 = roundf(s0), y0 = roundf(t0), x1 = roundf(s1) - 1, y1 = roundf(t1) - 1;
    if (fabsf(s0 - x0) >= EPSILON || fabsf(t0 - y0) >= EPSILON || fabsf(s1 - x1 - 1) >= EPSILON || fabsf(t1 - y1 - 1) >= EPSILON)
        return;
    const HleGlyphCell *c = hle_glyph_cell(page, (int)x0, (int)y0, (int)x1, (int)y1);
    if (!c) return;
    /* screen units per texel along s and t, in clip space and in framebuffer pixels */
    float pos_per_s = (AT(1, POS_X) - AT(0, POS_X)) / (s1 - s0), world_per_s = (AT(1, WORLD_X) - AT(0, WORLD_X)) / (s1 - s0);
    float pos_per_t = (AT(2, POS_Y) - AT(0, POS_Y)) / (t1 - t0), world_per_t = (AT(2, WORLD_Y) - AT(0, WORLD_Y)) / (t1 - t0);
    for (int k = 0; k < 6; k++) {
        int left = fabsf(AT(k, ST_S) - s0) < EPSILON, top = fabsf(AT(k, ST_T) - t0) < EPSILON;
        float dx = left ? -(c->left + half) : c->right - half;
        float dy = top ? -(c->top + half) : c->bottom - half;
        AT(k, ST_S) = (left ? c->u0 : c->u1) - half;
        AT(k, ST_T) = (top ? c->v0 : c->v1) - half;
        AT(k, POS_X) += dx * pos_per_s;
        AT(k, WORLD_X) += dx * world_per_s;
        AT(k, POS_Y) += dy * pos_per_t;
        AT(k, WORLD_Y) += dy * world_per_t;
    }
#undef AT
}

const uint8_t *hle_glyph_fit(const HleFrame *f, const uint8_t *verts, const HleTexCache *c, uint8_t **out, size_t *cap)
{
    size_t bytes = (size_t)f->nverts * HLE_VERTEX_STRIDE;
    int copied = 0;
    for (int i = 0; i < f->ndraws; i++) {
        const HleDraw *d = &f->draws[i];
        if (d->kind != 1 || d->n < 6 || d->n % 6 != 0 || d->ntiles < 1 || d->tex[0] < 0 || d->tex[0] >= f->ntex) continue;
        if (d->tiles[0].uls != 0 || d->tiles[0].ult != 0 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
        const HleGlyphPage *page = hle_tex_glyph_page(c, f->tex[d->tex[0]].key);
        if (!page) continue;
        if (!copied) {
            if (*cap < bytes) {
                uint8_t *grown = realloc(*out, bytes);
                if (!grown) return NULL;
                *out = grown; *cap = bytes;
            }
            memcpy(*out, verts, bytes);
            copied = 1;
        }
        /* bilinear rectangles sample half a texel on (the shader's N64 texel centres): the cell is placed the same way */
        int cyc = (int)((d->omH >> 20) & 3);
        float half = ((d->omH >> 12) & 3) == 2 && cyc != 2 ? 0.5f : 0.0f;
        float *v = (float *)(void *)*out;
        for (uint32_t r = d->first; r < d->first + d->n; r += 6) fit_rect(v + (size_t)r * FLOATS_PER_VERTEX, page, half);
    }
    return copied ? *out : NULL;
}
