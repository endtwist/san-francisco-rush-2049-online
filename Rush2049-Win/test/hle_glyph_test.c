/* Rush2049-Win/test/hle_glyph_test.c — tests of the glyph cells (src/hle_glyph.c): glyph_boxes.json parsing, and which
 * texture rectangles are drawn from a cell and how.
 *
 *   cc -std=c11 -Wall -Wextra -Werror -IRush2049-Win/src $(pkg-config --cflags sdl2) Rush2049-Win/test/hle_glyph_test.c \
 *      Rush2049-Win/src/hle_glyph.c Rush2049-Win/src/util.c $(pkg-config --libs sdl2 zlib) -o /tmp/hle_glyph_test && /tmp/hle_glyph_test
 */
#include "hle_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 1e-5f)

/* hle_glyph_fit asks the texture cache for a key's glyph cells: here, one page for key 0xABC */
static HleGlyphPage *test_pages;
static int test_npages;
const HleGlyphPage *hle_tex_glyph_page(const HleTexCache *c, uint64_t key)
{
    (void)c;
    return hle_glyph_page_find(test_pages, test_npages, key);
}

enum { F = HLE_VERTEX_STRIDE / 4 };

/* one texture rectangle as rdl_interp.c emit_rect writes it: screen (x0, y0)-(x1, y1) on a 320x240 framebuffer, st
 * (s0, t0)-(s1, t1), corners 0 1 2 / 0 2 3 */
static void rect(float *v, float x0, float y0, float x1, float y1, float s0, float t0, float s1, float t1)
{
    float xs[4] = { x0, x1, x1, x0 }, ys[4] = { y0, y0, y1, y1 }, ss[4] = { s0, s1, s1, s0 }, ts[4] = { t0, t0, t1, t1 };
    static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
    for (int k = 0; k < 6; k++) {
        float *o = v + k * F;
        int i = idx[k];
        memset(o, 0, HLE_VERTEX_STRIDE);
        o[0] = 2.f * xs[i] / 320.f - 1.f; o[1] = 1.f - 2.f * ys[i] / 240.f; o[3] = 1.f;
        o[4] = ss[i]; o[5] = ts[i];
        o[6] = xs[i]; o[7] = ys[i];
    }
}

