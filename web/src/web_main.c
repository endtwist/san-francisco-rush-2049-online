/* web/src/web_main.c — the web host's entry: the twin of Rush2049-Win/src/main.c for a browser tab.
 *
 * The page (web/shell.js) owns the loop: every requestAnimationFrame it calls web_frame, which polls SDL's keyboard events, runs
 * the game session (Rush2049-Win/src/game.c: one VI field per 1/60 s of wall time, the game's own boot or the RUSH_VENUE quick
 * start) and draws the game's frame with the HLE renderer (Rush2049-Win/src/hle*.c) on WebGL 2. The game itself runs on fibers
 * inside that call (game/native/fiber_emscripten.c): one Wasm instance, one thread.
 *
 * What the page hands in: the Gamepad API's first "standard" pad (web_set_gamepad), the audio rate once an AudioContext exists
 * (web_audio_start); what it reads: the mixer's samples (web_audio_pull), the Controller Pak's write count (web_pak_writes: it
 * then saves the IndexedDB folder), the field (web_field) and the rumble motor (host_gamepad_rumble calls the page).
 *
 * The settings are the other hosts' environment variables, which the page takes from the URL query (?RUSH_VENUE=track1):
 *   RUSH_SHOT="120:a.png,600:b.png"  captures at display frames 120 / 600 into /shots/<name> (the page saves them)
 *   RUSH_FIXEDSTEP=1                 one field per display frame (reproducible captures; RUSH_SHOT sets it too, game.c)
 * Every exported function that runs the game returns void: a call that switches fibers hands JavaScript no return value. */
#include <SDL.h>
#include <emscripten.h>
#include <emscripten/html5.h>
#include "gl.h"
#include "gcb.h"
#include "game.h"
#include "util.h"
#include "native/program_heap.h"
void web_online_install(void);   /* web_online.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ gamepad (the page reads the Gamepad API) */
static HostGamepad g_gamepad;
static int g_gamepad_connected;

/* the first "standard"-mapping gamepad, in HostGamepad's terms (web/shell.js maps the standard button indices) */
EMSCRIPTEN_KEEPALIVE void web_set_gamepad(int connected, unsigned buttons, float left_x, float left_y, float right_x, float right_y,
                                          float left_trigger, float right_trigger)
{
    g_gamepad_connected = connected != 0;
    g_gamepad.buttons = buttons;
    g_gamepad.left_x = left_x; g_gamepad.left_y = left_y;
    g_gamepad.right_x = right_x; g_gamepad.right_y = right_y;
    g_gamepad.left_trigger = left_trigger; g_gamepad.right_trigger = right_trigger;
}

int host_gamepad_read(HostGamepad *o)
{
    if (!g_gamepad_connected) return 0;
    *o = g_gamepad;
    return 1;
}

void host_gamepad_rumble(int on)
{
    EM_ASM({ if (Module.webRumble) Module.webRumble($0); }, on);
}

static int g_audio_rate;   /* the AudioContext rate once the page started audio, else 0 */

/* ------------------------------------------------------------------ audio (the page's AudioWorklet pulls gcb_audio_render) */
EMSCRIPTEN_KEEPALIVE void web_audio_start(int rate)
{
    gcb_audio_init((double)rate, 1);   /* GC_MIX_INTERP_SINC, as the Windows host */
    g_audio_rate = rate;
    const char *g = getenv("RUSH_AUDIO_GAIN");
    if (g) gcb_audio_set_gain((float)atof(g));
    fprintf(stderr, "[audio] running at %d Hz (gamecore mixer -> AudioWorklet)\n", rate);
}

const char *audio_status(void)   /* the debug overlay's audio label (Rush2049-Win/src/audio.h) */
{
    static char s[128];
    if (!g_audio_rate) return "audio off (the page starts it on the first key, click or gamepad)";
    snprintf(s, sizeof s, "audio %dk tasks %ld buf %d underruns %u", g_audio_rate / 1000, gcb_audio_tasks(), gcb_audio_buffered(), gcb_audio_underruns());
    return s;
}

/* the page's pull of the mixer ring: up to WEB_AUDIO_FRAMES stereo frames into one buffer it reads at web_audio_buffer_address.
 * (The exports take and return 32-bit values only: the module is wasm64 lowered to wasm32, where a pointer or a long crosses into
 * JavaScript as a BigInt.) */
