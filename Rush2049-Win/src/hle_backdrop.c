/* Rush2049-Win/src/hle_backdrop.c — the front end's 4:3 background extended across a wider target (high quality; NOT the N64's
 * picture). Port of Rush2049-Mac/Sources/RenderHLE/RHLEBackdrop.swift; see there for the rules:
 *  - the background (hle_wide_backdrop_draws) drawn alone into a 4:3 picture of the target's height (an encode of its draws into
 *    a mipmapped texture, at the start of the frame's encode);
 *  - each side: the picture's edge band stretched across it, blurred (a coarse mip level, a 9 x 9 Gaussian of taps over it) and
 *    darkened toward the target's edge (the title and the menus alike).
 * Drawn before the frame's draws, which cover the 4:3 picture as before. Off (config.backdrop 0, high quality off, a 4:3 target,
 * the race layout, no full-screen background): nothing is drawn.
 * NEW: when the pack's local/ folder has a wide picture of the background, <pack>/local/wide/<KEY>.png (KEY: the texture key of one
 * of the background's own textures, the first that has one; tools/remaster/ui_blender/ui_bg.py), the sides show that picture
 * instead, sharp and whole: its height the target's, its middle on the 4:3 picture's middle (its centre 4:3 is the art the
 * background's own textures carry, so the two meet without a seam); the 4:3 picture is then not encoded.
 * NEW: with a <KEY>.cover file beside it ("picture X Y W H rows R": the game's picture's rectangle in the wide picture, in its pixels,
 * and the share of that picture's height kept on the target, from its top; tools/remaster/title_hd.py --wide, the title screen), the
 * wide picture covers the whole target instead, at its own aspect (the page's loading screen: web/shell/site.css .loader-art; with "look 1" its vignette, bottom fade,
 * brightness and saturation too, in the target's terms, so the page's screen and the game's meet without a jump): the
 * picture as wide as the target unless that would show less than R of its height, then as high as R of it; never less than the
 * target's height; its top on the target's top, its middle on the target's middle (the wide picture's sides past the picture fill a
 * wider target). The background's own draws are not drawn (hle_renderer_encode), the rest of the frame is, as before. A 4:3 target
 * too.
 * NEW: with "layers 1" at the end of the .cover (the menus' background, tools/remaster/menubg.py) the wide picture has holes (its
 * circuit traces) and covers only a target wider than 4:3 (a 4:3 target draws the game's own strips, whose holes show the game's own
 * glow); behind its holes it shows the background's under-layers (hle_wide_backdrop_draws: keep 2, the four quads of the moving
 * glow and the clears), drawn alone into the 4:3 picture as before and mirrored about the picture's left and right edges outside
 * it (the glow's quads are mirror images of each other, so the mirror continues them): the glow moves on the whole target as it
 * does in the 4:3 frame. Its rows are the target's height (rows 1). */
#include "hle_internal.h"
#include "util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLUR_BAND 0.10f          /* the edge band stretched across a side (picture widths) */
#define BLUR_TEXELS_ACROSS 64.0f /* the blur's mip level is the one about this many texels across the picture */
#define SHADE_NEAR 0.50f         /* the sides' brightness next to the picture */
#define SHADE_FAR 0.28f          /* ... and at the target's edge */