int main(void)
{
    /* the box (10, 2)-(13, 7) of page ABC: its cell at (1, 20)-(6.5, 28.25), 0.5 texel past the box on the left, 1 on the
     * right, 0.25 at the bottom */
    const char *json = "{\"ABC\": {\"scale\": 8, \"glyphs\": [[10, 2, 13, 7, 1, 20, 6.5, 28.25, 0.5, 0, 1, 0.25],"
                       " [0, 0, 3, 7, 30, 20, 34, 28, 0, 0, 0, 0]]}, \"bad\": 3}";
    test_npages = hle_glyph_pages_parse(json, &test_pages);
    CHECK(test_npages == 1);
    const HleGlyphPage *page = hle_glyph_page_find(test_pages, test_npages, 0xABC);
    CHECK(page && NEAR(page->scale, 8) && page->ncells == 2);
    const HleGlyphCell *c = page ? hle_glyph_cell(page, 10, 2, 13, 7) : NULL;
    CHECK(c && NEAR(c->u1, 6.5) && NEAR(c->right, 1) && NEAR(c->bottom, 0.25));
    CHECK(page && !hle_glyph_cell(page, 10, 2, 13, 8));
    CHECK(!hle_glyph_page_find(test_pages, test_npages, 0xABD));
    CHECK(page && page->msdf == 0);

    /* "msdf": a distance-field page (1: I4, 2: IA8); any other value is a coverage page */
    {
        HleGlyphPage *dp = NULL;
        int n = hle_glyph_pages_parse("{\"A1\": {\"scale\": 8, \"msdf\": 2, \"glyphs\": [[0, 0, 3, 7, 0, 9, 4, 17, 0, 0, 0, 0]]},"
                                      " \"A2\": {\"scale\": 8, \"msdf\": 7, \"glyphs\": [[0, 0, 3, 7, 0, 9, 4, 17, 0, 0, 0, 0]]}}", &dp);
        CHECK(n == 2);
        const HleGlyphPage *a1 = hle_glyph_page_find(dp, n, 0xA1), *a2 = hle_glyph_page_find(dp, n, 0xA2);
        CHECK(a1 && a1->msdf == HLE_MSDF_IA8 && a2 && a2->msdf == 0);
        hle_glyph_pages_free(dp, n);
    }

    /* four rectangles at 2 screen pixels per texel: the glyph box (bilinear), the same box mirrored, a part of the box,
     * the second box (point sampled) */
    float verts[4 * 6 * F];
    rect(verts + 0 * 6 * F, 100, 50, 108, 62, 10, 2, 14, 8);
    rect(verts + 1 * 6 * F, 100, 50, 108, 62, 14, 2, 10, 8);
    rect(verts + 2 * 6 * F, 100, 50, 106, 62, 10, 2, 13, 8);
    rect(verts + 3 * 6 * F, 200, 50, 208, 66, 0, 0, 4, 8);
    HleTexInfo tex = { .key = 0xABC };
    HleDraw draws[4];
    memset(draws, 0, sizeof draws);
    for (int i = 0; i < 4; i++) {
        draws[i].kind = 1; draws[i].first = (uint32_t)(6 * i); draws[i].n = 6; draws[i].ntiles = 1; draws[i].tex[0] = 0;
        draws[i].omH = 2u << 12;            /* 1 cycle, bilinear */
    }
    draws[3].omH = 2u << 20;                /* copy mode: point sampled */
    HleFrame f;
    memset(&f, 0, sizeof f);
    f.nverts = 24; f.ndraws = 4; f.ntex = 1; f.draws = draws; f.tex = &tex;
    uint8_t *buf = NULL;
    size_t cap = 0;
    const float *out = (const float *)(const void *)hle_glyph_fit(&f, (const uint8_t *)verts, NULL, &buf, &cap);
    CHECK(out != NULL);
    if (out) {
        /* the glyph box: st across the cell less half a texel, the screen grown by the cell's overhang (plus half a texel
         * on the left and top, less on the right and bottom: the same texel-to-screen mapping as the page) */
        const float *v0 = out, *v2 = out + 2 * F;   /* corners 0 (left top) and 2 (right bottom) */
        CHECK(NEAR(v0[4], 0.5) && NEAR(v0[5], 19.5) && NEAR(v2[4], 6.0) && NEAR(v2[5], 27.75));
        CHECK(NEAR(v0[6], 100 - 2 * 1.0) && NEAR(v0[7], 50 - 2 * 0.5) && NEAR(v2[6], 108 + 2 * 0.5) && NEAR(v2[7], 62 + 2 * -0.25));
        CHECK(NEAR(v0[0], 2.f * v0[6] / 320.f - 1.f) && NEAR(v2[1], 1.f - 2.f * v2[7] / 240.f));
        /* texel to screen unchanged: the box's origin still lands on the rectangle's origin */
        float s_at_100 = v0[4] + (100 - v0[6]) * (v2[4] - v0[4]) / (v2[6] - v0[6]);
        CHECK(NEAR(s_at_100, 1 + 0.5));   /* u0 + left */
        /* mirrored and partial rectangles: the game's */
        CHECK(memcmp(out + 6 * F, verts + 6 * F, 12 * F * sizeof(float)) == 0);
        /* point sampled: no half texel */
        const float *w0 = out + 18 * F, *w2 = out + 20 * F;
        CHECK(NEAR(w0[4], 30) && NEAR(w2[4], 34) && NEAR(w0[6], 200) && NEAR(w2[7], 66));
    }
    /* no page for the texture: nothing is copied */
    tex.key = 0xDEF;
    CHECK(hle_glyph_fit(&f, (const uint8_t *)verts, NULL, &buf, &cap) == NULL);
    free(buf);
    hle_glyph_pages_free(test_pages, test_npages);
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    printf("hle_glyph_test: ok\n");
    return 0;
}