#define WEB_AUDIO_FRAMES 2048
static float g_audio_out[2 * WEB_AUDIO_FRAMES];
EMSCRIPTEN_KEEPALIVE unsigned web_audio_buffer_address(void) { return (unsigned)(uintptr_t)g_audio_out; }
EMSCRIPTEN_KEEPALIVE int web_audio_buffered(void) { return gcb_audio_buffered(); }
EMSCRIPTEN_KEEPALIVE int web_audio_pull(int frames)
{
    if (frames > WEB_AUDIO_FRAMES) frames = WEB_AUDIO_FRAMES;
    if (frames <= 0) return 0;
    gcb_audio_render(g_audio_out, frames);   /* zero-fills on underrun */
    return frames;
}

/* ------------------------------------------------------------------ state the page reads */
EMSCRIPTEN_KEEPALIVE int web_field(void) { return (int)game_field(); }

void boot_pak_counts(int port, unsigned long *reads, unsigned long *writes);   /* game/boot/boot_pak.c: the accessory's reads and writes */

EMSCRIPTEN_KEEPALIVE unsigned web_pak_writes(void)
{
    unsigned total = 0;
    for (int port = 0; port < 4; port++) {
        unsigned long reads = 0, writes = 0;
        boot_pak_counts(port, &reads, &writes);
        total += (unsigned)writes;
    }
    return total;
}

/* ------------------------------------------------------------------ screenshots (RUSH_SHOT) */
typedef struct { int frame; char path[512]; } Shot;
static Shot g_shots[32];
static int g_nshots;

static void parse_shots(void)
{
    const char *s = getenv("RUSH_SHOT");
    if (!s) return;
    char *dup = strdup(s), *save = NULL;
    for (char *p = strtok_r(dup, ",", &save); p && g_nshots < 32; p = strtok_r(NULL, ",", &save)) {
        char *colon = strchr(p, ':');
        if (!colon) continue;
        *colon = 0;
        g_shots[g_nshots].frame = atoi(p);
        const char *name = strrchr(colon + 1, '/');
        snprintf(g_shots[g_nshots].path, sizeof g_shots[0].path, "/shots/%s", name ? name + 1 : colon + 1);
        g_nshots++;
    }
    free(dup);
}

static void capture(const char *path, int w, int h, int frame, long field)
{
    /* flipped in place, a row at a time: the view zone holds the image once besides what png_write needs */
    size_t row = (size_t)w * 4;
    unsigned char *px = (unsigned char *)malloc(row * (size_t)h), *line = (unsigned char *)malloc(row);
    if (!px || !line) { free(px); free(line); return; }
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (int y = 0; y < h / 2; y++) {
        unsigned char *a = px + (size_t)y * row, *b = px + (size_t)(h - 1 - y) * row;
        memcpy(line, a, row); memcpy(a, b, row); memcpy(b, line, row);
    }
    for (size_t i = 3; i < row * (size_t)h; i += 4) px[i] = 255;
    if (png_write(path, w, h, px) == 0) {
        fprintf(stderr, "[shot] %s frame %d game field %ld\n", path, frame, field);
        EM_ASM({ if (Module.webShot) Module.webShot(UTF8ToString($0), $1, $2); }, path, frame, (int)field);
        /* RUSH_SHOT_FRAME=1: the frame's packed draw list as well, <name>.rdlf (offline renders: tools/render/rhle_render, hle_gl_render) */
        const char *withFrame = getenv("RUSH_SHOT_FRAME");
        char framePath[600];
        size_t n = strlen(path);
        if (withFrame && !strcmp(withFrame, "1") && n > 4 && n < sizeof framePath && !strcmp(path + n - 4, ".png")) {
            snprintf(framePath, sizeof framePath, "%.*s.rdlf", (int)(n - 4), path);
            if (game_write_frame(framePath) == 0) EM_ASM({ if (Module.webShot) Module.webShot(UTF8ToString($0), $1, $2); }, framePath, frame, (int)field);
        }
    } else {
        fprintf(stderr, "[shot] FAILED %s\n", path);
    }
    free(px); free(line);
}

/* ------------------------------------------------------------------ the heap's zones (game/native/program_heap.h)
 * The host is a view pass from start to end: SDL, the renderer, the page's buffers and the mixer allocate in the view zone. Only the
 * game's own run (the bridge's machine scope: boot, fields, the cartridge map, the accessories) allocates in the sim zone, so the sim
 * zone's layout is the same on every peer, whatever the browser, the window size or the drawing did. */