static const char *backdrop_vs =
"void main() {\n"
"    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
"    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
"}\n";
/* (GL window y is bottom-up, and so is the picture's texture: v needs no flip) */
static const char *backdrop_fs =
"uniform sampler2D u_art;\n"
"uniform vec4 u_picture;   // the picture's left edge and width on the target, the target's height and width (px)\n"
"uniform vec4 u_blur;      // the blur's mip level, the edge band stretched across a side (picture widths)\n"
"uniform vec4 u_shade;     // the sides' brightness at the picture's edge, at the target's edge\n"
"uniform vec4 u_wide;      // a wide picture: x its width / height, y 1 when it is drawn\n"
"uniform sampler2D u_wideArt;\n"
"uniform vec4 u_cover;     // the cover: the picture's left edge on the target (px), its scale, the wide picture's width and height\n"
"uniform vec4 u_coverPic;  // the picture's rectangle in the wide picture (x, y, width, height; its pixels)\n"
"uniform vec4 u_layers;    // x 1: the wide picture's holes show the 4:3 picture of the under-layers (mirrored outside it)\n"
"layout(location = 0) out vec4 o_color;\n"
"void main() {\n"
"    if (u_wide.y > 1.5) {   // the cover: the wide picture over the whole target (its rows top down)\n"
"        vec2 q = vec2(u_coverPic.x + (gl_FragCoord.x - u_cover.x) / u_cover.y, u_coverPic.y + (u_picture.z - gl_FragCoord.y) / u_cover.y);\n"
"        vec4 wa = texture(u_wideArt, q / u_cover.zw);\n"
"        vec3 c = wa.rgb;\n"
"        if (u_layers.x > 0.5) {   // the under-layers behind the holes: the 4:3 picture, mirrored about its left and right edges\n"
"            vec2 pq = (q - u_coverPic.xy) / u_coverPic.zw;\n"
"            float m = mod(pq.x, 2.0);\n"
"            pq.x = m > 1.0 ? 2.0 - m : m;\n"
"            vec3 under = textureLod(u_art, vec2(pq.x, 1.0 - clamp(pq.y, 0.0, 1.0)), 0.0).rgb;\n"
"            c = mix(under, wa.rgb, wa.a);\n"
"        }\n"
"        if (u_wide.z > 0.5) {   // the page's look (site.css .loader-art), in the target's terms\n"
"            float ty = (u_picture.z - gl_FragCoord.y) / u_picture.z;\n"
"            vec2 e = vec2((gl_FragCoord.x - 0.5 * u_picture.w) / (0.70711 * u_picture.w), (ty - 0.35) / (0.91924));\n"
"            c *= 1.0 - 0.55 * clamp((length(e) - 0.55) / 0.45, 0.0, 1.0);\n"
"            float a = ty < 0.72 ? 0.78 * clamp((ty - 0.45) / 0.27, 0.0, 1.0) : mix(0.78, 1.0, clamp((ty - 0.72) / 0.20, 0.0, 1.0));\n"
"            c = mix(c, vec3(5.0, 7.0, 12.0) / 255.0, a) * 0.94;\n"
"            c = clamp(mat3(0.213 + 0.787 * 1.05, 0.213 - 0.213 * 1.05, 0.213 - 0.213 * 1.05,\n"
"                           0.715 - 0.715 * 1.05, 0.715 + 0.285 * 1.05, 0.715 - 0.715 * 1.05,\n"
"                           0.072 - 0.072 * 1.05, 0.072 - 0.072 * 1.05, 0.072 + 0.928 * 1.05) * c, 0.0, 1.0);\n"
"        }\n"
"        o_color = vec4(c, 1.0);\n"
"        return;\n"
"    }\n"
"    if (u_wide.y > 0.5) {   // the wide picture: the target's height, centred on the target (its rows top down)\n"
"        float wu = 0.5 + (gl_FragCoord.x - u_picture.w * 0.5) / (u_picture.z * u_wide.x);\n"
"        o_color = vec4(texture(u_wideArt, vec2(wu, 1.0 - gl_FragCoord.y / u_picture.z)).rgb, 1.0);\n"
"        return;\n"
"    }\n"
"    float p = (gl_FragCoord.x - u_picture.x) / u_picture.y;\n"
"    float v = gl_FragCoord.y / u_picture.z;\n"
"    bool left = p < 0.0;\n"
"    float band = u_blur.y;\n"
"    float sideWidth = left ? u_picture.x / u_picture.y : (u_picture.w - u_picture.x - u_picture.y) / u_picture.y;\n"
"    float t = clamp((left ? -p : p - 1.0) / max(sideWidth, 1e-4), 0.0, 1.0);\n"
"    float x = left ? t * band : 1.0 - t * band;\n"
"    float lv = u_blur.x;\n"
"    vec2 texel = 1.0 / vec2(max(textureSize(u_art, int(lv)), ivec2(1)));\n"
"    vec3 sum = vec3(0.0); float total = 0.0;\n"
"    for (int j = -4; j <= 4; j++) {\n"
"        for (int i = -4; i <= 4; i++) {\n"
"            float k = exp(-float(i * i + j * j) / 8.0);\n"
"            sum += k * textureLod(u_art, vec2(x, v) + vec2(float(i), float(j)) * texel, lv).rgb;\n"
"            total += k;\n"
"        }\n"
"    }\n"
"    o_color = vec4(sum / total * mix(u_shade.x, u_shade.y, t), 1.0);\n"
"}\n";

/* the 4:3 picture's place on a width-wide target of height (left edge, width; px) */
static void picture_span(int width, int height, float *x0, float *pw)
{
    float w = (float)height * 4.0f / 3.0f;
    if (w > (float)width) w = (float)width;
    *pw = w;
    *x0 = ((float)width - w) / 2;
}

