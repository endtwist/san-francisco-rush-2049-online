/* Rush2049-Win/src/overlay.c — port of UI/MenuOverlay.swift + UI/ROMFont.swift
 * (batch 12,  P9): the label overlay. The game draws its own start-up
 * screens, menus and race HUD (live renderer); the host only labels the frame
 * at the bottom, clear of the game's HUD: renderer, audio path, debug line.
 *
 * The game's fonts are 4-bit intensity atlases, 96 texels wide, two banks per
 * font (big + small), with per-glyph box metrics. Text is drawn as the RDP
 * does: colour = PRIM, alpha = texel intensity.
 *
 * Coordinates here are top-left origin pixels (the Swift code used CoreGraphics
 * y-up; every position below is the same rectangle converted). */
#include "overlay.h"
#include "gl.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ------------------------------------------------------------- ROM font */

typedef struct { int bank, x0, y0, x1, y1, ok; } Glyph;
static Glyph g_big[128], g_small[128];
static int g_font_loaded;
static int g_bank_h[2][2];                 /* [small][bank] */
static GLuint g_bank_tex[2][2];
static unsigned char *g_bank_px[2][2];

static void load_metrics(const Js *o, Glyph *t)
{
    if (!o || o->type != JS_OBJ) return;
    for (int i = 0; i < o->n; i++) {
        int c = atoi(o->kids[i].key);
        if (c < 0 || c >= 128) continue;
        const Js *m = &o->kids[i];
        t[c].bank = (int)json_num(json_get(m, "bank"), 0);
        t[c].x0 = (int)json_num(json_get(m, "x0"), 0);
        t[c].y0 = (int)json_num(json_get(m, "y0"), 0);
        t[c].x1 = (int)json_num(json_get(m, "x1"), 0);
        t[c].y1 = (int)json_num(json_get(m, "y1"), 0);
        t[c].ok = 1;
    }
}

int romfont_load(void)
{
    static int tried;
    if (g_font_loaded || tried) return g_font_loaded ? 0 : -1;
    tried = 1;
    static const char *names[2][2] = { { "font_big0.png", "font_big1.png" }, { "font_small0.png", "font_small1.png" } };
    for (int s = 0; s < 2; s++)
        for (int b = 0; b < 2; b++) {
            const char *p = res_file("ui", names[s][b]);
            int w = 0, h = 0;
            g_bank_px[s][b] = p ? png_load_gray(p, &w, &h) : NULL;
            g_bank_h[s][b] = g_bank_px[s][b] && w == 96 ? h : 0;
        }
    const char *mp = res_file("ui", "font_metrics.json");
    unsigned char *txt = mp ? read_file(mp, NULL) : NULL;
    Js *j = txt ? json_parse((const char *)txt) : NULL;
    free(txt);
    if (j) { load_metrics(json_get(j, "big"), g_big); load_metrics(json_get(j, "small"), g_small); json_free(j); }
    int nb = 0, ns = 0;
    for (int i = 0; i < 128; i++) { nb += g_big[i].ok; ns += g_small[i].ok; }
    g_font_loaded = nb > 0;
    if (g_font_loaded) fprintf(stderr, "[font] ROM font loaded: big %d glyphs, small %d glyphs\n", nb, ns);
    return g_font_loaded ? 0 : -1;
}

static const Glyph *glyph(int c, int small)
{
    if (c < 0 || c >= 128) return NULL;
    const Glyph *g = small ? &g_small[c] : &g_big[c];
    return g->ok ? g : NULL;
}

static float romfont_char_width(int c, int small)
{
    const Glyph *g = glyph(c, small);
    return g ? (float)(g->x1 - g->x0 + 1 + (small ? 0 : 1)) : (small ? 6.0f : 8.0f);
}

float romfont_width(const char *s, int small)
{
    float t = 0;
    for (; *s; s++) t += romfont_char_width((unsigned char)*s, small);
    return t;
}

/* ------------------------------------------------------------ 2D batch */

typedef struct { float x, y, u, v, r, g, b, a; } V2D;
#define BATCH_MAX 16384
static V2D g_v[BATCH_MAX];
static int g_nv;
static GLuint g_prog, g_vao, g_vbo, g_white, g_cur_tex;
static GLint g_u_screen;

static const char *VS2D =
    "layout(location=0) in vec2 p; layout(location=1) in vec2 uv; layout(location=2) in vec4 c;\n"
    "uniform vec2 screen; out vec2 vuv; out vec4 vc;\n"
    "void main(){ vuv=uv; vc=c; gl_Position=vec4(p.x/screen.x*2.0-1.0, 1.0-p.y/screen.y*2.0, 0.0, 1.0); }\n";
static const char *FS2D =
    "in vec2 vuv; in vec4 vc; uniform sampler2D tex; out vec4 o;\n"
    "void main(){ o = texture(tex, vuv) * vc; }\n";

static void flush(void)
{
    if (!g_nv) return;
    glBindTexture(GL_TEXTURE_2D, g_cur_tex);
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(g_nv * sizeof(V2D)), g_v, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, g_nv);
    g_nv = 0;
}

