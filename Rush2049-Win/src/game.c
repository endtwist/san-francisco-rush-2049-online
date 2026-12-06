/* Rush2049-Win/src/game.c — port of Game/Game.swift, Game/GameCore.swift,
 * Input/PadInput.swift and Core/Settings.swift.
 *
 * The game's own power-on boot from the resources folder, its own start-up
 * screens and menus, its own race load: the decompiled spine (gcb_boot_*,
 * references/boot-and-threads.md). The host only feeds port-0 pad bytes
 * (pad_poll) and draws the game's frames (live renderer, hle.c).
 *
 * Developer quick start: RUSH_VENUE=<venue key | index> [RUSH_CAR=n] runs the
 * same boot; the game's own menus are driven by pad presses
 * (gcb_boot_quickstart) up to the race load of that venue, then the host pads
 * play it. Timing: one VI field per 1/60 s of wall time (fixed step 1
 * field/frame with RUSH_FIXEDSTEP=1, RUSH_SHOT or RUSH_AUTOPILOT, for
 * reproducible runs). The web host (web/) compiles this file too: its game controller is the browser's Gamepad API
 * (host_gamepad_read in web/src/web_main.c) and its Controller Pak folder is IndexedDB-backed (WEB_PAK_DIR). */
#include "game.h"
#include "gcb.h"
#include "gl.h"
#include "util.h"
#include "overlay.h"
#include "audio.h"
#include "hle.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static const char *env(const char *k) { const char *v = getenv(k); return v && *v ? v : NULL; }
static int env_is(const char *k, const char *v) { const char *e = env(k); return e && !strcmp(e, v); }

/* ------------------------------------------------------------------ venues */

/* The 19 venues in the game's own index order (0-5 tracks, 6-13 battle
 * arenas, 14-17 stunt arenas, 18 obstacle course; references/rom-and-resources.md). */
typedef struct { char name[16]; char key[16]; int index; } Venue;
static Venue g_venues[19];
static const int NVENUES = 19;

static void venues_init(void)
{
    int k = 0;
    for (int i = 1; i <= 6; i++, k++) { snprintf(g_venues[k].name, 16, "TRACK %d", i); snprintf(g_venues[k].key, 16, "track%d", i); g_venues[k].index = i - 1; }
    for (int i = 1; i <= 8; i++, k++) { snprintf(g_venues[k].name, 16, "BATTLE %d", i); snprintf(g_venues[k].key, 16, "battle%d", i); g_venues[k].index = i + 5; }
    for (int i = 1; i <= 4; i++, k++) { snprintf(g_venues[k].name, 16, "STUNT %d", i); snprintf(g_venues[k].key, 16, "stunt%d", i); g_venues[k].index = i + 13; }
    snprintf(g_venues[k].name, 16, "OBSTACLE 1"); snprintf(g_venues[k].key, 16, "obstacle1"); g_venues[k].index = 18;
}

/* Car names = the game's own text, read at run time: the car-name pointer
 * table at 0x80110D70 (-> strings 0x8011FA5C.., references/tracks-and-roads.md) in the game's
 * initial data section (gcb_resource_ram_read; no boot run).
 * The table ends where its entries stop pointing at printable strings. */
static char g_car_names[64][25];
static int g_ncars;

static void car_names_init(void)
{
    const uint32_t lo = 0x80110000u;
    const long size = 0x10000;
    static unsigned char buf[0x10000];
    if (gcb_resource_ram_read(res_dir(), lo, buf, size) != size) return;
#define R32(a) ((uint32_t)buf[(a) - lo] << 24 | (uint32_t)buf[(a) - lo + 1] << 16 | (uint32_t)buf[(a) - lo + 2] << 8 | buf[(a) - lo + 3])
    for (int i = 0; i < 64; i++) {
        uint32_t p = R32(0x80110D70u + (uint32_t)i * 4);
        if (p < lo || p >= lo + (uint32_t)size) break;
        int o = (int)(p - lo), n = 0, ok = 1;
        while (o + n < size && buf[o + n] && n < 24) { if (buf[o + n] < 0x20 || buf[o + n] >= 0x7F) ok = 0; n++; }
        if (!n || !ok) break;
        memcpy(g_car_names[g_ncars], buf + o, (size_t)n);
        g_car_names[g_ncars][n] = 0;
        g_ncars++;
    }
#undef R32
}

static const char *car_name(int i)
{
    static char b[16];
    if (i >= 0 && i < g_ncars) return g_car_names[i];
    snprintf(b, sizeof b, "CAR %d", i);
    return b;
}

