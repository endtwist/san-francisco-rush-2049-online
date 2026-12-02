/* Rush2049-Win/tests/hle_widescreen_test.c -- the front end's background draws (hle_wide_backdrop_draws, hle_widescreen.c; the
 * Swift twin is RHLEWidescreenBackdrop.draws) on frames built here the way the game draws its screens (references/front-end-screens.md;
 * tools/content/screens): the menus' clears, buttons, the four quadrants of the glow layer, the 256 x 8 strips and the 64-texel column
 * of the circuit board, the text; and frames that must find nothing. */
#include "hle_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FB_W = 320, FB_H = 220, MAX_DRAWS = 128 };

typedef struct {
    HleFrame f;
    HleDraw draws[MAX_DRAWS];
    uint8_t verts[MAX_DRAWS * 6 * HLE_VERTEX_STRIDE];
} TestFrame;

static void begin(TestFrame *t)
{
    memset(t, 0, sizeof *t);
    t->f.fbW = FB_W; t->f.fbH = FB_H;
    t->f.draws = t->draws;
    t->f.verts = t->verts;
}

/* a rectangle (two triangles) from framebuffer x0,y0 to x1,y1 with the given kind and render state */
static int rect(TestFrame *t, int kind, float x0, float y0, float x1, float y1, uint32_t omL, uint32_t comb)
{
    int i = t->f.ndraws++;
    HleDraw *d = &t->draws[i];
    d->kind = kind;
    d->first = (uint32_t)t->f.nverts; d->n = 6;
    d->omH = kind == 1 ? 0x00808CE0u : 0x0098ACE0u;
    d->omL = omL;
    d->combW0 = comb; d->combW1 = 0xFFFCF279u;
    const float corner[6][2] = { { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y0 }, { x1, y1 }, { x0, y1 } };
    for (int k = 0; k < 6; k++) {
        float p[4] = { corner[k][0] / FB_W * 2 - 1, 1 - corner[k][1] / FB_H * 2, 0.5f, 1 };
        memcpy(t->verts + (size_t)t->f.nverts * HLE_VERTEX_STRIDE, p, sizeof p);
        t->f.nverts++;
    }
    return i;
}

#define BG_STATE 0x00504A74u      /* the circuit board's strips: Z_CMP, no Z_UPD */
#define GLOW_STATE 0xC8104A50u    /* the glow layer's quadrants: no Z_UPD */
#define BUTTON_STATE 0xC8112230u  /* a 3D button: Z_UPD */
#define TEXT_STATE 0x00504240u

/* the circuit board: 27 strips 256 x 8 and one 256 x 4, then a column of 64 x 32 blocks (the last 64 x 28) */
static void circuit_board(TestFrame *t, int *first, int *end)
{
    *first = t->f.ndraws;
    for (int y = 0; y < FB_H; y += 8) rect(t, 1, 0, (float)y, 256, (float)(y + 8 > FB_H ? FB_H : y + 8), BG_STATE, 0x00FFFFFFu);
    for (int y = 0; y < FB_H; y += 32) rect(t, 1, 256, (float)y, 320, (float)(y + 32 > FB_H ? FB_H : y + 32), BG_STATE, 0x00FFFFFFu);
    *end = t->f.ndraws;
}

static int failures;
static void expect(int cond, const char *what)
{
    printf("%s %s\n", cond ? "ok  " : "FAIL", what);
    if (!cond) failures++;
}

