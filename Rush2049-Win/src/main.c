/* Rush2049-Win/src/main.c — Windows app entry (port of Sources/main.swift):
 * SDL2 window + OpenGL 3.3 core context, the display loop (game_update then
 * game_render per refresh, vsync), keyboard edges, in-app screenshots.
 *
 *   RUSH_SHOT="120:a.png,600:b.png"  screenshot at display frames 120 / 600
 *   RUSH_SHOT_QUIT=1                 quit after the last screenshot
 *   RUSH_WINDOW=1280x720             the window size (default 1500x940, within the display)
 *   RUSH_QUIT_AFTER=<seconds>        quit after that much wall time */
#include <SDL.h>
#include "gl.h"
#include "gcb.h"
#include "game.h"
#include "overlay.h"
#include "audio.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int frame; char path[512]; } Shot;
static Shot g_shots[32];
static int g_nshots;

static void parse_shots(void)
{
    const char *s = getenv("RUSH_SHOT");
    if (!s) return;
    char *dup = SDL_strdup(s), *save = NULL;
    for (char *p = SDL_strtokr(dup, ",", &save); p && g_nshots < 32; p = SDL_strtokr(NULL, ",", &save)) {
        char *colon = strchr(p, ':');
        if (!colon) continue;
        *colon = 0;
        g_shots[g_nshots].frame = atoi(p);
        snprintf(g_shots[g_nshots].path, sizeof g_shots[0].path, "%s", colon + 1);
        g_nshots++;
    }
    SDL_free(dup);
}

static void capture(const char *path, int w, int h, int frame, long field)
{
    unsigned char *px = (unsigned char *)malloc((size_t)w * h * 4), *flip = (unsigned char *)malloc((size_t)w * h * 4);
    if (!px || !flip) { free(px); free(flip); return; }
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (int y = 0; y < h; y++) memcpy(flip + (size_t)y * w * 4, px + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
    for (size_t i = 3; i < (size_t)w * h * 4; i += 4) flip[i] = 255;
    if (png_write(path, w, h, flip) == 0) fprintf(stderr, "[shot] %s frame %d game field %ld\n", path, frame, field);
    else fprintf(stderr, "[shot] FAILED %s\n", path);
    free(px); free(flip);
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    setvbuf(stderr, NULL, _IONBF, 0);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);

    SDL_DisplayMode dm;
    int ww = 1500, wh = 940;
    if (SDL_GetDesktopDisplayMode(0, &dm) == 0) {
        if (ww > dm.w - 40) ww = dm.w - 40;
        if (wh > dm.h - 80) wh = dm.h - 80;
    }
    const char *winSize = getenv("RUSH_WINDOW");   /* RUSH_WINDOW=WxH: the window's size (comparison frames, as the Mac app's) */
    if (winSize) { int w = 0, h = 0; if (sscanf(winSize, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) { ww = w; wh = h; } }
    if (app_background()) SDL_SetHint("SDL_WINDOW_NO_ACTIVATION_WHEN_SHOWN", "1");   /* automated runs: never take focus */
    SDL_Window *win = SDL_CreateWindow("San Francisco Rush 2049", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, ww, wh,
                                       SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!win) { fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError()); return 1; }
    SDL_GLContext ctx = SDL_GL_CreateContext(win);
    if (!ctx) { fprintf(stderr, "OpenGL 3.3 core context failed: %s\n", SDL_GetError()); return 1; }
    if (gl_load() != 0) { fprintf(stderr, "OpenGL entry points missing\n"); return 1; }
    SDL_GL_SetSwapInterval(1);
    fprintf(stderr, "[gl] %s / %s / %s\n", (const char *)glGetString(GL_VENDOR), (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    fprintf(stderr, "[resources] %s\n", res_dir());

    parse_shots();
    int shotQuit = getenv("RUSH_SHOT_QUIT") && !strcmp(getenv("RUSH_SHOT_QUIT"), "1");

    game_init();
    /* audio: the booted game's RSP audio tasks -> the bridge's high-level mixer -> SDL audio */
    audio_start();

    Uint8 held[SDL_NUM_SCANCODES], pressed[SDL_NUM_SCANCODES];
    memset(held, 0, sizeof held);
    int frames = 0, running = 1;
    double last = now_s();
    while (running) {
        memset(pressed, 0, sizeof pressed);
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
            case SDL_QUIT: running = 0; break;
            case SDL_KEYDOWN:
                if (e.key.keysym.scancode < SDL_NUM_SCANCODES) {
                    if (!e.key.repeat) pressed[e.key.keysym.scancode] = 1;
                    held[e.key.keysym.scancode] = 1;
                }
                if (e.key.keysym.scancode == SDL_SCANCODE_F3 && !e.key.repeat) overlay_toggle();   /* debug labels */
                if (e.key.keysym.scancode == SDL_SCANCODE_F11 && !e.key.repeat) {
                    Uint32 fs = SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN_DESKTOP;
                    SDL_SetWindowFullscreen(win, fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
                }
                break;
            case SDL_KEYUP:
                if (e.key.keysym.scancode < SDL_NUM_SCANCODES) held[e.key.keysym.scancode] = 0;
                break;
            case SDL_WINDOWEVENT:
                if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) memset(held, 0, sizeof held);
                break;
            default: break;
            }
        }
        game_update(held, pressed);
        if (game_wants_quit()) running = 0;
        int W, H;
        SDL_GL_GetDrawableSize(win, &W, &H);
        double now = now_s();
        float dt = (float)(now - last);
        last = now;
        game_render(W, H, dt);
        frames++;
        for (int i = 0; i < g_nshots; i++)
            if (g_shots[i].frame == frames) {
                capture(g_shots[i].path, W, H, frames, game_field());
                g_shots[i] = g_shots[--g_nshots];
                if (shotQuit && g_nshots == 0) running = 0;
                break;
            }
        SDL_GL_SwapWindow(win);
    }
    audio_stop();
    game_shutdown();
    SDL_GL_DeleteContext(ctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    fflush(NULL);
    /* the boot path parks N64 threads on host threads: never unwind them */
    _Exit(0);
}