/* the game's racing states (game state word 0x801174B4): 0x200000 = race frame
 * before GO, 0x400000 = in race ( rule 3, P5), and no in-race panel up:
 * the state word stays 0x400000 while the pause menu is shown, so a paused race is told
 * by the game's own panel kind 0x801170FC (1 = pause menu, other nonzero = its
 * sub-screens; the game freezes the race sim while it is nonzero). A paused race counts
 * as a menu for the keyboard mapping (references/input-and-controls.md bug 1). */
static int game_is_racing(void)
{
    uint32_t gs = gcb_game_state();
    return (gs == 0x00200000u || gs == 0x00400000u) && gcb_race_panel() == 0;
}

/* ------------------------------------------------- N64 pad synthesis
 *. The host only produces what osContGetReadData would
 * deliver: a raw OSContPad button word + stick bytes for port 0. Everything
 * after that is ROM code in game/input (incl. the button remap and the
 * player's control config: gas = A, brake = B, gear up = R, gear down =
 * C-down, reverse = C-left). */

enum { N64_A = 0x8000, N64_B = 0x4000, N64_Z = 0x2000, N64_START = 0x1000, N64_DU = 0x0800, N64_DD = 0x0400,
       N64_DL = 0x0200, N64_DR = 0x0100, N64_L = 0x20, N64_R = 0x10, N64_CU = 8, N64_CD = 4, N64_CL = 2, N64_CR = 1 };

typedef struct { uint16_t buttons; int8_t sx, sy; } PadState;
static float g_steer_ramp;

#ifndef __EMSCRIPTEN__
static SDL_GameController *g_pad;

static SDL_GameController *controller(void)
{
    if (g_pad && SDL_GameControllerGetAttached(g_pad)) return g_pad;
    if (g_pad) { SDL_GameControllerClose(g_pad); g_pad = NULL; }
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_IsGameController(i) && (g_pad = SDL_GameControllerOpen(i)) != NULL) {
            fprintf(stderr, "[input] controller connected: %s\n", SDL_GameControllerName(g_pad));
            break;
        }
    return g_pad;
}

/* the first game controller (SDL), as a HostGamepad; 0 when none is connected */
int host_gamepad_read(HostGamepad *o)
{
    SDL_GameController *g = controller();
    if (!g) return 0;
    static const SDL_GameControllerButton map[HOST_PAD_BUTTONS] = {
        SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_Y,
        SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, SDL_CONTROLLER_BUTTON_START,
        SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_LEFT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT };
    o->buttons = 0;
    for (int i = 0; i < HOST_PAD_BUTTONS; i++) if (SDL_GameControllerGetButton(g, map[i])) o->buttons |= 1u << i;
    o->left_trigger = SDL_GameControllerGetAxis(g, SDL_CONTROLLER_AXIS_TRIGGERLEFT) / 32767.0f;
    o->right_trigger = SDL_GameControllerGetAxis(g, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) / 32767.0f;
    /* SDL stick y is down-positive: negate so up = + (as GCController) */
    o->left_x = SDL_GameControllerGetAxis(g, SDL_CONTROLLER_AXIS_LEFTX) / 32767.0f;
    o->left_y = -SDL_GameControllerGetAxis(g, SDL_CONTROLLER_AXIS_LEFTY) / 32767.0f;
    o->right_x = SDL_GameControllerGetAxis(g, SDL_CONTROLLER_AXIS_RIGHTX) / 32767.0f;
    o->right_y = -SDL_GameControllerGetAxis(g, SDL_CONTROLLER_AXIS_RIGHTY) / 32767.0f;
    return 1;
}

/* the first game controller's rumble (SDL rumble has a duration: renewed while the motor runs) */
void host_gamepad_rumble(int on)
{
    SDL_GameController *g = controller();
    if (g) SDL_GameControllerRumble(g, on ? 0xC000 : 0, on ? 0xC000 : 0, on ? 1000 : 0);
}
#endif

/* The Rumble Pak's motor (gcb_rumble: the game's own osMotorStart / osMotorStop, references/controller-pak-and-saves.md) on the
 * first game controller's rumble; renewed while it runs. No controller or no rumble support: nothing happens. */
static void rumble_update(void)
{
    static int on = 0;
    static double last;
    int want = gcb_rumble(0) != 0;
    double now = now_s();
    if (want != on || (want && now - last > 0.4)) {
        host_gamepad_rumble(want);
        on = want;
        last = now;
    }
}

/* Port 0's pad from the held keys + the first game controller (the Mac
 * mapping, PadInput.swift). Every held key counts in the same tick (no key
 * repeat), so codes that hold several buttons at once work.
 *  - always: arrows / WASD = analog stick X and Y (full range), plus the matching
 *    D-pad bits outside races; Return / keypad Enter = START; X = A; Escape / Backspace = B;
 *    Space or Z = Z; Q = L; E or R = R; I / K / J / L = C-Up / C-Down / C-Left / C-Right
 *  - racing only (game state 0x200000 / 0x400000 and not paused, game_is_racing):
 *    Up / W also A (gas), Down / S also B (brake) */