static void targets_free(HleBackdrop *b)
{
    if (b->fbo) glDeleteFramebuffers(1, &b->fbo);
    if (b->art) glDeleteTextures(1, &b->art);
    if (b->depth) glDeleteRenderbuffers(1, &b->depth);
    b->fbo = b->art = b->depth = 0;
    b->artW = b->artH = 0;
}

static int targets_make(HleBackdrop *b, int width, int height)
{
    targets_free(b);
    glGenTextures(1, &b->art);
    glBindTexture(GL_TEXTURE_2D, b->art);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenerateMipmap(GL_TEXTURE_2D);   /* the levels exist from here on (the framebuffer is complete with level 0) */
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenRenderbuffers(1, &b->depth);
    glBindRenderbuffer(GL_RENDERBUFFER, b->depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    GLint prev = 0;
    prev = gl_state_framebuffer();
    glGenFramebuffers(1, &b->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, b->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b->art, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, b->depth);
    int ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev);
    if (!ok) { targets_free(b); return 0; }
    int levels = 1;
    for (int s = width > height ? width : height; s > 1; s >>= 1) levels++;
    b->artW = width; b->artH = height; b->levels = levels;
    return 1;
}

static int program_ready(HleBackdrop *b)
{
    if (b->prog) return 1;
    if (b->failed) return 0;
    b->prog = gl_program("hle backdrop", backdrop_vs, backdrop_fs);
    if (!b->prog) { fprintf(stderr, "[hle] front-end backdrop unavailable (shader failed)\n"); b->failed = 1; return 0; }
    b->locPicture = glGetUniformLocation(b->prog, "u_picture");
    b->locBlur = glGetUniformLocation(b->prog, "u_blur");
    b->locShade = glGetUniformLocation(b->prog, "u_shade");
    b->locWide = glGetUniformLocation(b->prog, "u_wide");
    b->locCover = glGetUniformLocation(b->prog, "u_cover");
    b->locCoverPic = glGetUniformLocation(b->prog, "u_coverPic");
    b->locLayers = glGetUniformLocation(b->prog, "u_layers");
    glUseProgram(b->prog);
    glUniform1i(glGetUniformLocation(b->prog, "u_art"), 0);
    glUniform1i(glGetUniformLocation(b->prog, "u_wideArt"), 1);
    glUseProgram(0);
    glGenVertexArrays(1, &b->vao);
    return 1;
}

/* png_load_strips -> the bound texture: its storage at the first strip, then each strip in place */
typedef struct { int w, h, made; } WideUpload;
static int wide_strip(void *ctx, int w, int h, int y0, int rows, const unsigned char *rgba)
{
    WideUpload *up = (WideUpload *)ctx;
    if (!up->made) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        up->w = w; up->h = h; up->made = 1;
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y0, w, rows, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    return 1;
}

/* the wide picture of the background whose draws are b->keep: <pack>/local/wide/<KEY>.png for the first of their textures' keys
 * that has one, loaded once per key (0: none). Only the picture's own draws (keep 1) count, not the layers under it (keep 2): the
 * menus' glow quads are the same on every screen that has them, and the track-select picture would find the main menu's. */