#define MACHINE_SCOPE_DEPTH 8
static int g_machine_scope_saved[MACHINE_SCOPE_DEPTH], g_machine_scope_depth;
static void machine_scope_enter(void)
{
    int depth = program_heap_view_suspend();
    if (g_machine_scope_depth < MACHINE_SCOPE_DEPTH) g_machine_scope_saved[g_machine_scope_depth] = depth;
    g_machine_scope_depth++;
}
static void machine_scope_leave(void)
{
    if (g_machine_scope_depth == 0) return;
    g_machine_scope_depth--;
    program_heap_view_resume(g_machine_scope_depth < MACHINE_SCOPE_DEPTH ? g_machine_scope_saved[g_machine_scope_depth] : 1);
}

/* ------------------------------------------------------------------ window, loop */
static SDL_Window *g_window;
static Uint8 g_held[SDL_NUM_SCANCODES];
static int g_frames;

/* WebGL 2 has no GL_DEPTH_CLAMP; EXT_depth_clamp adds it where the browser has it, else the shaders clamp the depth
 * (Rush2049-Win/src/hle_shaders.c RUSH_DEPTH_CLAMP_IN_SHADER) */
static void shader_prelude_choose(void)
{
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx = emscripten_webgl_get_current_context();
    int depth_clamp = ctx && emscripten_webgl_enable_extension(ctx, "EXT_depth_clamp");
    gl_shader_prelude = depth_clamp ? "#version 300 es\nprecision highp float;\nprecision highp int;\n"
                                    : "#version 300 es\nprecision highp float;\nprecision highp int;\n#define RUSH_DEPTH_CLAMP_IN_SHADER 1\n";
    fprintf(stderr, "[gl] EXT_depth_clamp %s\n", depth_clamp ? "on" : "missing: the depth is clamped in the shaders");
    EM_ASM({ Module.webDepthClamp = $0; }, depth_clamp);
}

/* ------------------------------------------------------------------ the online match instance (RUSH_MATCH_INSTANCE=1)
 * A second instance of the app that the page starts at the ONLINE screens' countdown end (web/online's browser page): no boot of
 * its own; the page runs gcb_match_begin and the ticks (web_match.c, NetMatch) and calls web_match_frame once per display frame to
 * draw the frame the game started last. */
static int g_match_instance;   /* RUSH_MATCH_INSTANCE=1 (the match simulated here) or view (simulated in a Worker) */

static uint32_t pixels_hash(int w, int h)
{
    unsigned char *px = (unsigned char *)malloc((size_t)w * h * 4);
    if (!px) return 0;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    uint32_t hash = 2166136261u;   /* FNV-1a 32 */
    for (size_t i = 0; i < (size_t)w * h * 4; i++) hash = (hash ^ px[i]) * 16777619u;
    free(px);
    return hash;
}

/* the page's capture of the next frame drawn (web_capture_next: tests of the online page), as a RUSH_SHOT capture */
static char g_capture_next[512];

EMSCRIPTEN_KEEPALIVE void web_capture_next(unsigned name)
{
    const char *n = (const char *)(uintptr_t)name, *base = strrchr(n, '/');
    snprintf(g_capture_next, sizeof g_capture_next, "/shots/%s", base ? base + 1 : n);
}

/* RUSH_SHOT_FIELDS=<first>:<step>:<count>: captures at game fields first, first + step, ... (the frame shown once the game has run
 * that field), named /shots/f<field>.png: the parity judge's sampled frames (tools/parity/replay.mjs), the same fields in every run */
static long g_fshot_first, g_fshot_step;
static int g_fshot_count, g_fshot_done, g_fshot_read;

static void take_field_shots(int W, int H)
{
    if (!g_fshot_read) {
        g_fshot_read = 1;
        const char *e = getenv("RUSH_SHOT_FIELDS");
        long a, b; int c;
        if (e && sscanf(e, "%ld:%ld:%d", &a, &b, &c) == 3 && b > 0 && c > 0) { g_fshot_first = a; g_fshot_step = b; g_fshot_count = c; }
    }
    if (g_fshot_done >= g_fshot_count) return;
    long f = game_field(), want = g_fshot_first + g_fshot_step * g_fshot_done;
    if (f < want) return;
    char path[64];
    snprintf(path, sizeof path, "/shots/f%06ld.png", want);
    capture(path, W, H, g_frames, f);
    while (g_fshot_done < g_fshot_count && g_fshot_first + g_fshot_step * g_fshot_done <= f) g_fshot_done++;
}

static void take_shots(int W, int H)
{
    take_field_shots(W, H);
    if (g_capture_next[0]) {
        capture(g_capture_next, W, H, g_frames, game_field());
        g_capture_next[0] = 0;
    }
    for (int i = 0; i < g_nshots; i++)
        if (g_shots[i].frame == g_frames) {
            capture(g_shots[i].path, W, H, g_frames, game_field());
            g_shots[i] = g_shots[--g_nshots];
            break;
        }
}

