/* tools/render/hle_gl_render — offscreen OpenGL render of a packed frame (FRAMEDIR/frame.rdlf: the app's RUSH_SHOT_FRAME=1, or the runner's
 * --frame-dump-at) through the GL host's renderer (Rush2049-Win/src hle_*.c, the same code the web build runs on WebGL 2). Twin of
 * tools/render/rhle_render (Metal). Development tool: renders of ROM-derived frames are never committed.
 *
 *   hle_gl_render FRAMEDIR OUT.png [--size WxH] [--resources DIR] [--pack DIR] [--hq] [--race-layout] [--look] [--no-models]
 *                 [--no-reflections] [--aspect W:H] [--stats] [--calls PREFIX] [--frames N]
 *   --frames N: render the frame N times and keep the last (the texture cache loads a few pack files per frame, HLE_TEX_FILE_BUDGET_MS:
 *   a big replacement set, the menus' background strips, is all in after a few frames, as in the app)
 *   --hq also turns on the front end's backdrop on a target wider than 4:3, as the GL host does (hle.c: config.backdrop)
 *   --look: the high-quality look's passes (hle_look.c; with --hq and --race-layout, as the race view of the web build)
 *   --stats: the car bodies with a GLB substitute and how many were drawn (hle_car_bodies), and the substituted calls' drawn pixels
 *   --calls PREFIX: each call of an object whose name starts with PREFIX: its level, substitute and screen box (tools/render/gl_test.sh)
 * Known here: with --hq on macOS's desktop GL 4.1 the volumetric trees' pass leaves the world black (the cars and the HUD drawn); render
 * with RUSH_TREES3D=0 meanwhile (not seen in the browser's WebGL 2; not looked into yet).
 * Build: tools/render/build_gl_render.sh (SDL2, zlib). */
#include "hle_internal.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(void)
{
    fprintf(stderr, "usage: hle_gl_render FRAMEDIR OUT.png [--size WxH] [--resources DIR] [--pack DIR] [--hq] [--race-layout] [--look] "
                    "[--no-models] [--no-reflections] [--aspect W:H] [--stats] [--calls PREFIX] [--frames N]\n");
}

/* the paint index of a colour comes from the game's paint table (gcb_paint_index), which a frame file does not carry: none, so a car body
 * takes its repaintable <OBJ>@paint.glb recoloured with the call's colours, as rhle_render does */
static int no_paint_index(uint16_t color) { (void)color; return -1; }
/* the frame's blob is read_file's, freed with the frame (the app's comes from the game bridge's build) */
void gcb_hle_free(void *p) { free(p); }

