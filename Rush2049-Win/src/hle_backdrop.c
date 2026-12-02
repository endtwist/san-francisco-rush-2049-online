/* Rush2049-Win/src/hle_backdrop.c — the front end's 4:3 background extended across a wider target (high quality; NOT the N64's
 * picture). Port of Rush2049-Mac/Sources/RenderHLE/RHLEBackdrop.swift; see there for the rules:
 *  - the background (hle_wide_backdrop_draws) drawn alone into a 4:3 picture of the target's height (an encode of its draws into
 *    a mipmapped texture, at the start of the frame's encode);
 *  - tiled (the menus): copies of the picture's edge band laid outward, each overlapping the one before and cross-faded in over
 *    it, the first over the picture's edge mirrored;
 *  - blurred (the title): the picture's edge band stretched across each side, blurred (a coarse mip level, a 9 x 9 Gaussian of
 *    taps over it) and darkened toward the target's edge.
 * Drawn before the frame's draws, which cover the 4:3 picture as before. Off (config.backdrop none, high quality off, a 4:3 target,
 * the race layout, no full-screen background): nothing is drawn. */
#include "hle_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TILE_BAND 0.20f          /* tiled: the picture's edge band the sides are made of (picture widths) */
#define SEAM_FADE 0.05f          /* tiled: the overlap of neighbouring copies, cross-faded (picture widths) */
#define BLUR_BAND 0.10f          /* blurred: the edge band stretched across a side (picture widths) */
#define BLUR_TEXELS_ACROSS 64.0f /* blurred: the blur's mip level is the one about this many texels across the picture */
#define SHADE_NEAR 0.50f         /* blurred: the sides' brightness next to the picture */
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
"uniform vec4 u_style;     // style (1 tiled, 2 blurred), blur mip level, cross-fade width, edge band (picture widths)\n"
"uniform vec4 u_shade;     // blurred: brightness at the picture's edge, at the target's edge\n"
"layout(location = 0) out vec4 o_color;\n"
"void main() {\n"
"    float p = (gl_FragCoord.x - u_picture.x) / u_picture.y;\n"
"    float v = gl_FragCoord.y / u_picture.z;\n"
"    bool left = p < 0.0;\n"
"    float band = u_style.w;\n"
"    if (u_style.x < 1.5) {\n"
"        float fade = u_style.z, period = band - fade;\n"
"        float d = left ? -p : p - 1.0;\n"
"        float copy = floor(d / period), local = d - copy * period;\n"
"        float here = band - local;\n"
"        float before = copy < 0.5 ? local : fade - local;\n"
"        vec2 a = vec2(left ? here : 1.0 - here, v), b = vec2(left ? before : 1.0 - before, v);\n"
"        float w = smoothstep(0.0, fade, local);\n"
"        o_color = vec4(mix(textureLod(u_art, b, 0.0).rgb, textureLod(u_art, a, 0.0).rgb, w), 1.0);\n"
"        return;\n"
"    }\n"
"    float sideWidth = left ? u_picture.x / u_picture.y : (u_picture.w - u_picture.x - u_picture.y) / u_picture.y;\n"
"    float t = clamp((left ? -p : p - 1.0) / max(sideWidth, 1e-4), 0.0, 1.0);\n"
"    float x = left ? t * band : 1.0 - t * band;\n"
"    float lv = u_style.y;\n"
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
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev);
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
    b->locStyle = glGetUniformLocation(b->prog, "u_style");
    b->locShade = glGetUniformLocation(b->prog, "u_shade");
    glUseProgram(b->prog);
    glUniform1i(glGetUniformLocation(b->prog, "u_art"), 0);
    glUseProgram(0);
    glGenVertexArrays(1, &b->vao);
    return 1;
}

void hle_backdrop_prepare(HleRenderer *r, HleFrame *f, int width, int height, const uint8_t *verts)
{
    HleBackdrop *b = &r->backdrop;
    b->ready = 0;
    if (b->encoding || !r->config.highQuality || r->config.backdrop == HLE_BACKDROP_NONE || r->config.raceLayout ||
        r->pass.pass != HLE_PASS_NORMAL || (float)width <= (float)height * 4.0f / 3.0f + 1) return;
    if (b->keepFrame != f->serial || !b->keepValid) {   /* the frame's background draws, once per frame */
        if (b->keepCap < f->ndraws) {
            unsigned char *k = realloc(b->keep, (size_t)f->ndraws);
            if (!k) return;
            b->keep = k; b->keepCap = f->ndraws;
        }
        b->keepFound = hle_wide_backdrop_draws(f, f->verts, b->keep);
        b->keepTitle = b->keepFound && hle_wide_backdrop_is_title(f, b->keep);
        b->keepFrame = f->serial; b->keepValid = 1;
    }
    if (!b->keepFound || !program_ready(b)) return;
    float x0, pwf;
    picture_span(width, height, &x0, &pwf);
    int pw = (int)lroundf(pwf);
    if ((b->artW != pw || b->artH != height || !b->fbo) && !targets_make(b, pw, height)) return;
    /* the background's draws alone, at 4:3, into the picture */
    GLint prevFbo = 0, vp[4] = { 0 };
    GLfloat cc[4] = { 0 };
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, cc);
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

void hle_backdrop_draw_sides(HleRenderer *r, const HleFrame *f, int width, int height)
{
    HleBackdrop *b = &r->backdrop;
    if (b->encoding || !b->ready || b->readyFrame != f->serial || b->readyW != width || b->readyH != height ||
        r->config.backdrop == HLE_BACKDROP_NONE) return;
    float x0, pw;
    picture_span(width, height, &x0, &pw);
    float lv = log2f(pw / BLUR_TEXELS_ACROSS);
    if (lv < 0) lv = 0;
    if (lv > (float)(b->levels - 1)) lv = (float)(b->levels - 1);
    int style = b->keepTitle && b->keepFrame == f->serial ? HLE_BACKDROP_BLURRED : r->config.backdrop;   /* the title's art: blurred */
    int tiled = style == HLE_BACKDROP_TILED;
    glUseProgram(b->prog);
    glUniform4f(b->locPicture, x0, pw, (float)height, (float)width);
    glUniform4f(b->locStyle, (float)style, lv, SEAM_FADE, tiled ? TILE_BAND : BLUR_BAND);
    glUniform4f(b->locShade, SHADE_NEAR, SHADE_FAR, 0, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, b->art);
    glBindSampler(0, 0);
    glBindVertexArray(b->vao);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glEnable(GL_SCISSOR_TEST);
    int left = (int)ceilf(x0), right = (int)floorf(x0 + pw);
    if (left > 0) { glScissor(0, 0, left, height); glDrawArrays(GL_TRIANGLES, 0, 3); }
    if (right < width) { glScissor(right, 0, width - right, height); glDrawArrays(GL_TRIANGLES, 0, 3); }
    glDisable(GL_SCISSOR_TEST);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
}

void hle_backdrop_free(HleRenderer *r)
{
    HleBackdrop *b = &r->backdrop;
    targets_free(b);
    if (b->prog) glDeleteProgram(b->prog);
    if (b->vao) glDeleteVertexArrays(1, &b->vao);
    free(b->keep);
    memset(b, 0, sizeof *b);
}