/* the drawing size: the canvas's own (its width and height attributes). SDL's window keeps the size it was made at (it is not
 * SDL_WINDOW_RESIZABLE: the page sizes the canvas, web/shell/shell.js sizeCanvas), and the page changes that size after a window resize,
 * a toggle of high quality or the frame governor's step to 1x density, which can come while the race has the screen and the screens'
 * instance draws nothing. Drawing at SDL's stale size into a canvas of another size zoomed the screens (the corner of a 2x frame). */
static void drawing_size(int *w, int *h)
{
    EM_ASM({ var c = Module.canvas; HEAP32[$0 >> 2] = c.width; HEAP32[$1 >> 2] = c.height; }, w, h);
    if (*w <= 0 || *h <= 0) SDL_GL_GetDrawableSize(g_window, w, h);
}

/* draw the game's latest frame; with want_hash, the FNV-1a 32 of the drawn pixels (0 otherwise) */
EMSCRIPTEN_KEEPALIVE unsigned web_match_frame(int want_hash)
{
    if (!g_match_instance) return 0;
    game_latch();
    int W, H;
    drawing_size(&W, &H);
    game_render(W, H, 1.0f / 60.0f);
    g_frames++;
    unsigned hash = want_hash ? pixels_hash(W, H) : 0;
    take_shots(W, H);
    SDL_GL_SwapWindow(g_window);
    return hash;
}

/* RUSH_MATCH_INSTANCE=view: the frame web_view_put_frame handed over becomes the renderer's newest (and the one before it the older of
 * the pair it interpolates), without a draw; the page calls it for each frame that came between two draws */
EMSCRIPTEN_KEEPALIVE void web_view_take_frame(void)
{
    if (g_match_instance) game_take_frame();
}

/* the match's draw clock (web/online OnlineMatchRun.presentTick): the present time in match ticks, fractional; negative: none. The
 * frames then interpolate between the last two built (view only: hle.c factor_at), at an even pace whatever the display's rate. */
EMSCRIPTEN_KEEPALIVE void web_match_set_present_tick(double tick) { game_set_present_tick(tick >= 0, tick); }

/* the frames on screen as f64 at out: the newer built frame's tick, the older's, the last draw's blend factor, the frames built */
EMSCRIPTEN_KEEPALIVE void web_view_frame_clock(unsigned out) { game_view_frame_clock((double *)(uintptr_t)out); }

/* the page's High quality option (web/shell): 1 / 0, or -1 = the default (on with a texture pack). Kept in a host static, never in
 * the environment (which a match hashes), so peers may choose differently. */
EMSCRIPTEN_KEEPALIVE void web_set_high_quality(int on) { game_set_high_quality(on); }
/* the sound's resampler: 1 the windowed sinc (the default), 0 the 4-point cubic (the frame governor's step down on a slow machine) */
EMSCRIPTEN_KEEPALIVE void web_set_audio_interp(int sinc) { gcb_audio_set_interp(sinc ? 1 : 0); }

/* the last frame drawn: its car body calls with a GLB substitute and a draw in the scene, and those whose substitute was drawn (2 i32 at
 * out; tests: every one drawn) */
EMSCRIPTEN_KEEPALIVE void web_render_car_bodies(unsigned out) { game_car_bodies((int *)(uintptr_t)out); }

/* the screens' instance is paused while the match instance runs: on its return, the keys pressed meanwhile are forgotten */
EMSCRIPTEN_KEEPALIVE void web_input_flush(void)
{
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    memset(g_held, 0, sizeof g_held);
}

/* the page drops this instance (the match instance after the results): its DOM listeners go now, the rest with the module */
EMSCRIPTEN_KEEPALIVE void web_instance_release(void)
{
    emscripten_html5_remove_all_event_listeners();
}

/* the program heap's zones (game/native/program_heap.h) as u32 words at out: base, top, limit, live bytes, peak bytes */
EMSCRIPTEN_KEEPALIVE void web_heap_zone(int zone, unsigned out)
{
    ProgramZoneInfo z;
    program_heap_zone_info(zone ? PROGRAM_ZONE_VIEW : PROGRAM_ZONE_SIM, &z);
    uint32_t *o = (uint32_t *)(uintptr_t)out;
    o[0] = (uint32_t)(uintptr_t)z.base; o[1] = (uint32_t)(uintptr_t)z.top; o[2] = (uint32_t)(uintptr_t)z.limit;
    o[3] = (uint32_t)z.live_bytes; o[4] = (uint32_t)z.peak_bytes;
}