int main(int argc, char **argv)
{
    if (argc < 3) { usage(); return 2; }
    const char *frameDir = argv[1], *outPath = argv[2];
    const char *resources = "Rush2049-Mac/Resources", *pack = NULL, *callsPrefix = NULL;
    int width = 640, height = 480, highQuality = 0, raceLayout = 0, look = 0, models = 1, reflections = 1, stats = 0, frames = 1;
    float aspect = 4.0f / 3.0f;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--size") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &width, &height);
        else if (!strcmp(argv[i], "--resources") && i + 1 < argc) resources = argv[++i];
        else if (!strcmp(argv[i], "--pack") && i + 1 < argc) pack = argv[++i];
        else if (!strcmp(argv[i], "--hq")) highQuality = 1;
        else if (!strcmp(argv[i], "--race-layout")) raceLayout = 1;
        else if (!strcmp(argv[i], "--look")) look = 1;
        else if (!strcmp(argv[i], "--no-models")) models = 0;
        else if (!strcmp(argv[i], "--no-reflections")) reflections = 0;
        else if (!strcmp(argv[i], "--stats")) stats = 1;
        else if (!strcmp(argv[i], "--calls") && i + 1 < argc) callsPrefix = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--aspect") && i + 1 < argc) {
            float aw = 4, ah = 3;
            if (sscanf(argv[++i], "%f:%f", &aw, &ah) == 2 && ah > 0) aspect = aw / ah;
        } else { usage(); return 2; }
    }

    char path[1200];
    snprintf(path, sizeof path, "%s/frame.rdlf", frameDir);
    size_t len = 0;
    uint8_t *blob = read_file(path, &len);
    if (!blob) { fprintf(stderr, "hle_gl_render: cannot read %s\n", path); return 1; }
    HleFrame *frame = hle_frame_parse(blob, len);
    if (!frame) { fprintf(stderr, "hle_gl_render: %s is not a packed frame\n", path); return 1; }

    if (SDL_Init(SDL_INIT_VIDEO) != 0) { fprintf(stderr, "hle_gl_render: SDL_Init: %s\n", SDL_GetError()); return 1; }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_Window *window = SDL_CreateWindow("hle_gl_render", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 64, 64,
                                          SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    SDL_GLContext context = window ? SDL_GL_CreateContext(window) : NULL;
    if (!context || gl_load() != 0) { fprintf(stderr, "hle_gl_render: no GL 4.1 core context: %s\n", SDL_GetError()); return 1; }

    HleRenderer r;
    if (hle_renderer_init(&r, resources, pack) != 0) { fprintf(stderr, "hle_gl_render: renderer init failed\n"); return 1; }
    r.paintIndex = no_paint_index;
    r.models.buildsInBackground = 0;   /* every substitute built when first asked for: one render shows them */
    r.config.aspect = aspect;
    r.config.highQuality = highQuality;
    hle_tex_set_high_quality(&r.textures, highQuality);
    r.config.raceLayout = raceLayout;
    r.config.backdrop = highQuality && !raceLayout;
    r.config.substituteModels = models;
    r.config.reflections = reflections;
    r.config.smoothBodies = 1;

    uint8_t *px = NULL;
    if (look) {
        /* the look draws into the bound framebuffer: an FBO of the output size, read back as hle_renderer_render does */
        HleLook *L = hle_look_new(&r);
        if (!L) { fprintf(stderr, "hle_gl_render: the look cannot run here\n"); return 1; }
        GLuint fbo = 0, color = 0, depth = 0;
        glGenFramebuffers(1, &fbo);
        glGenTextures(1, &color);
        glBindTexture(GL_TEXTURE_2D, color);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glGenRenderbuffers(1, &depth);
        glBindRenderbuffer(GL_RENDERBUFFER, depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, width, height);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
        HleLookInputs in;
        memset(&in, 0, sizeof in);
        in.refreshInterval = 1.0 / 60;
        in.shownFields = 1;
        int drawn = 0;
        for (int k = 0; k < 8; k++) {   /* the TAA history settles over a few refreshes of the same frame */
            glViewport(0, 0, width, height);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            hle_env_update(&r, frame, NULL, 6);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            drawn = hle_look_draw(L, &r, frame, NULL, NULL, width, height, &in);
            if (!drawn) hle_renderer_encode(&r, frame, width, height, NULL);
        }
        if (!drawn) fprintf(stderr, "hle_gl_render: the look drew nothing (no 3D view): the frame without it\n");
        size_t row = (size_t)width * 4;
        uint8_t *up = malloc(row * (size_t)height);
        px = malloc(row * (size_t)height);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, up);
        for (int y = 0; y < height; y++) memcpy(px + (size_t)y * row, up + (size_t)(height - 1 - y) * row, row);
        free(up);
        hle_look_free(L);
    } else {
        for (int k = 1; k < frames; k++) free(hle_renderer_render(&r, frame, width, height));
        px = hle_renderer_render(&r, frame, width, height);
    }
    if (!px) { fprintf(stderr, "hle_gl_render: render failed\n"); return 1; }
    for (size_t i = 3; i < (size_t)width * height * 4; i += 4) px[i] = 255;
    png_write(outPath, width, height, px);
    printf("rendered %dx%d: calls substituted %d, draws submitted %d, car bodies %d drawn %d, models built %d failed %d -> %s\n", width, height,
           r.stats.callsSubstituted, r.stats.drawsSubmitted, r.stats.carBodies, r.stats.carBodiesDrawn, r.models.builds, r.models.failures, outPath);
    if (stats || callsPrefix) {
        size_t plen = callsPrefix ? strlen(callsPrefix) : 0;
        for (int ci = 0; ci < frame->ncalls; ci++) {
            const HleCall *c = &frame->calls[ci];
            if (c->objectIndex < 0 || c->objectIndex >= frame->nobjs) continue;
            const char *name = frame->objects[c->objectIndex].name;
            if (callsPrefix && strncmp(name, callsPrefix, plen) != 0) continue;
            if (!callsPrefix && strncmp(name, "CAR", 3) != 0) continue;
            printf("call %d %s lod %d draws %d substitute %s paint %04x %04x %04x\n", ci, name, c->lod, c->drawCount,
                   r.callModel && r.callModel[ci] ? "yes" : "no", c->paintColor[0], c->paintColor[1], c->paintColor[2]);
        }
    }
    free(px);
    hle_renderer_free(&r);
    SDL_GL_DeleteContext(context);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