int main(void)
{
    static TestFrame t;
    unsigned char keep[MAX_DRAWS];
    int first, end;

    /* a menu: clears, a button, the glow's four quadrants (reaching past the frame), more buttons, the board, the text */
    begin(&t);
    int zclear = rect(&t, 2, 0, 0, FB_W, FB_H, 0, 0), clear = rect(&t, 2, 0, 0, FB_W, FB_H, 0, 0);
    int button = rect(&t, 0, 269, 11, 291, 33, BUTTON_STATE, 0x00127FFFu);
    int glow = rect(&t, 0, 0, 110, 160, 270, GLOW_STATE, 0x001217FFu);
    rect(&t, 0, 160, 110, 320, 270, GLOW_STATE, 0x001217FFu);
    rect(&t, 0, 160, -50, 320, 110, GLOW_STATE, 0x001217FFu);
    rect(&t, 0, 0, -50, 160, 110, GLOW_STATE, 0x001217FFu);
    int bar = rect(&t, 0, 106, 47, 214, 66, 0xC8104A70u, 0x00127E03u);
    circuit_board(&t, &first, &end);
    int glyph = rect(&t, 1, 104, 9, 115, 25, TEXT_STATE, 0x0011FE23u);
    int found = hle_wide_backdrop_draws(&t.f, t.verts, keep);
    expect(found, "menu: a background");
    int board = 1;
    for (int k = first; k < end; k++) board &= keep[k];
    expect(board, "menu: every strip and block of the board");
    expect(keep[zclear] && keep[clear], "menu: the clears under it");
    expect(keep[glow] && keep[glow + 1] && keep[glow + 2] && keep[glow + 3], "menu: the glow layer's four quadrants");
    expect(!keep[button] && !keep[bar] && !keep[glyph], "menu: not the buttons or the text");

    /* the title: clears, then the skyline's strips, then the text */
    begin(&t);
    rect(&t, 2, 0, 0, FB_W, FB_H, 0, 0);
    circuit_board(&t, &first, &end);
    glyph = rect(&t, 1, 121, 179, 127, 189, TEXT_STATE, 0x0011FE23u);
    found = hle_wide_backdrop_draws(&t.f, t.verts, keep);
    expect(found && keep[0] && keep[first] && keep[end - 1] && !keep[glyph], "title: the clear and the strips, not the text");

    /* a layer that writes depth is not under the background */
    begin(&t);
    glow = rect(&t, 0, 0, 0, 160, 220, BUTTON_STATE, 0x001217FFu);
    rect(&t, 0, 160, 0, 320, 220, BUTTON_STATE, 0x001217FFu);
    circuit_board(&t, &first, &end);
    found = hle_wide_backdrop_draws(&t.f, t.verts, keep);
    expect(found && !keep[glow] && !keep[glow + 1], "a depth-writing layer is left out");

    /* nothing: text alone, a board missing a strip, a board drawn twice over itself, a board whose strips change state */
    begin(&t);
    for (int k = 0; k < 20; k++) rect(&t, 1, (float)(10 * k), 100, (float)(10 * k + 8), 110, TEXT_STATE, 0x0011FE23u);
    expect(!hle_wide_backdrop_draws(&t.f, t.verts, keep), "text alone: none");
    begin(&t);
    for (int y = 8; y < FB_H; y += 8) rect(&t, 1, 0, (float)y, 256, (float)(y + 8 > FB_H ? FB_H : y + 8), BG_STATE, 0x00FFFFFFu);
    for (int y = 0; y < FB_H; y += 32) rect(&t, 1, 256, (float)y, 320, (float)(y + 32 > FB_H ? FB_H : y + 32), BG_STATE, 0x00FFFFFFu);
    expect(!hle_wide_backdrop_draws(&t.f, t.verts, keep), "a strip missing: none");
    begin(&t);
    for (int pass = 0; pass < 2; pass++)
        for (int y = 0; y < FB_H; y += 16) rect(&t, 1, 0, (float)y, 320, (float)(y + 16 > FB_H ? FB_H : y + 16) - 4, BG_STATE, 0x00FFFFFFu);
    expect(!hle_wide_backdrop_draws(&t.f, t.verts, keep), "strips over themselves: none");
    begin(&t);
    for (int y = 0; y < FB_H; y += 8)
        rect(&t, 1, 0, (float)y, 320, (float)(y + 8 > FB_H ? FB_H : y + 8), (y / 8) % 2 ? TEXT_STATE : BG_STATE, 0x00FFFFFFu);
    expect(!hle_wide_backdrop_draws(&t.f, t.verts, keep), "strips of two render states: none");

    printf("%s\n", failures ? "hle_widescreen_test: FAILED" : "hle_widescreen_test: all passed");
    return failures ? 1 : 0;
}