static PadState pad_poll(const Uint8 *k, int racing)
{
    PadState p = { 0, 0, 0 };
    int up = k[SDL_SCANCODE_UP] || k[SDL_SCANCODE_W];
    int down = k[SDL_SCANCODE_DOWN] || k[SDL_SCANCODE_S];
    int left = k[SDL_SCANCODE_LEFT] || k[SDL_SCANCODE_A];
    int right = k[SDL_SCANCODE_RIGHT] || k[SDL_SCANCODE_D];
    /* the steering keys press the D-pad only outside races: in a race the game reads D-pad bits as
     * their own controls (e.g. D-pad right honks in stunt mode), so steering there is stick only */
    if (!racing) {
        if (up) p.buttons |= N64_DU;
        if (down) p.buttons |= N64_DD;
        if (left) p.buttons |= N64_DL;
        if (right) p.buttons |= N64_DR;
    }
    if (k[SDL_SCANCODE_RETURN] || k[SDL_SCANCODE_KP_ENTER]) p.buttons |= N64_START;
    if (k[SDL_SCANCODE_X]) p.buttons |= N64_A;
    if (k[SDL_SCANCODE_ESCAPE] || k[SDL_SCANCODE_BACKSPACE]) p.buttons |= N64_B;
    if (k[SDL_SCANCODE_SPACE] || k[SDL_SCANCODE_Z]) p.buttons |= N64_Z;
    if (k[SDL_SCANCODE_Q]) p.buttons |= N64_L;
    if (k[SDL_SCANCODE_E] || k[SDL_SCANCODE_R]) p.buttons |= N64_R;   /* R too: the key the room lobby's ROOM SETTINGS hint names */
    if (k[SDL_SCANCODE_I]) p.buttons |= N64_CU;
    if (k[SDL_SCANCODE_K]) p.buttons |= N64_CD;
    if (k[SDL_SCANCODE_J]) p.buttons |= N64_CL;
    if (k[SDL_SCANCODE_L]) p.buttons |= N64_CR;
    if (racing) {
        if (up) p.buttons |= N64_A;      /* gas */
        if (down) p.buttons |= N64_B;    /* brake */
    }
    float target = 0;
    if (left) target -= 1;
    if (right) target += 1;
    /* HOST: keys are digital; ramp the virtual stick X over ~0.15 s to full
     * range so a tap is not a full-lock jerk (an analog stick does this physically) */
    const float rate = 1.0f / 9.0f;
    if (target == 0) g_steer_ramp = 0;
    else { g_steer_ramp += target > 0 ? rate : -rate; if (g_steer_ramp > 1) g_steer_ramp = 1; if (g_steer_ramp < -1) g_steer_ramp = -1; }
    if (target != 0 && (g_steer_ramp > 0) != (target > 0)) g_steer_ramp = target * rate;
    float sx = g_steer_ramp * 80;
    float sy = (up ? 80.0f : 0.0f) - (down ? 80.0f : 0.0f);   /* stick Y (up = +) */

    /* game controller: A / B = A / B, right / left trigger = A (gas) / B (brake),
     * L1 / R1 = L / R, Y = Z, Start = START, D-pad = D-pad, left stick = analog
     * stick, right stick = C buttons, X = C-Left (reverse) */
    HostGamepad g;
    if (host_gamepad_read(&g)) {
#define HELD(b) ((g.buttons >> HOST_PAD_##b) & 1u)
        if (HELD(A) || g.right_trigger > 0.3f) p.buttons |= N64_A;
        if (HELD(B) || g.left_trigger > 0.3f) p.buttons |= N64_B;
        if (HELD(LEFT_SHOULDER)) p.buttons |= N64_L;
        if (HELD(RIGHT_SHOULDER)) p.buttons |= N64_R;
        if (HELD(X)) p.buttons |= N64_CL;
        if (HELD(Y)) p.buttons |= N64_Z;
        if (HELD(START)) p.buttons |= N64_START;
        if (HELD(DPAD_UP)) p.buttons |= N64_DU;
        if (HELD(DPAD_DOWN)) p.buttons |= N64_DD;
        if (HELD(DPAD_LEFT)) p.buttons |= N64_DL;
        if (HELD(DPAD_RIGHT)) p.buttons |= N64_DR;
#undef HELD
        if (g.right_y > 0.5f) p.buttons |= N64_CU;
        if (g.right_y < -0.5f) p.buttons |= N64_CD;
        if (g.right_x < -0.5f) p.buttons |= N64_CL;
        if (g.right_x > 0.5f) p.buttons |= N64_CR;
        if (fabsf(g.left_x) > fabsf(sx / 80)) sx = g.left_x * 80;     /* N64 stick range ~ +-80 */
        if (fabsf(g.left_y) > fabsf(sy / 80)) sy = g.left_y * 80;
    }
    float rx = roundf(sx), ry = roundf(sy);
    p.sx = (int8_t)(rx > 127 ? 127 : rx < -127 ? -127 : rx);
    p.sy = (int8_t)(ry > 127 ? 127 : ry < -127 ? -127 : ry);
    return p;
}

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
/* The web page's own mapping of keys and gamepads (web/online/src/browser/controls.ts: the player's bindings, players 1..4): the
 * page answers Module.webPadsPoll(racing) with the number of console ports it fills (0: none, pad_poll's map stands), then
 * Module.webPad(port) with each port's pad packed as the online protocol packs it (online/lib/protocol/types.ts packInput:
 * buttons << 16 | stick x byte << 8 | stick y byte). One call per tick, as pad_poll: the keys' steering ramp advances per tick. */