static void quad(GLuint tex, float x, float y, float w, float h, float u0, float v0, float u1, float v1,
                 float r, float g, float b, float a)
{
    if (tex != g_cur_tex) { flush(); g_cur_tex = tex; }
    if (g_nv + 6 > BATCH_MAX) flush();
    V2D q[4] = { { x, y, u0, v0, r, g, b, a }, { x + w, y, u1, v0, r, g, b, a },
                 { x + w, y + h, u1, v1, r, g, b, a }, { x, y + h, u0, v1, r, g, b, a } };
    static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
    for (int i = 0; i < 6; i++) g_v[g_nv++] = q[idx[i]];
}

typedef struct { float r, g, b, a; } Col;

/* string at (x, top y) in font pixels * scale; returns the advance */
static float text(const char *s, float x, float y, Col c, int small, float scale)
{
    if (!g_font_loaded) return 0;
    float pen = x;
    for (; *s; s++) {
        int ch = (unsigned char)*s;
        const Glyph *g = glyph(ch, small);
        if (g && g->bank < 2 && g_bank_tex[small][g->bank]) {
            int bh = g_bank_h[small][g->bank];
            float w = (float)(g->x1 - g->x0 + 1), h = (float)(g->y1 - g->y0 + 1);   /* the box is inclusive */
            quad(g_bank_tex[small][g->bank], pen, y, w * scale, h * scale,
                 g->x0 / 96.0f, (float)g->y0 / bh, (g->x1 + 1) / 96.0f, (float)(g->y1 + 1) / bh, c.r, c.g, c.b, c.a);
            pen += (w + (small ? 0 : 1)) * scale;
        } else {
            pen += (small ? 7 : 9) * scale;
        }
    }
    return pen - x;
}

int overlay_init(void)
{
    romfont_load();
    g_prog = gl_program("overlay", VS2D, FS2D);
    if (!g_prog) return -1;
    g_u_screen = glGetUniformLocation(g_prog, "screen");
    glGenVertexArrays(1, &g_vao);
    glGenBuffers(1, &g_vbo);
    glBindVertexArray(g_vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(V2D), (void *)0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(V2D), (void *)(2 * sizeof(float)));
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(V2D), (void *)(4 * sizeof(float)));
    glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
    glBindVertexArray(0);
    static const unsigned char white[4] = { 255, 255, 255, 255 };
    g_white = gl_texture_rgba(1, 1, white);
    for (int s = 0; s < 2; s++)
        for (int b = 0; b < 2; b++) {
            if (!g_bank_px[s][b] || !g_bank_h[s][b]) continue;
            int n = 96 * g_bank_h[s][b];
            unsigned char *rgba = (unsigned char *)malloc((size_t)n * 4);
            for (int i = 0; i < n; i++) {
                int v = g_bank_px[s][b][i] * 17;   /* 4-bit intensity -> alpha */
                rgba[4 * i] = rgba[4 * i + 1] = rgba[4 * i + 2] = 255;
                rgba[4 * i + 3] = (unsigned char)(v > 255 ? 255 : v);
            }
            g_bank_tex[s][b] = gl_texture_rgba(96, g_bank_h[s][b], rgba);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            free(rgba);
        }
    return 0;
}

/* ---------------------------------------------------------------- labels */

static void upper(char *s) { for (; *s; s++) if (*s >= 'a' && *s <= 'z') *s -= 32; }

static int g_visible = -1;   /* -1: not read yet (RUSH_DEBUG_OVERLAY) */
int overlay_visible(void)
{
    if (g_visible < 0) { const char *e = getenv("RUSH_DEBUG_OVERLAY"); g_visible = e && !strcmp(e, "1"); }
    return g_visible;
}
void overlay_toggle(void) { g_visible = !overlay_visible(); }

void overlay_draw(const UIState *ui, int Wi, int Hi)
{
    if (!g_prog || !overlay_visible()) return;
    float W = (float)Wi, H = (float)Hi;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(g_prog);
    glUniform2f(g_u_screen, W, H);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(g_vao);
    g_cur_tex = g_white;

    /* positions are N64 320x240 in a centred 4:3 area; the extracted ROM font
     * bitmaps are 640x480-sized (MenuOverlay.swift `at`) */
    float sc = H / 240.0f, x0 = (W - H * 4.0f / 3.0f) / 2.0f;
#define AT(X, YTOP, S, C, SMALL, SCALE) text((S), x0 + (X) * sc, (YTOP) * sc, (C), (SMALL), sc * 0.5f * (SCALE))
    const Col gold = { 0.71f, 0.67f, 0.09f, 1 }, dim = { 0.35f, 0.38f, 0.47f, 1 };
    char a[600], b[600];
    const char *lab = ui->hleLabel[0] ? ui->hleLabel : "HLE: renderer unavailable";
    const char *sep = strstr(lab, " - ");
    snprintf(a, sizeof a, "%.*s", sep ? (int)(sep - lab) : (int)strlen(lab), lab);
    upper(a);
    AT(4, 204, a, gold, 1, 0.75f);
    if (sep) { snprintf(b, sizeof b, "%s", sep + 3); upper(b); AT(4, 213, b, gold, 1, 0.75f); }
    AT(4, 222, ui->audioLabel ? ui->audioLabel : "", dim, 1, 1.0f);
    snprintf(b, sizeof b, "%s", ui->debugLine);
    upper(b);
    AT(4, 231, b, dim, 1, 0.9f);
#undef AT

    flush();
    glBindVertexArray(0);
    glUseProgram(0);
    glDisable(GL_BLEND);
}