EMSCRIPTEN_KEEPALIVE void web_frame(void)
{
    if (g_match_instance) return;
    Uint8 pressed[SDL_NUM_SCANCODES];
    memset(pressed, 0, sizeof pressed);
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_KEYDOWN:
            if (e.key.keysym.scancode < SDL_NUM_SCANCODES) {
                if (!e.key.repeat) pressed[e.key.keysym.scancode] = 1;
                g_held[e.key.keysym.scancode] = 1;
            }
            break;
        case SDL_KEYUP:
            if (e.key.keysym.scancode < SDL_NUM_SCANCODES) g_held[e.key.keysym.scancode] = 0;
            break;
        case SDL_WINDOWEVENT:
            if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) memset(g_held, 0, sizeof g_held);
            break;
        default: break;
        }
    }
    game_update(g_held, pressed);
    int W, H;
    drawing_size(&W, &H);
    game_render(W, H, 1.0f / 60.0f);
    g_frames++;
    take_shots(W, H);
    SDL_GL_SwapWindow(g_window);
}


int main(void)
{
    setvbuf(stderr, NULL, _IONBF, 0);
    gcb_set_view_scope(program_heap_view_enter, program_heap_view_leave);
    gcb_set_machine_scope(machine_scope_enter, machine_scope_leave);
    program_heap_view_enter();   /* the host's own allocations: the view zone, for good */
    /* RUSH_MATCH_INSTANCE=sim: an online match's simulation in a Worker (web/online/src/browser/sim-worker.ts): no window, no
     * renderer; every frame is built at its gfx task's start and handed to the page as bytes (web_frame_transfer.c) */
    const char *mi = getenv("RUSH_MATCH_INSTANCE");
    if (mi && !strcmp(mi, "sim")) {
        gcb_hle_set_build_on_record(1);
        fprintf(stderr, "[sim] the match's simulating instance: no renderer\n");
        EM_ASM({ if (Module.webReady) Module.webReady(); });
        return 0;
    }
    /* SDL's Emscripten port yields to the browser in SDL_GL_SwapWindow (emscripten_sleep(0)) when the build has Asyncify. Here
     * Asyncify is the game's fibers, and the page owns the loop: a yield inside web_frame would unwind a call that JavaScript made
     * and rewind it later from the event loop (with no Asyncify data: the page faults). The page swaps after every frame anyway. */
    SDL_SetHint(SDL_HINT_EMSCRIPTEN_ASYNCIFY, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    int ww = 640, wh = 480;
    EM_ASM({ var c = Module.canvas; HEAP32[$0 >> 2] = c.width; HEAP32[$1 >> 2] = c.height; }, &ww, &wh);
    g_window = SDL_CreateWindow("San Francisco Rush 2049", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, ww, wh, SDL_WINDOW_OPENGL);
    if (!g_window) { fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError()); return 1; }
    /* SDL's beforeunload handler returns "" (no confirmation). With the wasm64 lowering the pointer reaches Emscripten's handler as a
     * BigInt, and its UTF8ToString threw "Cannot mix BigInt and other types" on every page unload. It is removed (a NULL callback
     * takes every beforeunload handler off: registering another one only adds a listener beside SDL's). SDL's handler only posted
     * SDL_APP_TERMINATING, which nothing here watches. */
    emscripten_set_beforeunload_callback(NULL, NULL);
    SDL_GLContext ctx = SDL_GL_CreateContext(g_window);
    if (!ctx) { fprintf(stderr, "WebGL 2 context failed: %s\n", SDL_GetError()); return 1; }
    fprintf(stderr, "[gl] %s / %s / %s\n", (const char *)glGetString(GL_VENDOR), (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    shader_prelude_choose();
    fprintf(stderr, "[resources] %s\n", res_dir());
    parse_shots();
    const char *oh = getenv("RUSH_ONLINE_HOST");
    /* RUSH_MATCH_INSTANCE=view: the drawing half of a match simulated in a Worker: draws the frames the page hands it
     * (web_view_put_frame), runs no game */
    g_match_instance = mi && (!strcmp(mi, "1") || !strcmp(mi, "view"));
    if (g_match_instance) {
        game_init_view();   /* the page starts the machine: gcb_match_begin (web_match.c) */
    } else {
        if (oh && !strcmp(oh, "page")) web_online_install();   /* the ONLINE screens' host is the page's LobbyScreensHost */
        game_init();   /* the game's own power-on boot (or the RUSH_VENUE quick start) runs to its first field wait */
    }
    EM_ASM({ if (Module.webReady) Module.webReady(); });
    return 0;
}