static int page_pads_poll(int racing, PadState out[4])
{
    int n = EM_ASM_INT({ return Module.webPadsPoll ? Module.webPadsPoll($0) | 0 : 0; }, racing);
    if (n > 4) n = 4;
    for (int port = 0; port < n; port++) {
        uint32_t w = (uint32_t)EM_ASM_INT({ return Module.webPad($0) | 0; }, port);
        out[port].buttons = (uint16_t)(w >> 16);
        out[port].sx = (int8_t)(uint8_t)(w >> 8);
        out[port].sy = (int8_t)(uint8_t)w;
    }
    return n;
}
#endif

/* -------------------------------------------------------------------- Game */

typedef enum { G_STARTING, G_BOOT } GState;

static struct {
    GState state;
    int quickStart;
    int selectedCar, selectedVenue;
    int aiEnabled;            /* the HOST dev switch "AI off" (H / RUSH_AI=0, gcb_set_ai_enabled) */
    int lapsApplied;
    double startTime;
    int paused, quit;
    int fixedStep;
    double tickAccum, lastTick;
    int interpOn;
    int hasPresentTick;       /* an online match's draw clock (game_set_present_tick): the frames interpolate on it */
    double presentTick;
    int frameNo;
    HleView *hle;
    int hleTried;
    struct { int field; uint16_t buttons; int8_t x, y; int hold; } script[512];
    int nscript;
} G;

static UIState ui;

/* Optional extra, NOT original behaviour (Settings.swift):
 * "Show EXIT GAME" enables the MAIN MENU's hidden row 9 on the boot path;
 * selecting it quits to the desktop. RUSH_SHOW_EXIT_GAME=1. */
static int show_exit_game(void) { return env_is("RUSH_SHOW_EXIT_GAME", "1"); }
/* NEW, NOT original behaviour: the ONLINE screens (MAIN MENU row 5). RUSH_ONLINE=1. */
static int online_screens(void) { return env_is("RUSH_ONLINE", "1"); }
/* NEW, NOT original behaviour: "Unlock all": every track, arena, car and car part available
 * (the game's own ALL CARS / ALL TRACKS / ALL PARTS switches); nothing of it is saved, and the CHEATS menu stays hidden.
 * RUSH_UNLOCK_ALL=1 / 0 turns it on / off. Unset, the build decides: RUSH_UNLOCK_ALL_DEFAULT, 1 in the web build (web/build.sh
 * WEB_UNLOCK_ALL), 0 here. On the web the page's ?RUSH_UNLOCK_ALL=0 also writes /unlock/off (web/shell/shell.js), a file-system
 * switch like the pack's /pack/off. */
#ifndef RUSH_UNLOCK_ALL_DEFAULT
#define RUSH_UNLOCK_ALL_DEFAULT 0
#endif
static int unlock_all(void)
{
    const char *e = env("RUSH_UNLOCK_ALL");
    if (e) return strcmp(e, "0") != 0;
#ifdef __EMSCRIPTEN__
    FILE *off = fopen("/unlock/off", "rb");
    if (off) { fclose(off); return 0; }
#endif
    return RUSH_UNLOCK_ALL_DEFAULT;
}

/* NEW, NOT original behaviour: "Start at the title": the MIDWAY legal screen is skipped, the game starts on its own title
 * (gcb_set_start_at_title_option). RUSH_START_AT_TITLE=1 / 0 turns it on / off. Unset, the build decides: RUSH_START_AT_TITLE_DEFAULT,
 * 1 in the web build (web/build.sh WEB_START_AT_TITLE), 0 here. Never with the quick start or a pad script: their presses are timed
 * from power-on. */