static void wide_lookup(HleRenderer *r, const HleFrame *f, HleBackdrop *b)
{
    const char *root = r->textures.local.root;
    uint64_t first = 0;
    for (int i = 0; i < f->ndraws && !first; i++)
        if (b->keep[i] == 1 && f->draws[i].tex[0] >= 0 && f->draws[i].tex[0] < f->ntex) first = f->tex[f->draws[i].tex[0]].key;
    if (b->wideLooked && b->wideKey == first) return;
    if (b->wide) { glDeleteTextures(1, &b->wide); b->wide = 0; }
    b->cover = 0; b->coverLayers = 0;
    b->wideLooked = 1; b->wideKey = first;
    if (!root || !first) return;
    for (int i = 0; i < f->ndraws; i++) {
        if (b->keep[i] != 1 || f->draws[i].tex[0] < 0 || f->draws[i].tex[0] >= f->ntex) continue;
        char path[1200];
        snprintf(path, sizeof path, "%s/wide/%016llX.png", root, (unsigned long long)f->tex[f->draws[i].tex[0]].key);
        /* in strips straight into the texture: the picture whole (27 MB at 4032x1680) is never in memory, so a heap left fragmented
         * by a race need not have it in one piece (it did not: program_heap's zone exhausted on leaving a race, and the page aborted) */
        WideUpload up = { 0, 0, 0 };
        glGenTextures(1, &b->wide);
        glBindTexture(GL_TEXTURE_2D, b->wide);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (!png_load_strips(path, 64, wide_strip, &up)) {
            glBindTexture(GL_TEXTURE_2D, 0);
            glDeleteTextures(1, &b->wide);
            b->wide = 0;
            continue;
        }
        int w = up.w, h = up.h;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenerateMipmap(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, 0);
        b->wideAspect = (float)w / (float)h;
        b->wideW = w; b->wideH = h;
        b->cover = 0;
        snprintf(path, sizeof path, "%s/wide/%016llX.cover", root, (unsigned long long)f->tex[f->draws[i].tex[0]].key);
        FILE *cf = fopen(path, "r");
        if (cf) {
            float x, y, pw, ph, rows;
            int look = 0, layers = 0;
            if (fscanf(cf, " picture %f %f %f %f rows %f look %d layers %d", &x, &y, &pw, &ph, &rows, &look, &layers) >= 5 && pw > 0 &&
                ph > 0 && rows > 0) {
                b->cover = 1;
                b->coverLook = look;
                b->coverLayers = layers;
                b->coverPic[0] = x; b->coverPic[1] = y; b->coverPic[2] = pw; b->coverPic[3] = ph; b->coverRows = rows;
            }
            fclose(cf);
        }
        fprintf(stderr, "[hle] front-end backdrop: wide picture %s (%dx%d)%s\n", path, w, h,
                b->cover ? (b->coverLayers ? ", covering, the under-layers in its holes" : ", covering") : "");
        return;
    }
}

void hle_backdrop_prepare(HleRenderer *r, HleFrame *f, int width, int height, const uint8_t *verts)
{
    HleBackdrop *b = &r->backdrop;
    b->ready = 0;
    if (b->encoding || !r->config.highQuality || !r->config.backdrop || r->config.raceLayout ||
        r->pass.pass != HLE_PASS_NORMAL) return;
    int wider = (float)width > (float)height * 4.0f / 3.0f + 1;
    if (b->keepFrame != f->serial || !b->keepValid) {   /* the frame's background draws, once per frame */
        if (b->keepCap < f->ndraws) {
            unsigned char *k = realloc(b->keep, (size_t)f->ndraws);
            if (!k) return;
            b->keep = k; b->keepCap = f->ndraws;
        }
        b->keepFound = hle_wide_backdrop_draws(f, f->verts, b->keep);
        b->keepFrame = f->serial; b->keepValid = 1;
    }
    if (!b->keepFound || !program_ready(b)) return;
    wide_lookup(r, f, b);
    b->useWide = b->wide != 0;
    int layered = b->useWide && b->cover && b->coverLayers;
    if (!wider && !(b->useWide && b->cover && !layered)) return;   /* a 4:3 target: only a covering picture without layers */
    if (b->useWide && !layered) {   /* the wide picture covers the sides: no 4:3 picture to encode */
        b->ready = 1;
        b->readyFrame = f->serial; b->readyW = width; b->readyH = height;
        return;
    }
    float x0, pwf;
    picture_span(width, height, &x0, &pwf);
    int pw = (int)lroundf(pwf);
    if ((b->artW != pw || b->artH != height || !b->fbo) && !targets_make(b, pw, height)) return;
    if (layered) {
        if (b->underCap < f->ndraws) {
            unsigned char *u = realloc(b->under, (size_t)f->ndraws);
            if (!u) return;
            b->under = u; b->underCap = f->ndraws;
        }
        for (int i = 0; i < f->ndraws; i++) b->under[i] = b->keep[i] == 2;
    }
    /* the background's draws alone, at 4:3, into the picture */
    GLint prevFbo = 0, vp[4] = { 0 };
    GLfloat cc[4] = { 0 };
    prevFbo = gl_state_framebuffer();
    gl_state_viewport_now(vp);
    gl_state_clear_color_now(cc);
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_FRAMEBUFFER, b->fbo);
    glViewport(0, 0, pw, height);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    glClearColor(0, 0, 0, 1);   /* the hosts' clear */
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    HleEncodePass pass = r->pass;
    float aspect = r->config.aspect;
    int samples = r->samples;
    memset(&r->pass, 0, sizeof r->pass);
    r->pass.filter = b->keep;
    if (layered) r->pass.filter = b->under;   /* the under-layers alone (keep 2): the wide picture is drawn over them */
    r->pass.filterKeep = 1;
    r->config.aspect = 4.0f / 3.0f;
    r->samples = 1;
    b->encoding = 1;
    hle_renderer_encode(r, f, pw, height, verts);
    b->encoding = 0;
    r->samples = samples;
    r->config.aspect = aspect;
    r->pass = pass;
    glBindTexture(GL_TEXTURE_2D, b->art);
    glGenerateMipmap(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glClearColor(cc[0], cc[1], cc[2], cc[3]);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    b->ready = 1;
    b->readyFrame = f->serial; b->readyW = width; b->readyH = height;
}