#ifndef RUSH_START_AT_TITLE_DEFAULT
#define RUSH_START_AT_TITLE_DEFAULT 0
#endif
static int start_at_title(void)
{
    const char *e = env("RUSH_START_AT_TITLE");
    return e ? strcmp(e, "0") != 0 : RUSH_START_AT_TITLE_DEFAULT;
}

/* the renderer (GL context current), created on first use */
static HleView *hle_view(void)
{
    if (!G.hle && !G.hleTried) {
        G.hleTried = 1;
        G.hle = hle_create();
        if (G.hle) hle_set_interp(G.hle, G.interpOn);
        else fprintf(stderr, "[hle] renderer unavailable\n");
    }
    return G.hle;
}

static void start_boot(void)
{
    /* pad script (tools/playable/scripts format: FIELD BUTTONS_HEX [X Y] [HOLD], # comments) for unattended runs */
    const char *sp = env("RUSH_BOOT_SCRIPT");
    unsigned char *txt = sp ? read_file(sp, NULL) : NULL;
    if (txt) {
        char *save = NULL;
        for (char *line = strtok_r((char *)txt, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *h = strchr(line, '#');
            if (h) *h = 0;
            int f, x = 0, y = 0, hold = 0;
            unsigned b;
            int n = sscanf(line, "%d %x %d %d %d", &f, &b, &x, &y, &hold);
            if (n >= 2 && G.nscript < 512) {
                G.script[G.nscript].field = f; G.script[G.nscript].buttons = (uint16_t)b;
                G.script[G.nscript].x = (int8_t)x; G.script[G.nscript].y = (int8_t)y; G.script[G.nscript].hold = hold;
                G.nscript++;
            }
        }
        free(txt);
    }
    G.state = G_BOOT;
    G.lastTick = now_s();
    if (G.quickStart) {
        /* RUSH_PLAYERS=2: the quick start through PLAYERS = 2 (a split-screen race; pad 2 is the second port's, the second gamepad on the web) */
        const char *np = env("RUSH_PLAYERS");
        if (np && atoi(np) == 2) gcb_boot_quickstart_players(g_venues[G.selectedVenue].index, G.selectedCar, 2);
        else gcb_boot_quickstart(g_venues[G.selectedVenue].index, G.selectedCar);
        G.aiEnabled = !env_is("RUSH_AI", "0");
        gcb_set_ai_enabled(G.aiEnabled);
        fprintf(stderr, "[boot] quick start: %s, car %d: the game's own menus driven by pad presses\n", g_venues[G.selectedVenue].name, G.selectedCar);
    }
    if (show_exit_game()) {
        gcb_set_exit_game_option(1);
        fprintf(stderr, "[boot] option Show EXIT GAME on (not original behaviour): MAIN MENU row 9 enabled, it quits to the desktop\n");
    }
    if (online_screens()) {
        gcb_set_online_option(1);
        fprintf(stderr, "[boot] option Online on (NEW, not original behaviour): MAIN MENU row 5 ONLINE opens the online screens (demo data)\n");
    }
    if (start_at_title() && !G.quickStart && G.nscript == 0) {
        gcb_set_start_at_title_option(1);
        fprintf(stderr, "[boot] option Start at the title on (NEW, not original behaviour): no MIDWAY legal screen\n");
    }
    if (unlock_all()) {
        gcb_set_unlock_all_option(1);
        fprintf(stderr, "[boot] option Unlock all on (NEW, not original behaviour): every track, arena, car and car part available (the game's ALL CARS / ALL TRACKS / ALL PARTS); nothing of it is saved\n");
    }
    /* controller accessories: RUSH_PAK (default "1:mem": a Controller Pak in controller 1, its
     * 32 KB image in the app's data folder %APPDATA%\Rush2049\Rush2049), before power-on.
     * The quick start's menu presses (gcb_boot_quickstart) assume a fresh profile: SELECT TRACK opens on the mode's
     * first venue. A profile on the saved pak opens it on the profile's track, so the presses land on another venue;
     * the quick start therefore runs with no accessory unless RUSH_PAK names one. */
    if (G.quickStart && !getenv("RUSH_PAK")) {
        fprintf(stderr, "[pak] quick start: no accessories (set RUSH_PAK for a pak)\n");
    } else {
#ifdef __EMSCRIPTEN__
        gcb_pak_setup(WEB_PAK_DIR);   /* the web host's IndexedDB-backed folder (web/src/web_main.c) */
#else
        char *pref = SDL_GetPrefPath("Rush2049", "Rush2049");
        if (pref) { size_t n = strlen(pref); if (n && (pref[n - 1] == '\\' || pref[n - 1] == '/')) pref[n - 1] = 0; }
        gcb_pak_setup(pref);
        if (pref) SDL_free(pref);
#endif
    }
    int rc = gcb_boot_start(res_dir());
    fprintf(stderr, "[boot] gcb_boot_start(%s) = %d; script steps %d\n", res_dir(), rc, G.nscript);
}

int game_init(void)
{
    venues_init();
    memset(&G, 0, sizeof G);
    G.aiEnabled = 1;
    G.quickStart = env("RUSH_VENUE") != NULL;
    gcb_init();
    /* cartridge (PI) reads of the decompiled code -> <resources>/data (no ROM image is opened) */
    int nres = gcb_resources_init(res_dir());
    if (nres >= 0) fprintf(stderr, "[resources] data/: %d cartridge ranges mapped (boot.bin + raw resources)\n", nres);
    else fprintf(stderr, "[resources] data/MANIFEST.txt missing: run tools/playable/make_resources.py %s\n", res_dir());
    car_names_init();

    G.fixedStep = env_is("RUSH_FIXEDSTEP", "1") || env("RUSH_SHOT") || env_is("RUSH_AUTOPILOT", "1");
    G.interpOn = !env_is("RUSH_HLE_INTERP", "0");
    ui.audioLabel = "AUDIO: RSP AUDIO TASKS -> HIGH-LEVEL MIXER";

    /* RUSH_VENUE=<venue key or index 0..18>, RUSH_CAR=<0..12>: developer quick start */
    const char *v = env("RUSH_VENUE");
    if (v) {
        char *end;
        long i = strtol(v, &end, 10);
        if (!*end && i >= 0 && i < NVENUES) G.selectedVenue = (int)i;
        else for (int k = 0; k < NVENUES; k++) if (!strcmp(g_venues[k].key, v)) G.selectedVenue = k;
    }
    const char *c = env("RUSH_CAR");
    if (c) { int i = atoi(c), mx = (g_ncars > 1 ? g_ncars : 1) - 1; G.selectedCar = i < 0 ? 0 : i > mx ? mx : i; }

    if (overlay_init() != 0) fprintf(stderr, "[render] overlay shaders failed\n");

    G.startTime = now_s();
    start_boot();
    return 0;
}

int game_init_view(void)
{
    venues_init();
    memset(&G, 0, sizeof G);
    car_names_init();
    G.fixedStep = 1;
    G.interpOn = 0;
    ui.audioLabel = "AUDIO: RSP AUDIO TASKS -> HIGH-LEVEL MIXER";
    if (overlay_init() != 0) fprintf(stderr, "[render] overlay shaders failed\n");
    G.startTime = now_s();
    G.state = G_BOOT;
    return 0;
}

void game_latch(void)
{
    HleView *h = hle_view();
    if (h) hle_latch(h);
}

/* the newest built frame becomes the renderer's (the pair the next draw interpolates moves on), without a draw: a view fed with
 * several frames between two draws (the web build's match simulated in a worker) keeps them all as pairs */
void game_take_frame(void)
{
    HleView *h = hle_view();
    if (!h) return;
    hle_latch(h);
    hle_update(h, G.frameNo);
}

/* Review runs of the car models (the Mac app's Game.swift devPaintCycle / devCamera). They write game state: RUSH_SHOT runs only,
 * never play (online matches start their instances with no settings in the environment).
 *   RUSH_DEV_PAINT_CYCLE=<first field>:<fields per paint>  from that field of the race, car 0 takes N64 paint colour 0, 1, ... 31
 *   RUSH_DEV_PAINT_TRIM=<field>:<second>:<third>           car 0's second and third paint colours (with the cycle: for every primary)
 *   RUSH_DEV_CAMERA=<field>:<view>                         from that field, the player's camera view (5: the finish camera's orbit) */
static struct { int read, cycleStart, cycleEvery, trimField, second, third, trimApplied, shown, cameraField, cameraView, cameraApplied; } g_dev;

static void dev_review(int field)
{
    if (!g_dev.read) {
        g_dev.read = 1;
        g_dev.cycleStart = g_dev.trimField = g_dev.cameraField = -1;
        g_dev.second = g_dev.third = -1;
        g_dev.shown = -1;
        const char *e;
        int a, b, c;
        if ((e = env("RUSH_DEV_PAINT_CYCLE")) && sscanf(e, "%d:%d", &a, &b) == 2 && b > 0) { g_dev.cycleStart = a; g_dev.cycleEvery = b; }
        if ((e = env("RUSH_DEV_PAINT_TRIM")) && sscanf(e, "%d:%d:%d", &a, &b, &c) == 3) { g_dev.trimField = a; g_dev.second = b; g_dev.third = c; }
        if ((e = env("RUSH_DEV_CAMERA")) && sscanf(e, "%d:%d", &a, &b) == 2) { g_dev.cameraField = a; g_dev.cameraView = b; }
    }
    uint32_t gs = gcb_game_state();
    if (g_dev.cycleStart < 0 && g_dev.trimField >= 0 && !g_dev.trimApplied && field >= g_dev.trimField && gs == 0x00400000u) {
        g_dev.trimApplied = 1;
        gcb_dev_paint(0, -1, g_dev.second, g_dev.third);
    }
    if (g_dev.cycleStart >= 0 && field >= g_dev.cycleStart && gs == 0x00400000u) {   /* racing: the car palettes exist */
        int k = (field - g_dev.cycleStart) / g_dev.cycleEvery % 32;
        if (k != g_dev.shown) {
            g_dev.shown = k;
            gcb_dev_paint(0, k, g_dev.second, g_dev.third);
            fprintf(stderr, "[paint] field %d: car 0 paint %d (state %08x)\n", field, k, (unsigned)gs);
        }
    }
    if (g_dev.cameraField >= 0 && !g_dev.cameraApplied && field >= g_dev.cameraField && (gs & 0x00600000u) != 0) {
        g_dev.cameraApplied = 1;
        gcb_dev_camera_view(g_dev.cameraView);
        fprintf(stderr, "[camera] field %d: view %d\n", field, g_dev.cameraView);
    }
}

/* Boot path: one VI field per 1/60 s tick (wall time; fixed step = 1 per frame). */
static void update_boot(const Uint8 *held)
{
    if (gcb_exit_game_requested()) {   /* the game ran EXIT GAME (option Show EXIT GAME) */
        fprintf(stderr, "[boot] EXIT GAME selected: quitting to the desktop\n");
        G.quit = 1;
        return;
    }
    int ticks = 1;
    if (!G.fixedStep) {
        double now = now_s(), d = now - G.lastTick;
        G.tickAccum += d < 0.25 ? d : 0.25;
        G.lastTick = now;
        ticks = (int)(G.tickAccum * 60);
        G.tickAccum -= ticks / 60.0;
    }
    for (int k = 0; k < ticks; k++) {
        int racing = game_is_racing();
#ifdef __EMSCRIPTEN__
        PadState page[4];
        int ports = page_pads_poll(racing, page);
        PadState pad = ports > 0 ? page[0] : pad_poll(held, racing);
        for (int port = 1; port < ports; port++) gcb_set_pad(port, page[port].buttons, page[port].sx, page[port].sy);
#else
        PadState pad = pad_poll(held, racing);
#endif
        GcbBootInfo bi;
        gcb_boot_info(&bi);
        int f = (int)bi.granted;
        for (int i = 0; i < G.nscript; i++) {
            if (G.script[i].field > f) continue;
            if (G.script[i].hold > 0 && f >= G.script[i].field + G.script[i].hold) pad.buttons = 0;
            else pad.buttons |= G.script[i].buttons;
            pad.sx = G.script[i].x; pad.sy = G.script[i].y;
        }
        if (G.quickStart) {                                             /* developer quick start: test drivers (host pad input) */
            if (env_is("RUSH_AUTOGAS", "1")) pad.buttons |= N64_A;     /* screenshots / soak runs */
            if (env_is("RUSH_AUTOPILOT", "1")) {                        /* steer along the game's road graph */
                pad.buttons |= N64_A;
                pad.sx = gcb_autopilot_stick(4);
            }
        }
        gcb_set_pad(0, pad.buttons, pad.sx, pad.sy);
        if (G.fixedStep) {   /* reproducible runs: the game has run every granted field; the frame shown is the one it started before that field's retrace */
            (void)gcb_boot_wait_field(bi.granted, 2000);
            HleView *h = hle_view();
            if (h) hle_latch(h);
        }
        if (G.quickStart) dev_review(f);
        gcb_boot_tick();
        rumble_update();     /* Rumble Pak motor -> controller rumble */
        if (G.quickStart && !G.lapsApplied && gcb_game_state() == 0x00200000u) {
            G.lapsApplied = 1;
            const char *l = env("RUSH_LAPS");
            if (l && atoi(l) > 0) gcb_set_laps_to_win(atoi(l));   /* the game's own laps option */
        }
    }
#ifdef __EMSCRIPTEN__
    /* the web build has one thread and builds only latched frames (hle.c syncBuild): at wall-time pace too, the frame shown is the
     * one the game started by the last field it ran (the game runs inside gcb_boot_tick there) */
    if (!G.fixedStep && ticks > 0) {
        HleView *h = hle_view();
        if (h) hle_latch(h);
    }
#endif
}

static void sync_ui(void)
{
    if (G.state != G_BOOT) return;
    GcbBootInfo bi;
    gcb_boot_info(&bi);
    ui.audioLabel = bi.audio_tasks > 0 ? "AUDIO: THE BOOTED GAME'S RSP AUDIO TASKS -> HIGH-LEVEL MIXER"
                                       : "AUDIO: RSP AUDIO TASKS -> HIGH-LEVEL MIXER; THE BOOTED GAME HAS POSTED NONE YET";
    char stubs[64] = "";
    for (int i = 0; i < bi.stubs && i < 4; i++) { char s[12]; snprintf(s, sizeof s, "%s%08X", i ? " " : "", bi.stub_addr[i]); strcat(stubs, s); }
    snprintf(ui.debugLine, sizeof ui.debugLine, "BOOT (game's own spine)  field %u  game frames %u  state %08X  gfx %ld  audio tasks %ld  stubs %d %s  %s",
             bi.field, bi.frames, bi.state, bi.gfx_tasks, bi.audio_tasks, bi.stubs, stubs, audio_status());
}

#define P(sc) (pressed[SDL_SCANCODE_##sc])

void game_update(const Uint8 *held, const Uint8 *pressed)
{
    if (G.quit) return;
    const char *q = env("RUSH_QUIT_AFTER");
    if (q && now_s() - G.startTime > atof(q)) { G.quit = 1; return; }
    if (G.state == G_BOOT && G.quickStart) {
        if (P(P)) G.paused = !G.paused;                                                          /* P (quick start) */
        if (P(H)) { G.aiEnabled = !G.aiEnabled; gcb_set_ai_enabled(G.aiEnabled); }              /* H: AI on/off */
        if (P(F6)) { G.interpOn = !G.interpOn; if (G.hle) hle_set_interp(G.hle, G.interpOn); }  /* F6: draw-time interpolation */
        if (P(F7) && G.hle) hle_set_high_quality(G.hle, !hle_high_quality(G.hle));             /* F7: high quality (hle.h) */
    }
    if (G.paused) return;
    switch (G.state) {
    case G_STARTING: break;
    case G_BOOT: update_boot(held); break;
    }
    sync_ui();
}

void game_render(int W, int H, float dt)
{
    (void)dt;
    G.frameNo++;
    /* one view: the game's own display lists, the gfx task its scheduler started */
    int active = G.state != G_STARTING;
    HleView *h = active ? hle_view() : NULL;
    if (h) hle_update(h, G.frameNo);
    glViewport(0, 0, W, H);
    glClearColor(0, 0, 0, 1);
    glDepthMask(GL_TRUE);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    /* high quality: drawn into a multisampled target, resolved into this framebuffer before the overlay */
    int multisampled = h ? hle_target_begin_view(h, W, H) : 0;
    /* the boot path has no draw-time interpolation clock (the Mac Renderer's presentTick stays nil); an online match's page passes one */
    if (h) hle_draw(h, W, H, G.hasPresentTick, G.presentTick);
    if (multisampled) hle_target_end_view(h, W, H);
    if (active) {
        snprintf(ui.hleLabel, sizeof ui.hleLabel, "%s", h ? hle_label(h) : "HLE: renderer unavailable");
        overlay_draw(&ui, W, H);
    }
}

long game_field(void)
{
    GcbBootInfo bi;
    gcb_boot_info(&bi);
    return (long)bi.field;
}

int game_wants_quit(void) { return G.quit; }

void game_car_bodies(int out[2]) { hle_car_bodies(G.hle, out); }
int game_write_frame(const char *path) { return hle_write_shown_frame(G.hle, path); }

void game_set_present_tick(int has, double tick)
{
    if ((has != 0) != G.interpOn) {   /* a draw clock turns the draw-time interpolation on (the match view starts with it off) */
        G.interpOn = has != 0;
        if (G.hle) hle_set_interp(G.hle, G.interpOn);
    }
    G.hasPresentTick = has != 0;
    G.presentTick = tick;
}

void game_view_frame_clock(double out[4])
{
    hle_frame_clock(G.hle, out);
}

void game_set_high_quality(int on)
{
    hle_set_high_quality_choice(on);
    if (G.hle) hle_set_high_quality(G.hle, hle_high_quality_default());
}

void game_shutdown(void)
{
    if (G.hle) hle_destroy(G.hle);
    G.hle = NULL;
#ifndef __EMSCRIPTEN__
    if (g_pad) SDL_GameControllerClose(g_pad);
#endif
}