/* the covering picture's place on a width x height target: the game's picture's left edge (px) and its scale (target px per wide
 * picture px); its top is the target's top */
void hle_backdrop_cover_place(const HleBackdrop *b, int width, int height, float *x0, float *scale)
{
    float pw = b->coverPic[2], ph = b->coverPic[3];
    float s = (float)width / pw, byRows = (float)height / (b->coverRows * ph), byHeight = (float)height / ph;
    if (s > byRows) s = byRows;
    if (s < byHeight) s = byHeight;
    *scale = s;
    *x0 = ((float)width - s * pw) / 2;
}

/* this frame's background is covered by the wide picture: its own draws are not drawn (hle_renderer_encode) */
int hle_backdrop_covers(const HleRenderer *r, const HleFrame *f, int width, int height)
{
    const HleBackdrop *b = &r->backdrop;
    return !b->encoding && b->ready && b->readyFrame == f->serial && b->readyW == width && b->readyH == height && b->useWide &&
           b->cover && r->config.backdrop;
}

void hle_backdrop_draw_sides(HleRenderer *r, const HleFrame *f, int width, int height)
{
    HleBackdrop *b = &r->backdrop;
    if (b->encoding || !b->ready || b->readyFrame != f->serial || b->readyW != width || b->readyH != height ||
        !r->config.backdrop) return;
    float x0, pw;
    picture_span(width, height, &x0, &pw);
    float lv = log2f(pw / BLUR_TEXELS_ACROSS);
    if (lv < 0) lv = 0;
    if (lv > (float)(b->levels - 1)) lv = (float)(b->levels - 1);
    glUseProgram(b->prog);
    glUniform4f(b->locPicture, x0, pw, (float)height, (float)width);
    glUniform4f(b->locBlur, lv, BLUR_BAND, 0, 0);
    glUniform4f(b->locShade, SHADE_NEAR, SHADE_FAR, 0, 0);
    int cover = b->useWide && b->cover;
    glUniform4f(b->locWide, b->wideAspect, cover ? 2.0f : b->useWide ? 1.0f : 0.0f, cover && b->coverLook ? 1.0f : 0.0f, 0);
    glUniform4f(b->locLayers, cover && b->coverLayers ? 1.0f : 0.0f, 0, 0, 0);
    if (cover) {
        float cx, cs;
        hle_backdrop_cover_place(b, width, height, &cx, &cs);
        glUniform4f(b->locCover, cx, cs, (float)b->wideW, (float)b->wideH);
        glUniform4f(b->locCoverPic, b->coverPic[0], b->coverPic[1], b->coverPic[2], b->coverPic[3]);
    }
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, b->useWide ? b->wide : 0);
    glBindSampler(1, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, b->art);
    glBindSampler(0, 0);
    glBindVertexArray(b->vao);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glEnable(GL_SCISSOR_TEST);
    int left = (int)ceilf(x0), right = (int)floorf(x0 + pw);
    if (cover) { glScissor(0, 0, width, height); glDrawArrays(GL_TRIANGLES, 0, 3); }   /* the whole target */
    else {
        if (left > 0) { glScissor(0, 0, left, height); glDrawArrays(GL_TRIANGLES, 0, 3); }
        if (right < width) { glScissor(right, 0, width - right, height); glDrawArrays(GL_TRIANGLES, 0, 3); }
    }
    glDisable(GL_SCISSOR_TEST);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glUseProgram(0);
}

void hle_backdrop_free(HleRenderer *r)
{
    HleBackdrop *b = &r->backdrop;
    targets_free(b);
    if (b->prog) glDeleteProgram(b->prog);
    if (b->vao) glDeleteVertexArrays(1, &b->vao);
    if (b->wide) glDeleteTextures(1, &b->wide);
    free(b->keep);
    free(b->under);
    memset(b, 0, sizeof *b);
}
