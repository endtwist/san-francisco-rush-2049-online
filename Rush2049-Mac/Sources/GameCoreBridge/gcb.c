/* GameCoreBridge/gcb.c -- host glue between the Swift app and the game. NOT game code: every game rule this file triggers is a game
 * function. What this file decides itself (the host thread that boots the game, the pad bytes the game reads, the frame the renderer shows,
 * the audio sink) is labelled HOST below. The game runs from its own boot (game/boot boot_run) on a host thread; there is no other start. */
#include "gcb.h"
#include "pp_rt.h"
#include "core.h"
#include "native/layout.h"
#include "native/app.h"  /* the race and car state as plain values */
#include "race/race_seats.h"   /* the host's match and seat table */
#include "native/frame_peaks.h"   /* the frame display-list peaks (gcb_frame_list_peaks) */
#include "native/pool_peaks.h"    /* the scene node and sound pool peaks (gcb_pool_peaks) */
#include "native/view_pass.h"     /* the view passes' record cache: a view region */
#include "race/view_state.h"       /* the state of this machine's views: left out of the sim hash */
#include "race/car_view_smooth.h"   /* the other cars eased after a rollback's correction: a view region */
#include "native/hw.h"   /* hw_gfx_task_submitted: a frame recorded when the game closes it */
#include "race/match_start.h"   /* match_race_load: the match seed at the race load */
#include "boot/online_link.h"   /* the ONLINE screens' statics: view regions */
#include "gcb_records.h"         /* the online records: their statics are view regions too */
/* gcb_online_handoff.c: not in every program that links the bridge (weak: absent, it has no statics to list) */
void gcb_online_handoff_regions(void (*add)(void *user, const void *p, size_t n), void *user) __attribute__((weak));
#include "native/platform.h"   /* AudioTask, kernel_host_yield / kernel_host_resume (fiber mode) */
#include "render/rdl.h"
#include "render/rdl_live.h"   /* rdl_live_track_objmap */
#include "render/view_detail.h"   /* gcb_set_view_detail */
#include "render/ghosting_style.h"   /* ghosting_cars_style_set */
#include "render/name_tags.h"   /* name_tags_set, name_tags_every_car_set */
extern u32 paint_colors_rgba5551[32];   /* car_model_tables_init: the 32 paint colours (gcb_paint_index) */
#include "audio/audio_thread.h"
#include "audio/audio_out.h"
/* game/render/render_view.c: host decision for the scenery-mask
 * call site 0x8009EBC0 (NULL = the ROM call; set to librender's
 * rdl_host_scenery_cull_rom so a wide view may force scenery on). */
extern int (*rdl_scenery_cull_hook)(int vp, const float eye[3], int rom_force_all);
int rdl_host_scenery_cull_rom(int vp, const float eye[3], int rom_force_all);
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <setjmp.h>

/* ---- start-up ------------------------------------------------------------
 * The game runs from its native code and calls its functions directly: the library has no call registry. */
extern void (*race_car_update_guard)(s32 slot, void (*update)(s32 slot));   /* game/race/sim_step.c */
static void car_update_guard(s32 slot, void (*update)(s32 slot));

int gcb_init(void)
{
    static int done;
    if (done) return 0;
    done = 1;
    race_car_update_guard = car_update_guard;   /* the fault guard and the "AI off" switch around each car update */
    rdl_scenery_cull_hook = rdl_host_scenery_cull_rom;   /* 4:3 host view = the ROM call exactly */
    return 0;
}


/* ---- input ---------------------------------------------------------------- */
/* the controller state the host hands to the game's pad read (the layout of OSContPad) */
typedef struct { u16 button; s8 stick_x; s8 stick_y; u8 errnum; } InContPad;
#define GCB_PAD_PORTS 16   /* the console's four controllers and the online version's seat pads 4..15 (boot.h) */
static InContPad g_pads[GCB_PAD_PORTS];
static uint8_t g_pad_present[GCB_PAD_PORTS];   /* seat pads 4..15: set once the host hands a state for the port */
void gcb_set_pad(int port, uint16_t buttons, int8_t sx, int8_t sy)
{
    if (port < 0 || port >= GCB_PAD_PORTS) return;
    g_pads[port].button = buttons; g_pads[port].stick_x = sx; g_pads[port].stick_y = sy; g_pads[port].errnum = 0;
    g_pad_present[port] = 1;
}
void gcb_clear_pad(int port)
{
    if (port < 4 || port >= GCB_PAD_PORTS) return;
    memset(&g_pads[port], 0, sizeof g_pads[port]);
    g_pad_present[port] = 0;
}

/* ---- the host's match and seat table (race/race_seats.h) ---------------------- */
void gcb_set_seat_match(int cars, int humans, int local_views, int autopilot)
{
    seat_match.cars = cars;
    seat_match.humans = humans;
    seat_match.local = local_views;
    seat_match.autopilot = autopilot;
}
void gcb_set_seat_setup(int seat, int model, int transmission, const int8_t parts[6], float wheel_front, float wheel_rear, const char *name)
{
    SeatSetup *setup;

    if (seat < 0 || seat >= RACE_SEATS) return;
    setup = &seat_setup[seat];
    setup->model = (s8)model;
    setup->transmission = (s8)transmission;
    setup->tune = parts[0]; setup->engine = parts[1]; setup->tires = parts[2];
    setup->frame = parts[3]; setup->paint = parts[4]; setup->wing = parts[5];
    setup->wheel_front = wheel_front;
    setup->wheel_rear = wheel_rear;
    memset(setup->name, 0, sizeof setup->name);
    if (name != NULL) strncpy((char *)setup->name, name, sizeof setup->name - 1);
    setup->set = 1;
}
void gcb_clear_seat_setup(int seat)
{
    if (seat < 0 || seat >= RACE_SEATS) return;
    memset(&seat_setup[seat], 0, sizeof seat_setup[seat]);
}

/* ---- frame ------------------------------------------------------------------ */
int gcb_num_cars(void) { return app_num_cars(); }
int gcb_player_car(void) { return app_player_car(); }
int gcb_player_car_of(int port) { return app_player_car_of(port); }
void gcb_car_scores(int car, GcbCarScores *out)
{
    out->battle_kills = app_car_battle_kills(car);
    out->team_kills = app_car_team_kills(car);
    out->stunt_score = app_car_stunt_score(car);
}

/* HOST fault guard (dev safety net, not game logic: it must never fire on states the original reaches). A function that dereferences a bad
 * address calls pp_fault(); in the validation build that is a test failure, in the app it would abort the process. The guard sits at the car
 * update (the call the sim step makes per car, race_car_update_guard): on a fault the car's state is restored to its pre-call bytes (the car skips this
 * update) and the fault is counted and logged (first 20). */
extern jmp_buf *pp_fault_jmp;
extern char pp_fault_msg[200];
static long g_faults;
static char g_last_fault[200];
long gcb_fault_count(void) { return g_faults; }
const char *gcb_last_fault(void) { return g_last_fault; }

static volatile int g_ai_enabled = 1;
static long g_ai_skipped;
void gcb_set_ai_enabled(int on) { g_ai_enabled = on != 0; }
long gcb_ai_skipped(void) { return g_ai_skipped; }

/* The car update of race_sim_step (game/race, the car index of a local player or the slot of an AI car), wrapped by the HOST: the fault
 * guard above plus the dev switch "AI off" (H key / RUSH_AI=0): when off, updates of cars whose kind is not 2 (human) are skipped. The
 * original has no such switch; with AI on (default) every call runs `update` unchanged. */
static u8 car_update_save[APP_CAR_STATE_MAX];   /* the car's state before its update (a view region: a scratch copy, of the view's camera too) */
static void car_update_guard(s32 slot, void (*update)(s32 slot))
{
    int i = (int)slot;
    if (i < 0 || i >= RACE_SEATS) { update(slot); return; }
    if (!g_ai_enabled && app_car_kind(i) != 2) { g_ai_skipped++; return; }
    u8 *save = car_update_save;
    app_car_state_save(i, save);
    jmp_buf jb, *prev = pp_fault_jmp;
    if (setjmp(jb)) {
        pp_fault_jmp = prev;
        app_car_state_restore(i, save);
        g_faults++;
        snprintf(g_last_fault, sizeof g_last_fault, "car %d: %s", i, pp_fault_msg);
        if (g_faults <= 20) fprintf(stderr, "GCB FAULT #%ld (car update skipped, state restored): %s\n", g_faults, g_last_fault);
        return;
    }
    static int noguard = -1;
    if (noguard < 0) noguard = getenv("GCB_NOGUARD") != NULL;   /* debug: let faults abort with a stack */
    pp_fault_jmp = noguard ? prev : &jb;
    update(slot);
    pp_fault_jmp = prev;
}

/* ---- audio ---------------------------------------------
 * game/audio: high-level MusyX mixer + SPSC ring. The producer side is the scheduler's RSP start of an audio task (osSpTaskStartGo of type 2,
 * game/native/hw.c), which hands the task's command list to the mixer sink gc_audio_attach installs (the ring AudioOutput.swift reads). */
static void gcb_audio_sink(const AudioTask *task, void *user);
void gcb_audio_init(double rate, int interp)
{
    gc_audio_init(rate, interp);
    gc_audio_attach();
    audio_set_sink(gcb_audio_sink, NULL);   /* the mixer, behind the bridge's view gate (rollback, below) */
}
int  gcb_audio_render(float *out, int frames) { return gc_audio_render(out, frames); }
void gcb_audio_set_gain(float g) { gc_audio_set_gain(g); }
void gcb_audio_set_interp(int interp) { gc_audio_set_interp(interp); }
int  gcb_audio_buffered(void) { return gc_audio_buffered(); }
unsigned gcb_audio_underruns(void) { return gc_audio_underruns(); }
unsigned gcb_audio_dropped(void) { return gc_audio_dropped(); }
unsigned audio_task_total(void);   /* native/platform.h: the tasks the engine handed to the platform layer */
/* the audio tasks the mixer got (audio_task_hand_off) */
long gcb_audio_tasks(void) { return (long)audio_task_total(); }
static int g_res_mapped;           /* cartridge ranges served from <resources>/data */

/* ---- the single resources folder --------
 * <resources>/data is written once by tools/playable/make_resources.py.
 * Cartridge reads the decompiled code makes through the PI (osPiStartDma
 * shim -> gc_pi_read: the MusyX sample streamer, raw resources) are served
 * from its files: boot.bin (cartridge 0x1000..0x101000) and every resource
 * the MANIFEST lists with method "raw" (bytes as stored on the cartridge, at
 * the ROM offset the game's own table gives). No ROM image is opened. */
/* the machine scope: around every bridge call that runs the game (the boot, a field, the cartridge map, the accessories). A host that
 * is a view pass itself (the web host) routes the machine's own allocations to the sim zone there (program_heap_view_suspend). */
static void (*g_machine_scope_enter)(void);
static void (*g_machine_scope_leave)(void);
static void machine_scope_enter(void) { if (g_machine_scope_enter) g_machine_scope_enter(); }
static void machine_scope_leave(void) { if (g_machine_scope_leave) g_machine_scope_leave(); }
void gcb_set_machine_scope(void (*enter)(void), void (*leave)(void)) { g_machine_scope_enter = enter; g_machine_scope_leave = leave; }

static int resources_init(const char *dir)
{
    char p[1024], line[512];
    snprintf(p, sizeof p, "%s/data/MANIFEST.txt", dir);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    gc_pi_unmap_all();
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        char name[64], id[16], meth[16];
        unsigned rom, size;
        if (line[0] == '#') continue;
        if (sscanf(line, "%63s %15s %x %15s %x", name, id, &rom, meth, &size) != 5) continue;
        if (strcmp(meth, "raw") && strcmp(meth, "ipl3")) continue;
        snprintf(p, sizeof p, "%s/data/%s", dir, name);
        if (gc_pi_map_file(rom, size, p, 0) == 0) n++;
    }
    fclose(f);
    g_res_mapped = n;
    return n;
}
int gcb_resources_init(const char *dir)
{
    machine_scope_enter();
    int n = resources_init(dir);
    machine_scope_leave();
    return n;
}

/* ---- rollback: the view side of the bridge -------------------------------------------------------------
 * HOST. What the bridge does for the screen and the speakers is per-machine view state, never simulation state: the frame recording at
 * each gfx task's RSP start (hle_boot_record and its frame store), the probe and the build, and the mixer that turns each audio task into
 * samples. With rollback (plans/online.md "Rollback in the game") the machine re-simulates fields it already ran, so:
 *   - while re-simulating (gcb_set_resimulating) no frame is recorded and no audio task is mixed: nothing is drawn twice and no sound
 *     plays twice. The game's own display-list build and audio command lists still run: they are game state;
 *   - every allocation of a view pass goes through the view scope hooks (gcb_set_view_scope: the program heap's view zone in the
 *     rollback builds, game/native/program_heap.h), so the simulation's heap layout never depends on whether this machine drew;
 *   - the bridge's view statics and the audio output's (gcb_view_regions) are left out of snapshots and hashes, and a restore keeps them. */
static int g_resimulating;
static long g_view_frames_recorded, g_view_frames_skipped, g_view_audio_mixed, g_view_audio_skipped, g_view_post_race_hidden;
static long long g_view_build_us;   /* the time the recorded frames took (gcb_view_counts) */
static RdlTexCache *g_tex_cache;   /* the decoded textures every build shares (rdl_tmem.c; view state: made in the view scope, kept by restores) */
static void (*g_view_scope_enter)(void);
static void (*g_view_scope_leave)(void);
static void view_scope_enter(void) { if (g_view_scope_enter) g_view_scope_enter(); }
static void view_scope_leave(void) { if (g_view_scope_leave) g_view_scope_leave(); }
void gcb_set_view_scope(void (*enter)(void), void (*leave)(void))
{
    g_view_scope_enter = enter;
    g_view_scope_leave = leave;
    view_pass_alloc_enter = enter;   /* the game's own view passes allocate there too (native/view_pass.h) */
    view_pass_alloc_leave = leave;
}
void gcb_set_resimulating(int on) { g_resimulating = on != 0; }
/* a host that runs several fields per display frame (an online match catching up) records only the frames it may show: the others
 * are never drawn, and recording one copies the pages the renderer reads. The audio is mixed either way. */
static int g_frames_off;
void gcb_set_frame_recording(int on) { g_frames_off = !on; }
int gcb_resimulating(void) { return g_resimulating; }
void gcb_view_counts(GcbViewCounts *out)
{
    out->frames_recorded = g_view_frames_recorded; out->frames_skipped = g_view_frames_skipped;
    out->audio_mixed = g_view_audio_mixed; out->audio_skipped = g_view_audio_skipped;
    out->build_us = g_view_build_us;
    uint64_t hits, misses;
    rdl_tex_cache_stats(g_tex_cache, &hits, &misses);
    out->tex_hits = (long long)hits; out->tex_misses = (long long)misses; out->tex_resets = (long long)rdl_tex_cache_resets(g_tex_cache);
    out->post_race_hidden = g_view_post_race_hidden;
}
static void gcb_audio_sink(const AudioTask *task, void *user)
{
    (void)user;
    if (g_resimulating) { g_view_audio_skipped++; return; }
    g_view_audio_mixed++;
    view_scope_enter();
    gc_audio_submit_task(task->commands, task->blocks);
    view_scope_leave();
}

/* ---- threaded boot path (references/boot-and-threads.md) ----------------------------
 * The game boots from its own decompiled spine (game/boot boot_run: IPL3 copy of data/boot.bin, boot thread, scheduler, game_loop ...) on a
 * host thread. The host provides only hardware (boot.h hooks):
 *   retrace  one VI field per host tick: the boot thread waits until the app granted the field (gcb_boot_tick, 60 Hz from wall time);
 *   pad      port 0 = gcb_set_pad, four controllers present (as every capture); with a quick start (gcb_boot_quickstart) the menu presses
 *            of the venue's pad script until the race is loaded;
 *   sp_task  the RSP of a graphics task (an audio task never reaches the hook: osSpTaskStartGo hands it to the mixer); a gfx
 *            task (type 1) is the frame the HLE renderer shows: the pages it reads are recorded at that moment (the display list is
 *            complete when the scheduler starts the task) and interpreted off-thread. */
#include "boot/boot.h"

#include <pthread.h>
static int g_boot;
static pthread_mutex_t g_bm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_bc = PTHREAD_COND_INITIALIZER;
static long g_boot_granted;
static int g_boot_stop, g_boot_rc = 1, g_boot_alive;
static u32 g_boot_field_now;
typedef struct HleSnap HleSnap;
static HleSnap *g_boot_snap;   /* the newest frame the boot thread recorded (under g_bm) */
static long g_hle_records;      /* the frames recorded (the RUSH_HLE_DEBUG log; view state) */
static void hle_boot_record(uint32_t task);
static uint32_t g_boot_task;
static long g_boot_gfx;
static char g_boot_dir[1024];
static int quickstart_pad(int ch, u16 *b, s8 *x, s8 *y);
#ifndef PLATFORM_FIBERS
#define PLATFORM_FIBERS 0
#endif
/* The boot thread waits for the field's grant. Threaded: on the condition variable gcb_boot_tick signals. Fiber mode (PLATFORM_FIBERS=1,
 * game/native/fiber.h): the machine runs on the host's own thread, inside gcb_boot_start and gcb_boot_tick; the wait hands the processor
 * back to the host (kernel_host_yield), and the next grant resumes it (kernel_host_resume). */
static int bh_retrace(void *u, u32 field)
{
    (void)u;
#if PLATFORM_FIBERS
    g_boot_field_now = field;
    while (!g_boot_stop && (long)field >= g_boot_granted) kernel_host_yield();
    return g_boot_stop;
#endif
    pthread_mutex_lock(&g_bm);
    g_boot_field_now = field;
    pthread_cond_broadcast(&g_bc);   /* gcb_boot_wait_field waits for the field */
    while (!g_boot_stop && (long)field >= g_boot_granted) pthread_cond_wait(&g_bc, &g_bm);
    int stop = g_boot_stop;
    pthread_mutex_unlock(&g_bm);
    return stop;
}
static void bh_pad(void *u, int ch, u16 *b, s8 *x, s8 *y, int *present)
{
    (void)u;
    if (ch < 0 || ch >= GCB_PAD_PORTS) { *present = 0; return; }
    *present = ch < 4 ? 1 : g_pad_present[ch];   /* four controllers; a seat pad when the host set one */
    if (ch < 4 && quickstart_pad(ch, b, x, y)) return;
    *b = g_pads[ch].button; *x = g_pads[ch].stick_x; *y = g_pads[ch].stick_y;
}
/* NEW (online): an online match is over on this machine's view (a racer's or a spectator's: GcbMatchConfig.online). The game's own post-race
 * screens follow, built for the N64's four players: their tables show four players a page, a page every 1.5 s (race_seats.h
 * RESULTS_PAGE_FRAMES), and their rows (RACE AGAIN, NEW TRACK, QUIT) are the local game's:
 *   stunt and battle: the GAME OVER screen with its standings;
 *   race and circuit: the results screen (race standings, lap times; a circuit's standings) (owner decision 2026-12-05: skipped online).
 * An online match goes straight on to ONLINE RESULTS, every player with their points or time, once the page's linger after the end is over:
 * until then the view keeps the race's last frame. View only: the frames are not recorded, the game runs on and the sim hash is the same. A
 * local game and a leaderboard run (TIME TRIAL, RACE GHOST: their post-race top-5 table shows the online board) draw them as always. */
#define GAME_STATE_AFTER_RACE 0x02800000u   /* the states after a race (gcb_match.c STATE_RACE_OVER) */
static int online_post_race_hidden(void)
{
    int mode = app_game_mode();   /* game/race/match_start.h MATCH_GAME_*: 0 race, 3 circuit, 4 stunt, 6 battle */
    return gcb_match_online() && (mode == 0 || mode == 3 || mode == 4 || mode == 6) && (app_game_state() & GAME_STATE_AFTER_RACE) != 0;
}
/* Where a frame is recorded. The scheduler starts a graphics task (bh_sp) one to three fields after the game closed its display list,
 * when the frame buffer it draws into is free: the frame recorded there showed a state about three ticks old. With
 * gcb_hle_set_record_at_submit the frame is recorded when the game closes the list (frame_task_submit, native/hw.h hw_gfx_task_submitted):
 * the same display list, read two or three ticks sooner. The scheduler's start of a task recorded that way records nothing. */
static int g_record_at_submit;
static const struct OSScTask *g_recorded_at_submit;   /* the task recorded at its submission whose start is still to come */
void gcb_hle_set_record_at_submit(int on) { g_record_at_submit = on != 0; }
/* records the frame of graphics task `sc_task` (a view pass's work: nothing the simulation holds changes); 0 when this field draws nothing */
static int record_frame(const struct OSScTask *sc_task)
{
    if (g_resimulating || g_frames_off) { g_view_frames_skipped++; return 0; }   /* a re-simulated field is never drawn (rollback, above) */
    if (online_post_race_hidden()) { g_view_frames_skipped++; g_view_post_race_hidden++; return 0; }
    g_view_frames_recorded++;
    uint32_t task = gfx_rsp_task_word(sc_task);   /* the OSTask of the frame's record as the RSP addresses it: the renderer reads the task there */
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    view_scope_enter();
    view_pass_enter();   /* the build reads the game's records as a view pass does: a record it would make goes to the view's cache */
    pthread_mutex_lock(&g_bm);
    (void)gfx_page_index_begin();   /* the state does not change while the frame's pages are read */
    hle_boot_record(task);   /* on this thread: the state is the boot thread's */
    gfx_page_index_end();
    g_boot_task = task; g_boot_gfx++;
    pthread_mutex_unlock(&g_bm);
    view_pass_leave();
    view_scope_leave();
    clock_gettime(CLOCK_MONOTONIC, &t1);
    g_view_build_us += (long long)(t1.tv_sec - t0.tv_sec) * 1000000 + (t1.tv_nsec - t0.tv_nsec) / 1000;
    return 1;
}
static void bh_gfx_submitted(const struct OSScTask *sc_task)
{
    if (!g_record_at_submit) return;
    g_recorded_at_submit = record_frame(sc_task) ? sc_task : NULL;
}
static void bh_sp(void *u, const struct OSScTask *sc_task, u32 type)
{
    (void)u;
    if (type != 1) return;
    if (sc_task == g_recorded_at_submit) { g_recorded_at_submit = NULL; return; }   /* recorded already, when the game closed it */
    (void)record_frame(sc_task);
}
static void *boot_thread(void *arg)
{
    (void)arg;
#if PLATFORM_FIBERS
    static BootConfig cfg;   /* the machine keeps reading the hooks after boot_run returned to the host */
#else
    BootConfig cfg;
#endif
    memset(&cfg, 0, sizeof cfg);
    cfg.resources = g_boot_dir;
    cfg.hooks.retrace = bh_retrace; cfg.hooks.pad = bh_pad; cfg.hooks.sp_task = bh_sp;
    hw_gfx_task_submitted = bh_gfx_submitted;
    g_boot_rc = boot_run(&cfg);
#if PLATFORM_FIBERS
    return NULL;   /* fiber mode: the machine is suspended at its first field wait, not done */
#endif
    pthread_mutex_lock(&g_bm); g_boot_alive = 0; pthread_mutex_unlock(&g_bm);
    fprintf(stderr, "[gcb boot] boot_run returned %d\n", g_boot_rc);
    return NULL;
}
/* ---- optional extra (NOT original behaviour, off by default; ) ----
 * "Show EXIT GAME": the MAIN MENU's hidden row 9 EXIT GAME (references/unlocks-and-cheats.md, references/hidden-and-cut-content.md
 * sec. 7.2 #3). The ROM gates each row with the build-constant enable table
 * 0x803B65E4 (front-end image data, `01 01 01 01 01 00 00 00 00 00`, reloaded
 * from the cartridge every time the front-end image is loaded; no instruction
 * writes it). With the option on, byte +9 is 1 in every load of that image, as
 * if the image's data had it: every load that leaves the front-end image resident
 * (boot_res_overlay == 1; the boot layer's boot_res_code_loaded_hook) writes it,
 * before anything can read the table. Everything else is the game's own code:
 * the menu shows the row (0x803ADDA8), and A on it runs the row-9 case of the
 * main-menu handler 0x80390418: 0x800C87F4, 0x800C878C (sound-thread commands),
 * then the empty 0x800EE7AC (jr ra). The native handler: after the game called
 * 0x800EE7AC from that case (boot_exit_game_hook; state 0x10, selected row 0x803B6A68 == 9) the
 * request flag is set; the app quits to the desktop (Game.updateBoot). The empty
 * function itself still runs. Boot path only (the app's default run, where GameCore
 * sets RUSH_BOOT=1 before gcb_init; not the RUSH_VENUE quick start). */
extern void (*race_load_spin_hook)(void);   /* game/race/race_load.c */
static volatile int g_exit_game_opt, g_exit_game_req;
/* ---- optional extra (NEW, NOT original behaviour, off by default; references/unlocks-and-cheats.md) ----
 * "Unlock all": every track, stunt arena, OBSTACLE, battle arena, car, circuit and car part
 * available, through the game's own ALL CARS / ALL TRACKS / ALL PARTS cheat switches and its own
 * unlock recompute 0x800F2A28 (the developer-name backdoor's mechanism, references/unlocks-and-cheats.md). Nothing
 * of it is saved on the Controller Pak. The code is shared with the headless runner
 * (tools/playable/run --unlock-all): gcb_unlock_all.h. Boot path only. */
#include "gcb_unlock_all.h"
void gcb_set_unlock_all_option(int on) { gcb_ua_on = on != 0; }
void gcb_unlock_all_counts(long *applied, long *recomputes)
{
    if (applied) *applied = gcb_ua_applied;
    if (recomputes) *recomputes = gcb_ua_recomputes;
}
static void exit_game_image_loaded(void)
{
    if (boot_res_overlay == 1) app_menu_row_enable(9);
}
static void exit_game_called(void)
{
    if (app_game_state() == 0x10u && app_menu_selected() == 9) g_exit_game_req = 1;
}
void gcb_set_exit_game_option(int on) { g_exit_game_opt = on != 0; }
int  gcb_exit_game_requested(void) { return g_exit_game_req; }
/* the ONLINE screens (NEW, opt-in; game/boot/boot_online.c, references/front-end-screens.md) */
void gcb_set_online_option(int on) { boot_online_set(on); }
/* start at the title (NEW, opt-in; game/boot/boot_frontend.c fe_startup_screen) */
void gcb_set_start_at_title_option(int on) { boot_startup_skip_set(on); }
/* the screens' host (gcb_online.h, game/boot/online_link.h) */
void gcb_online_publish(const OnlineState *state) { online_link_publish(state); }
void gcb_online_request_open(void) { online_link_request_open(); }
int  gcb_online_take_action(OnlineAction *out) { return online_link_take_action(out); }
void gcb_online_use_demo(void) { online_demo_install(); }
/* the online records' host (gcb_records.h, game/frontend/records_link.h) */
void gcb_records_publish(const RecordsState *state) { records_link_publish(state); }
int  gcb_records_take_action(RecordsAction *out) { return records_link_take_action(out); }

/* RUSH_MEM=4: a console without the Expansion Pak (the RAM size the IPL3 reports, osMemSize, is 4 MB: the game's heap ends at 0x80400000, expansion_pak is
 * 0 and the game takes its smaller-memory paths), as the headless runner's --mem 4 / script line "# mem 4" (tools/playable/run.c). Default 8 MB. */
extern u32 boot_res_mem_size;      /* game/boot/boot_res.c */

int gcb_boot_start(const char *resources)
{
    gcb_init();
    if (g_boot) return 0;
    boot_game_loop_hook = gcb_ua_on ? gcb_ua_frame : NULL;
    boot_res_code_loaded_hook = g_exit_game_opt ? exit_game_image_loaded : NULL;
    boot_exit_game_hook = g_exit_game_opt ? exit_game_called : NULL;
    {
        const char *mem = getenv("RUSH_MEM");
        if (mem && atoi(mem) == 4) boot_res_mem_size = 0x00400000u;
    }
    {   /* NEW: how a car in its grace period after a re-placement is drawn (render/ghost_car.h): blink (default), translucent, original */
        const char *g = getenv("RUSH_GHOSTING");
        ghosting_cars_style_set(g && !strcmp(g, "translucent") ? GHOSTING_TRANSLUCENT : g && !strcmp(g, "original") ? GHOSTING_ORIGINAL : GHOSTING_BLINK);
    }
    {   /* NEW: the other players' names over their cars in an online match (render/name_tags.h): RUSH_NAME_TAGS=0 off, =all over every
         * other racing car in any race (the AI's too: a local game shows them, for the hosts' checks) */
        const char *t = getenv("RUSH_NAME_TAGS");
        name_tags_set(!(t && !strcmp(t, "0")));
        name_tags_every_car_set(t && !strcmp(t, "all"));
    }
    /* the threaded boot can wait where the game spins on the in-flight gfx task count
     * (game/race/race_load.c 0x800A5BB8, frontend fe10_*): hand hardware time on,
     * as every boot host does (tools/playable/run) */
    race_load_spin_hook = boot_os_spin;
    snprintf(g_boot_dir, sizeof g_boot_dir, "%s", resources);
    g_boot = 1; g_boot_alive = 1;
#if PLATFORM_FIBERS
    machine_scope_enter();
    boot_thread(NULL);   /* boot_run returns at the first field wait (or when the machine halts or cannot boot) */
    machine_scope_leave();
    if (g_boot_rc != 0) { g_boot_alive = 0; return -1; }
    g_boot_alive = !kernel_halted();
    return 0;
#endif
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 16u << 20);
    pthread_t t;
    if (pthread_create(&t, &at, boot_thread, NULL) != 0) { g_boot = 0; g_boot_alive = 0; return -1; }
    pthread_detach(t);
    return 0;
}
int gcb_booted(void) { return g_boot; }

/* ---- controller accessories ---- */
int gcb_pak_set(int port, int kind, const char *path) { return boot_pak_insert(port, kind, path); }
int gcb_pak_kind(int port) { return boot_pak_kind(port); }
int gcb_rumble(int port) { return boot_pak_motor(port); }
static int pak_setup(const char *dir)
{
    const char *spec = getenv("RUSH_PAK");
    if (!spec || !*spec) spec = "1:mem";
    if (!strcmp(spec, "none")) { fprintf(stderr, "[pak] RUSH_PAK=none: no accessories\n"); return 0; }
    int n = 0;
    for (const char *c = spec; *c;) {
        int port = atoi(c) - 1;
        const char *k = strchr(c, ':');
        if (port < 0 || port > 3 || !k) { fprintf(stderr, "[pak] RUSH_PAK=%s: expected P:mem|rumble|none,...\n", spec); break; }
        int kind = !strncmp(k + 1, "mem", 3) ? BOOT_PAK_MEM : !strncmp(k + 1, "rumble", 6) ? BOOT_PAK_RUMBLE : BOOT_PAK_NONE;
        char path[1200];
        snprintf(path, sizeof path, "%s/controller_pak_%d.mpk", dir ? dir : ".", port + 1);
        if (kind == BOOT_PAK_MEM) {
            int rc = boot_pak_insert(port, kind, dir ? path : NULL);
            fprintf(stderr, "[pak] controller %d: Controller Pak %s%s\n", port + 1, dir ? path : "(memory)", rc ? " (file not usable: memory only)" : "");
        } else if (kind == BOOT_PAK_RUMBLE) {
            boot_pak_insert(port, kind, NULL);
            fprintf(stderr, "[pak] controller %d: Rumble Pak\n", port + 1);
        } else {
            boot_pak_insert(port, kind, NULL);
        }
        n += kind != BOOT_PAK_NONE;
        const char *nx = strchr(c, ',');
        if (!nx) break;
        c = nx + 1;
    }
    return n;
}
int gcb_pak_setup(const char *dir)
{
    machine_scope_enter();
    int n = pak_setup(dir);
    machine_scope_leave();
    return n;
}
long gcb_boot_tick(void)
{
#if PLATFORM_FIBERS
    long granted = ++g_boot_granted;
    if (g_boot_alive && kernel_host_waiting()) {   /* the machine runs to its next field wait on this thread */
        machine_scope_enter();
        if (kernel_host_resume() != 0) g_boot_alive = 0;
        machine_scope_leave();
    }
    return granted;
#endif
    pthread_mutex_lock(&g_bm);
    long f = ++g_boot_granted;
    pthread_cond_broadcast(&g_bc);
    pthread_mutex_unlock(&g_bm);
    return f;
}
int gcb_boot_wait_field(long field, int ms)
{
#if PLATFORM_FIBERS
    (void)ms;   /* gcb_boot_tick already ran the machine to the field */
    return (long)g_boot_field_now >= field;
#endif
    struct timespec dl;
    clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += ms / 1000; dl.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&g_bm);
    int rc = 0;
    while (g_boot_alive && !g_boot_stop && (long)g_boot_field_now < field && rc == 0) rc = pthread_cond_timedwait(&g_bc, &g_bm, &dl);
    int ok = (long)g_boot_field_now >= field;
    pthread_mutex_unlock(&g_bm);
    return ok;
}
/* A view without a machine of its own (the web build's drawing instance, gcb_view_state_set): what the renderer reads of the game comes
 * with each frame from the instance that simulates it. Host state; never set where a game runs. */
static struct {
    int on;
    GcbViewState state;
    float path_xz[GCB_VIEW_TRACK_PATHS][2 * GCB_VIEW_TRACK_PATH_MAX];
    int path_count[GCB_VIEW_TRACK_PATHS];
} g_remote_view;

void gcb_boot_info(GcbBootInfo *o)
{
    memset(o, 0, sizeof *o);
    o->running = g_boot && g_boot_alive;
    o->field = g_boot_field_now;
    if (g_remote_view.on) { o->field = g_remote_view.state.field; o->state = g_remote_view.state.game_state; return; }
    o->granted = g_boot_granted;
    o->frames = app_game_frames();   /* game_loop passes */
    o->state = app_game_state();
    o->gfx_tasks = g_boot_gfx; o->audio_tasks = (long)audio_task_total();
    /* stubs / stub_addr stay 0: the library has no unported callee (no call registry, no stub fallback) */
}

/* ---- quick start: the menu presses of a venue ----------------------------
 * HOST (developer quick start, RUSH_VENUE): no injected menu state. The game's own title screen, main menu, CHEATS (when the venue or car is
 * locked), PLAYERS, SELECT MODE, SELECT TRACK and car select screens (game/boot, game/frontend/fe10_*) are driven by controller presses
 * only, the way a player makes the choices:
 *   START 300 / 360 -> main menu;
 *   [a locked venue (TRACK 5/6, BATTLE 5-8, STUNT 2-4, OBSTACLE) or car (6-12) on a fresh profile: the CHEATS-menu code (code record 21)
 *    on the main menu, D-down x5, A -> CHEATS; item 14 ALL CARS / 15 ALL TRACKS: D-down to it, its code, D-right = ON; B -> main menu,
 *    D-up x5 -> PLAYERS. The code steps are the CHEATS screen's own code records (app_cheat_code)];
 *   [battle: D-right = 2 players] A -> players screen, A (battle: A on pad 2 too) -> SELECT MODE D-down x {race 0, battle 3, stunt 4,
 *   obstacle 5} A -> SELECT TRACK D-right x (venue - the mode's first venue) A -> car select D-right x the car's position in the screen's
 *   own car order (fresh profile 2 3 0 1 4 5; with ALL CARS 2 3 0 1 7 4 5 6 8 9 10 11 12) A (battle: pad 2 first).
 *   With the "Unlock all" option (gcb_set_unlock_all_option) nothing is locked: no CHEATS step, and the ALL CARS order.
 * After the last press the host pads take over: the race that the load starts is played on the boot path. */
enum { QS_RACE = 0, QS_STUNT = 1, QS_BATTLE = 2, QS_OBSTACLE = 3 };
typedef struct { int path, venue, car, players; } QuickStart;
static QuickStart g_qs;
/* the match's random seed (plans/online.md "Match start": the host's MatchRequest.seed) and laps: the game writes them at the race load
 * (race/match_start.h match_race_load), the same point for every peer and for both starts */
void gcb_set_match_seed(uint32_t seed) { match_race_load.seed = seed; match_race_load.pending = 1; }
void gcb_set_match_laps(int laps) { match_race_load.laps = laps; }   /* the match's laps (0: the game's own), written with the seed */
static int g_qs_on;
typedef struct { u32 f0, f1; u16 b; int pad; } SaPress;
#define SA_MAXP 512
static SaPress g_sa_p[SA_MAXP];
static int g_sa_np = -1;   /* -1: not built yet (the cheat codes are read once the main menu is resident) */
static u32 g_sa_last;      /* the field after the last press */
/* game button bits -> N64 controller word (via the mupen64plus BUTTONS layout, as the captures) */
static u16 sa_raw(u32 g)
{
    static const u32 tab[][2] = { {0x1, 0x10}, {0x2, 0x80}, {0x4, 0x40}, {0x80, 0x20}, {0x100, 0x2000}, {0x200, 0x1000},
                                  {0x400, 0x8}, {0x800, 0x4}, {0x1000, 0x2}, {0x2000, 0x1}, {0x4000, 0x800},
                                  {0x8000, 0x400}, {0x10000, 0x200}, {0x20000, 0x100} };
    u32 m = 0;
    for (unsigned i = 0; i < sizeof tab / sizeof tab[0]; i++) if (g & tab[i][0]) m |= tab[i][1];
    return (u16)(((m & 0xFF) << 8) | (m >> 8));
}
static void sa_add(u32 *f, u16 b, u32 hold, u32 gap, int pad)
{
    if (g_sa_np < SA_MAXP) g_sa_p[g_sa_np++] = (SaPress){ *f, *f + hold, b, pad };
    *f += gap;
}
static void sa_code(u32 *f, int k)
{
    int n;
    u32 held[20], pressed[20];
    if (!app_cheat_code(k, &n, held, pressed)) return;
    for (int i = 0; i < n && i < 20; i++) {
        u16 h = sa_raw(held[i]), p = sa_raw(pressed[i]);
        if (h) sa_add(f, h, 8, 8, 0);
        sa_add(f, (u16)(h | p), 12, 28, 0);
    }
}
static void sa_build(void)
{
    static const int cm[13] = { 2, 3, 0, 1, 4, 5, -1, -1, -1, -1, -1, -1, -1 };          /* fresh profile */
    static const int cma[13] = { 2, 3, 0, 1, 5, 6, 7, 4, 8, 9, 10, 11, 12 };             /* with ALL CARS */
    int path = g_qs.path, v = g_qs.venue;
    /* with the "Unlock all" option every venue and car is open from power-on (gcb_unlock_all.h): no CHEATS screen, the ALL CARS order */
    int locked_v = !gcb_ua_on && (v == 4 || v == 5 || (v >= 10 && v <= 13) || (v >= 15 && v <= 18));
    int locked_c = !gcb_ua_on && g_qs.car >= 6;
    int all_cars = gcb_ua_on || locked_c;
    g_sa_np = 0;
    u32 f = 300;
    sa_add(&f, 0x1000, 6, 60, 0); sa_add(&f, 0x1000, 6, 60, 0);   /* START x2 -> main menu (~362) */
    if (locked_v || locked_c) {
        sa_code(&f, 21); f += 40;                              /* the CHEATS-menu code */
        for (int i = 0; i < 5; i++) sa_add(&f, 0x0400, 6, 20, 0);
        sa_add(&f, 0x8000, 6, 80, 0);                          /* A -> CHEATS */
        int sel = 0, items[2], ni = 0;
        if (locked_c) items[ni++] = 14;
        if (locked_v) items[ni++] = 15;
        for (int j = 0; j < ni; j++) {
            while (sel < items[j]) { sa_add(&f, 0x0400, 6, 20, 0); sel++; }
            f += 20; sa_code(&f, items[j]); f += 20;
            sa_add(&f, 0x0100, 6, 30, 0);                      /* D-right = ON */
        }
        sa_add(&f, 0x4000, 6, 80, 0);                          /* B -> main menu */
        for (int i = 0; i < 5; i++) sa_add(&f, 0x0800, 6, 20, 0);   /* D-up x5 -> PLAYERS */
        f += 40;
    }
    if (f < 420) f = 420;
    /* PLAYERS row: D-right = 2 players, 20 fields before the A (after the D-ups when CHEATS ran) */
    int two = g_qs.players == 2;   /* battle always; a race when gcb_boot_quickstart_players asked for two */
    if (two) { u32 g = f - 20; sa_add(&g, 0x0100, 6, 0, 0); }
    sa_add(&f, 0x8000, 6, 60, 0);                              /* A -> players screen */
    if (two) { u32 g = f; sa_add(&g, 0x8000, 6, 0, 1); }
    sa_add(&f, 0x8000, 6, 60, 0);                              /* A -> SELECT MODE */
    int downs = path == QS_STUNT ? 4 : path == QS_BATTLE ? 3 : path == QS_OBSTACLE ? 5 : 0;
    int first = path == QS_STUNT ? 14 : path == QS_BATTLE ? 6 : path == QS_OBSTACLE ? 18 : 0;
    for (int i = 0; i < downs; i++) sa_add(&f, 0x0400, 6, 20, 0);
    sa_add(&f, 0x8000, 6, 60, 0);                              /* A -> SELECT TRACK */
    for (int i = 0; i < v - first; i++) sa_add(&f, 0x0100, 6, 30, 0);   /* D-right x venue offset */
    f += 30;
    sa_add(&f, 0x8000, 6, 100, 0);                             /* A -> car select */
    for (int k = (two ? 1 : 0); k >= 0; k--) {
        int c = g_qs.car < 0 ? 2 : g_qs.car > 12 ? 12 : g_qs.car;
        int mv = all_cars ? cma[c] : cm[c];
        if (mv < 0) mv = 0;
        for (int i = 0; i < mv; i++) sa_add(&f, 0x0100, 6, 40, k);
    }
    f += 20;
    if (two) sa_add(&f, 0x8000, 6, 20, 1);                     /* player 2 confirms first (pad 2) */
    sa_add(&f, 0x8000, 6, 60, 0);                              /* A: the race */
    g_sa_last = f;
}
/* the scripted press of port `ch` at this field: 1 when the script owns the pad (bytes set), 0 when the host pad is read */
static int quickstart_pad(int ch, u16 *b, s8 *x, s8 *y)
{
    if (!g_qs_on) return 0;
    u32 f = boot_os_field();
    /* build once the main menu's overlay (the CHEAT code records) is resident: field 400 */
    if (g_sa_np < 0 && f >= 400) sa_build();
    if (g_sa_np >= 0 && f >= g_sa_last) {
        return 0;
    }
    *b = 0; *x = 0; *y = 0;
    if (g_sa_np < 0) {   /* before field 400: only the two STARTs */
        if ((f >= 300 && f < 306) || (f >= 360 && f < 366)) *b = ch == 0 ? 0x1000 : 0;
        return 1;
    }
    for (int i = 0; i < g_sa_np; i++) if (g_sa_p[i].pad == ch && f >= g_sa_p[i].f0 && f < g_sa_p[i].f1) *b |= g_sa_p[i].b;
    return 1;
}
/* the venue (0-5 TRACK 1-6, 6-13 BATTLE 1-8, 14-17 STUNT 1-4, 18 OBSTACLE 1) and car (0-12) to start; call before gcb_boot_start.
 * Tracks go through SINGLE RACE, OBSTACLE 1 through OBSTACLE (unlocked on the CHEATS screen), stunt arenas through STUNT, battle arenas
 * through BATTLE (two players). */
void gcb_boot_quickstart(int venue, int car)
{
    g_qs.venue = venue;
    g_qs.car = car;
    g_qs.path = (venue >= 14 && venue <= 17) ? QS_STUNT : (venue >= 6 && venue <= 13) ? QS_BATTLE : venue == 18 ? QS_OBSTACLE : QS_RACE;
    g_qs.players = g_qs.path == QS_BATTLE ? 2 : 1;
    g_sa_np = -1;
    g_qs_on = 1;
}
/* The same with the number of players (1 or 2; battle is always 2): two players go through PLAYERS = 2, and pad 2 picks the same car
 * and confirms first, as the battle path. The online match start (plans/online.md "Match start") uses it for 2-seat races. */
void gcb_boot_quickstart_players(int venue, int car, int players)
{
    gcb_boot_quickstart(venue, car);
    if (g_qs.path != QS_BATTLE) g_qs.players = players == 2 ? 2 : 1;
}
int gcb_boot_quickstart_end_field(void) { return g_sa_np >= 0 ? (int)g_sa_last : -1; }

/* shipped-port audit (tools/gate/standalone_app.sh --list-ports FILE): the app dispatches nothing by ROM address (the library has no call
 * registry), so the table has its header and no rows. Returns the rows (0) or -1. */
int gcb_list_ports(const char *path)
{
    gcb_init();
    boot_install();
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "# the ROM addresses production dispatches to C code: none (the game library has no call registry; game code calls its functions directly)\n");
    fprintf(f, "addr\timage\tname\torigin\ttier\tsource\tshadows\n");
    fclose(f);
    return 0;
}

/* the initial bytes of the code image's data sections, from the resources folder: the sections
 * (manifest kinds data / ipl3) at their vram */
long gcb_resource_ram_read(const char *resources, uint32_t addr, void *out, long len)
{
    if (gc_res_open(resources) != 0 || len <= 0) return -1;
    int n = 0; const GcResEntry *e = gc_res_entries(&n);
    memset(out, 0, (size_t)len);
    long got = 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(e[i].kind, "data") && strcmp(e[i].kind, "ipl3")) continue;
        if (!e[i].vram || !strcmp(e[i].file, "-")) continue;
        u32 lo = e[i].vram, hi = e[i].vram + e[i].size;
        u32 a = addr > lo ? addr : lo, b = addr + (u32)len < hi ? addr + (u32)len : hi;
        if (a >= b) continue;
        if (gc_res_read(&e[i], a - lo, (u8 *)out + (a - addr), b - a) != (long)(b - a)) return -1;
        got += b - a;
    }
    return got == len ? len : -1;
}

/* ---- HLE renderer feed (references/display-lists-and-textures.md phase 2) -------------------------
 * The frame the renderer shows is the gfx task the boot thread's scheduler started at the RSP hook (bh_sp). The frame goes to Swift as one
 * "RDLF" blob (rdl_pack_frame).
 * The frame the renderer reads is a store of pages (game/render/rdl_mem.c): the pass that records a frame runs on the boot thread when the
 * task starts and takes the pages the frame reads (the display lists, matrices, vertices, texel sources, the object records) from the live
 * state (every member and object of the native state, the residue under them); the frozen store is what the build on the
 * worker thread reads. */
#define GCB_OBJMAP_MAX 8192   /* entries of the object identity map of a frame */
typedef struct HleSnap {
    RdlMemory *mem;                 /* frozen */
    uint32_t task;
    float clip_x;                   /* the x clip scale the frame was recorded and is built with */
    float clip_y;                   /* and the y clip scale (the high-quality look's view margin) */
    RdlObjMapEntry *objmap;         /* the track scene's object identity, made from the native state when the frame was recorded */
    uint32_t nobjmap;
    GcbFrameViews views;            /* the views the frame was drawn with (app_view_eyes) */
    int refs;
} HleSnap;
static void record_views(GcbFrameViews *v)
{
    memset(v, 0, sizeof *v);
    v->count = app_view_eyes(v->eye, 4, &v->mirrored);
}
void gcb_hle_snapshot_views(void *snap, GcbFrameViews *out)
{
    if (snap) *out = ((HleSnap *)snap)->views; else memset(out, 0, sizeof *out);
}
static void fill_live(void *user, uint32_t phys, uint8_t *dst)
{
    (void)user;
    gfx_page_read(phys, dst, RDL_MEM_PAGE);   /* the page as the renderer reads it, composed from the typed state (frame blocks and vertex buffers included) */
}

/* Record one frame into `mem` (a store that takes the pages it reads), freeze the store and keep what the build needs besides the pages.
 * Every object is read (no G_CULLDL): other passes with other clip scales read the same store later. */
static HleSnap *hle_record(RdlMemory *mem, uint32_t task)
{
    HleSnap *s = (HleSnap *)calloc(1, sizeof *s);
    if (!s) { rdl_mem_free(mem); return NULL; }
    s->mem = mem; s->task = task; s->refs = 1;
    s->clip_x = rdl_host_clip_x_scale();
    s->clip_y = rdl_host_clip_y_scale();
    s->objmap = (RdlObjMapEntry *)malloc(GCB_OBJMAP_MAX * sizeof *s->objmap);
    s->nobjmap = s->objmap ? rdl_live_track_objmap(s->objmap, GCB_OBJMAP_MAX) : 0;
    record_views(&s->views);
    uint32_t dl, ds;
    rdl_task_dl(mem, task, &dl, &ds, NULL, NULL);
    RdlParams p; memset(&p, 0, sizeof p);
    p.mem = mem; p.dl_start = dl; p.build_objects = 1; p.touch_sources = 1; p.no_culldl = 1;
    p.objmap = s->objmap; p.nobjmap = s->nobjmap;
    p.clip_x_scale = s->clip_x;   /* widescreen: wider G_CULLDL / clip */
    p.clip_y_scale = s->clip_y;
    RdlFrame fr;
    memset(&fr, 0, sizeof fr);
    int rc = rdl_run_frame(&p, &fr);
    {   /* debug: RUSH_HLE_DEBUG=1 logs each recorded gfx task */
        static int dbg = -1;
        if (dbg < 0) dbg = getenv("RUSH_HLE_DEBUG") != NULL;
        long nrec = ++g_hle_records;
        if (dbg && (nrec < 4 || nrec % 25 == 0))
            fprintf(stderr, "[hle] state %x rec %ld task %08x dl %08x ds %u rc %d cmds %u draws %u verts %u tris %u unk %u err %u '%s' fb %ux%u\n",
                    app_game_state(), nrec, task, dl, ds, rc, fr.stats.cmds, fr.ndraws, fr.nverts, fr.stats.tris_in, fr.stats.unknown_ops,
                    fr.stats.errors, fr.stats.first_error, fr.fb_w, fr.fb_h);
    }
    rdl_frame_free(&fr);
    rdl_mem_freeze(mem);
    return s;
}
static void hle_snap_release(HleSnap *s)
{
    if (!s) return;
    if (__atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    rdl_mem_free(s->mem);
    free(s->objmap);
    free(s);
}

static int gcb_hle_build_ex_unscoped(void *snap, uint32_t task, uint8_t **out, size_t *len, void **blend);

/* build at the RSP start (gcb_hle_set_build_on_record): the newest built frame, until gcb_hle_take_built takes it (view state) */
static int g_build_on_record;
/* tick: the match tick of the state the frame shows (gcb_hle_built_retag); state_tick: that state's sim tick count (app_frame_state_tick) */
static struct { uint8_t *blob; size_t len; void *blend; uint32_t task; int draws; GcbFrameViews views; long tick, state_tick; } g_built;
/* the match tick whose fields run now (gcb_hle_set_record_tick), and the tick of the frame gcb_hle_take_built took last (view state) */
static struct { long recording, taken; } g_built_ticks = { -1, -1 };
/* every car's position at the last FRAME_CARS_KEPT match ticks that recorded a frame (gcb_hle_note_frame_cars): what the frames on screen
 * show of the cars, for the net stats' jitter and correction measures (view state) */
#define FRAME_CARS_KEPT 8
static struct { long tick[FRAME_CARS_KEPT]; int ncars[FRAME_CARS_KEPT]; float pos[FRAME_CARS_KEPT][16][4]; int next; } g_frame_cars;
void gcb_hle_set_build_on_record(int on) { g_build_on_record = on != 0; }
void gcb_hle_set_record_tick(long tick) { g_built_ticks.recording = tick; }
long gcb_hle_built_tick(void) { return g_built_ticks.taken; }
/* every car where the frame recorded last shows it, read when it was recorded (hle_boot_record): the state the picture holds. Read
 * after the field instead, the cars were a tick further on whenever the simulation stepped between the record and the field's end (it
 * does now and then, the threads' order), and the net stats saw every car on screen jump a tick: a jitter of the measure, not of the
 * picture (view state) */
static struct { int valid, n; float pos[16][4]; } g_recorded_cars;
static void recorded_cars_take(void)
{
    int n = gcb_num_cars();
    if (n > 16) n = 16;
    g_recorded_cars.n = n;
    view_pass_enter();   /* a host query: read as a view pass reads (gcb_autopilot_stick_car) */
    for (int i = 0; i < n; i++) {   /* where the frame shows each car (its dead-reckoned position, or where it is drawn eased) */
        GcbCar c;
        gcb_car(i, &c);
        float shown[3];
        if (app_car_shown_pos(i, shown)) memcpy(c.pos, shown, sizeof shown);
        memcpy(g_recorded_cars.pos[i], c.pos, sizeof c.pos);
        g_recorded_cars.pos[i][3] = (float)c.kind;
    }
    view_pass_leave();
    g_recorded_cars.valid = 1;
}
void gcb_hle_note_frame_cars(long tick)
{
    int k = g_frame_cars.next;
    g_frame_cars.next = (k + 1) % FRAME_CARS_KEPT;
    if (!g_recorded_cars.valid) recorded_cars_take();   /* no frame recorded since the last note: the cars now */
    g_frame_cars.tick[k] = tick;
    g_frame_cars.ncars[k] = g_recorded_cars.n;
    memcpy(g_frame_cars.pos[k], g_recorded_cars.pos, sizeof g_recorded_cars.pos);
    g_recorded_cars.valid = 0;
}
int gcb_hle_frame_cars(long tick, float out[16][4])
{
    for (int k = 0; k < FRAME_CARS_KEPT; k++)
        if (g_frame_cars.tick[k] == tick && g_frame_cars.ncars[k] > 0) {
            memcpy(out, g_frame_cars.pos[k], (size_t)g_frame_cars.ncars[k] * sizeof out[0]);
            return g_frame_cars.ncars[k];
        }
    return 0;
}
int gcb_hle_take_built(uint8_t **out, size_t *len, void **blend, uint32_t *task)
{
    return gcb_hle_take_built_views(out, len, blend, task, NULL);
}
int gcb_hle_take_built_views(uint8_t **out, size_t *len, void **blend, uint32_t *task, GcbFrameViews *views)
{
    pthread_mutex_lock(&g_bm);
    int draws = g_built.blob ? g_built.draws : 0;
    if (g_built.blob) {
        *out = g_built.blob; *len = g_built.len; *blend = g_built.blend;
        if (task) *task = g_built.task;
        if (views) *views = g_built.views;
        g_built_ticks.taken = g_built.tick;
    }
    memset(&g_built, 0, sizeof g_built);
    pthread_mutex_unlock(&g_bm);
    return draws;
}
void gcb_hle_put_built(uint8_t *blob, size_t len, void *blend, uint32_t task, int draws, const GcbFrameViews *views, long tick)
{
    pthread_mutex_lock(&g_bm);
    if (g_built.blob) { free(g_built.blob); if (g_built.blend) rdl_blend_free((RdlBlendFrame *)g_built.blend); }
    g_built.blob = blob; g_built.len = len; g_built.blend = blend; g_built.task = task; g_built.draws = draws;
    if (views) g_built.views = *views; else memset(&g_built.views, 0, sizeof g_built.views);
    g_built.tick = tick;
    pthread_mutex_unlock(&g_bm);
}
/* the frame of `task` built now from the live state: the build pass reads its pages as it goes (no recording pass, no frozen store) */
static void hle_boot_build(uint32_t task)
{
    HleSnap *s = (HleSnap *)calloc(1, sizeof *s);
    RdlMemory *mem = s ? rdl_mem_new(fill_live, NULL) : NULL;
    if (!mem) { free(s); return; }
    s->mem = mem; s->task = task; s->refs = 1;
    s->clip_x = rdl_host_clip_x_scale();
    s->clip_y = rdl_host_clip_y_scale();
    s->objmap = (RdlObjMapEntry *)malloc(GCB_OBJMAP_MAX * sizeof *s->objmap);
    s->nobjmap = s->objmap ? rdl_live_track_objmap(s->objmap, GCB_OBJMAP_MAX) : 0;
    record_views(&s->views);
    GcbFrameViews views = s->views;
    ++g_hle_records;
    uint8_t *blob = NULL; size_t len = 0; void *blend = NULL;
    int draws = gcb_hle_build_ex_unscoped(s, task, &blob, &len, &blend);   /* releases s */
    if (!blob) return;
    if (g_built.blob) { free(g_built.blob); if (g_built.blend) rdl_blend_free((RdlBlendFrame *)g_built.blend); }
    g_built.blob = blob; g_built.len = len; g_built.blend = blend; g_built.task = task; g_built.draws = draws; g_built.views = views;
    g_built.tick = g_built_ticks.recording;
    g_built.state_tick = app_frame_state_tick();
}

/* The frame built in the fields of match tick `field_tick` shows the state of the tick before it, or, now and then, of that tick itself:
 * the game thread makes the frame (race_frame, update_game_data) before or after the sim thread's step of the same field, and the order
 * changes every ~182 ticks (measured natively: content one tick behind its field for 494 frames, level with it for 6). A label of the
 * field's tick put those frames a tick off on the draw clock, every car and the camera moving a tick too far and then a tick too little: a
 * hitch of the whole scene every ~3 s. The frame now carries the tick of its state: field_tick less how many sim ticks the state is behind
 * the step count after the fields. Returns that tick (field_tick when no frame was built in it). */
long gcb_hle_built_retag(long field_tick)
{
    pthread_mutex_lock(&g_bm);
    long tick = field_tick;
    if (g_built.blob && g_built.tick == field_tick && g_built.state_tick >= 0) {
        long behind = (long)app_sim_ticks() - g_built.state_tick;
        if (behind >= 0 && behind <= 4) tick = g_built.tick = field_tick - behind;
    }
    pthread_mutex_unlock(&g_bm);
    return tick;
}

/* A measurement of the build (tests): the newest frame's task built n times from the state as it is now, the time of each part summed
 * into ms: [0] the track's object map, [1] the display list's interpretation (rdl_run_frame), [2] the blob (rdl_pack_frame) and the
 * interpolation copy (rdl_blend_keep), [3] the interpretation once more without the textures (decode_textures off: what the textures'
 * loads, keys and decodes cost is [1] - [3]). The frames are thrown away. Returns the builds made. */
int gcb_hle_build_bench(int n, double ms[GCB_BUILD_BENCH_FIELDS])
{
    memset(ms, 0, GCB_BUILD_BENCH_FIELDS * sizeof *ms);
    uint32_t task = g_boot_task;
    if (!task) return 0;
    int made = 0;
    view_scope_enter();   /* as bh_sp builds: the view's zone, the state held still while its pages are read */
    pthread_mutex_lock(&g_bm);
    (void)gfx_page_index_begin();
    for (int i = 0; i < n; i++) {
        struct timespec t[5];
        clock_gettime(CLOCK_MONOTONIC, &t[0]);
        RdlMemory *mem = rdl_mem_new(fill_live, NULL);
        RdlObjMapEntry *objmap = (RdlObjMapEntry *)malloc(GCB_OBJMAP_MAX * sizeof *objmap);
        if (!mem || !objmap) { if (mem) rdl_mem_free(mem); free(objmap); break; }
        uint32_t nobjmap = rdl_live_track_objmap(objmap, GCB_OBJMAP_MAX);
        clock_gettime(CLOCK_MONOTONIC, &t[1]);
        uint32_t dl, ds;
        rdl_task_dl(mem, task, &dl, &ds, NULL, NULL);
        if (!g_tex_cache) g_tex_cache = rdl_tex_cache_new();
        RdlParams p; memset(&p, 0, sizeof p);
        p.mem = mem; p.dl_start = dl; p.build_objects = 1; p.decode_textures = 1; p.tex_cache = g_tex_cache; p.no_rice_crc = 1;
        p.objmap = objmap; p.nobjmap = nobjmap;
        p.clip_x_scale = rdl_host_clip_x_scale();
        p.clip_y_scale = rdl_host_clip_y_scale();
        RdlFrame fr;
        memset(&fr, 0, sizeof fr);
        int rc = rdl_run_frame(&p, &fr);
        clock_gettime(CLOCK_MONOTONIC, &t[2]);
        uint8_t *blob = NULL; size_t len = 0;
        if (rc >= 0) rdl_pack_frame(&fr, &blob, &len);
        ms[4] += fr.stats.tex_lookups; ms[5] += fr.stats.tex_state_hits; ms[6] += fr.stats.tex_memo_hits;
        ms[7] += fr.stats.tex_cache_hits; ms[8] += fr.stats.tex_decodes; ms[9] += fr.ntextures;
        ms[10] += fr.stats.tmem_loadblock + fr.stats.tmem_loadtile + fr.stats.tmem_loadtlut; ms[11] += fr.ndraws;
        RdlBlendFrame *blend = rc >= 0 ? rdl_blend_keep(&fr) : NULL;
        clock_gettime(CLOCK_MONOTONIC, &t[3]);
        if (blend) rdl_blend_free(blend);
        free(blob);
        rdl_frame_free(&fr);
        p.decode_textures = 0;
        p.tex_cache = NULL;
        memset(&fr, 0, sizeof fr);
        (void)rdl_run_frame(&p, &fr);
        clock_gettime(CLOCK_MONOTONIC, &t[4]);
        rdl_frame_free(&fr);
        rdl_mem_free(mem);
        free(objmap);
        for (int k = 0; k < 4; k++)
            ms[k] += (double)(t[k + 1].tv_sec - t[k].tv_sec) * 1e3 + (double)(t[k + 1].tv_nsec - t[k].tv_nsec) / 1e6;
        made++;
    }
    gfx_page_index_end();
    pthread_mutex_unlock(&g_bm);
    view_scope_leave();
    return made;
}

static void hle_boot_record(uint32_t task)
{
    recorded_cars_take();
    if (g_build_on_record) { hle_boot_build(task); return; }
    HleSnap *s = hle_record(rdl_mem_new(fill_live, NULL), task);
    HleSnap *old = g_boot_snap;
    g_boot_snap = s;
    hle_snap_release(old);
}

/* Fast probe (no texture decode): which task, how many draws, and a content hash of geometry + draw state (FNV-1a). Source 3: the frame the
 * boot thread's scheduler started; 0 draws and no task before the first one. */
static int gcb_hle_probe_unscoped(uint64_t *hash, uint32_t *task_out, int *source)
{
    pthread_mutex_lock(&g_bm);   /* the boot thread records new frames into g_boot_snap */
    uint32_t task = g_boot_task;
    RdlMemory *mem = g_boot_snap ? g_boot_snap->mem : NULL;
    int n = 0;
    if (task && mem) {
        uint32_t dl, ds;
        rdl_task_dl(mem, task, &dl, &ds, NULL, NULL);
        RdlParams p; memset(&p, 0, sizeof p);
        p.mem = mem; p.dl_start = dl;
        RdlFrame fr;
        memset(&fr, 0, sizeof fr);
        if (rdl_run_frame(&p, &fr) >= 0) {
            uint64_t h = 1469598103934665603ull;
#define FNV(ptr, n) do { const uint8_t *q_ = (const uint8_t *)(ptr); for (size_t k_ = 0; k_ < (size_t)(n); k_++) { h ^= q_[k_]; h *= 1099511628211ull; } } while (0)
            FNV(fr.verts, (size_t)fr.nverts * sizeof *fr.verts);
            for (uint32_t i = 0; i < fr.ndraws; i++) FNV(&fr.draws[i], offsetof(RdlDraw, tex));
#undef FNV
            n = (int)fr.ndraws;
            *hash = h;
            if (task_out) *task_out = task;
            if (source) *source = 3;
        }
        rdl_frame_free(&fr);
    }
    pthread_mutex_unlock(&g_bm);
    return n;
}
int gcb_hle_probe(uint64_t *hash, uint32_t *task_out, int *source)
{
    view_scope_enter();
    int r = gcb_hle_probe_unscoped(hash, task_out, source);
    view_scope_leave();
    return r;
}

/* The frame for an off-thread build (free with gcb_hle_build or gcb_hle_snapshot_free): the pages the frame reads, recorded at the RSP
 * start. NULL: no frame. */
void *gcb_hle_snapshot(void)
{
    pthread_mutex_lock(&g_bm);
    HleSnap *s = g_boot_snap;
    if (s) __atomic_add_fetch(&s->refs, 1, __ATOMIC_ACQ_REL);
    pthread_mutex_unlock(&g_bm);
    return s;
}
void gcb_hle_snapshot_free(void *snap) { hle_snap_release((HleSnap *)snap); }

/* Full interpretation with texture decode + references/display-lists-and-textures.md keys on the frame's pages,
 * serialised with rdl_pack_frame ("RDLF" v1, game/render/rdl_pack.c) —
 * the blob RenderHLE's RHLEFrame(packed:) reads. Slow (texture decode): call
 * off the main thread. Releases the snapshot; *out is malloc'd (free with
 * gcb_hle_free). Returns draws, or 0 on failure. */
int gcb_hle_build(void *snap, uint32_t task, uint8_t **out, size_t *len)
{
    return gcb_hle_build_ex(snap, task, out, len, NULL);
}
/* Same, and (blend != NULL) the frame's interpolation copy (rdl_blend_keep:
 * vertices + transform provenance; references/display-lists-and-textures.md) for gcb_hle_blend_*. */
static int gcb_hle_build_ex_unscoped(void *snap, uint32_t task, uint8_t **out, size_t *len, void **blend)
{
    HleSnap *s = (HleSnap *)snap;
    if (blend) *blend = NULL;
    *out = NULL; *len = 0;
    if (!s) return 0;
    /* The store holds only the pages of the frame of the task it was recorded with. The caller's task comes from an earlier probe: when the
     * boot thread recorded the next frame in between, `task` is the other gfx task, whose display list is not in this store (it reads as
     * zeros: an empty, black frame). The frame is built from the store's own task. */
    if (task != s->task) {
        static long nswap;   /* debug: RUSH_HLE_DEBUG=1 counts the builds whose probe named the other task */
        if (getenv("RUSH_HLE_DEBUG") && (++nswap < 4 || nswap % 25 == 0))
            fprintf(stderr, "[hle] build %ld: probe named task %08x, the snapshot holds task %08x's frame\n", nswap, task, s->task);
    }
    task = s->task;
    uint32_t dl, ds;
    rdl_task_dl(s->mem, task, &dl, &ds, NULL, NULL);
    RdlParams p; memset(&p, 0, sizeof p);
    if (!g_tex_cache) g_tex_cache = rdl_tex_cache_new();   /* the first build makes it (a racing second one only leaks a cache) */
    p.mem = s->mem; p.dl_start = dl; p.build_objects = 1; p.decode_textures = 1; p.tex_cache = g_tex_cache;
    p.no_rice_crc = 1;   /* the renderers never read it */
    p.objmap = s->objmap; p.nobjmap = s->nobjmap;
    p.clip_x_scale = s->clip_x;
    p.clip_y_scale = s->clip_y;
    RdlFrame fr;
    memset(&fr, 0, sizeof fr);
    int n = 0;
    if (rdl_run_frame(&p, &fr) >= 0 && rdl_pack_frame(&fr, out, len) == 0) {
        n = (int)fr.ndraws;
        if (blend) *blend = rdl_blend_keep(&fr);
    }
    rdl_frame_free(&fr);
    hle_snap_release(s);
    return n;
}
int gcb_hle_build_ex(void *snap, uint32_t task, uint8_t **out, size_t *len, void **blend)
{
    view_scope_enter();
    int r = gcb_hle_build_ex_unscoped(snap, task, out, len, blend);
    view_scope_leave();
    return r;
}
void gcb_hle_free(void *p) { free(p); }

/* ---- draw-time HLE interpolation (references/display-lists-and-textures.md/061 P6) -----------
 * The app keeps the last two built frames' blend copies; these only read
 * them (presentation: the mirror is never touched). */
static void blend_stats_out(const RdlBlendStats *s, GcbBlendStats *o)
{
    if (!o) return;
    o->xforms = s->xforms; o->by_identity = s->by_identity; o->by_slot = s->by_slot; o->unmatched = s->unmatched;
    o->snapped = s->snapped; o->screen2d = s->screen2d; o->forced = s->forced; o->verts = s->verts; o->verts_blended = s->verts_blended;
    o->by_nearest = s->by_nearest; o->verts_rect = s->verts_rect; o->verts_unmatched = s->verts_unmatched; o->verts_snapped = s->verts_snapped;
}
void gcb_hle_blend_free(void *b) { rdl_blend_free((RdlBlendFrame *)b); }
uint32_t gcb_hle_blend_nverts(void *b) { return rdl_blend_nverts((const RdlBlendFrame *)b); }
size_t gcb_hle_blend_pack(void *b, uint8_t *out, size_t cap) { return rdl_blend_pack((const RdlBlendFrame *)b, out, cap); }
void *gcb_hle_blend_unpack(const uint8_t *in, size_t len) { return rdl_blend_unpack(in, len); }
static void gcb_hle_blend_match_unscoped(void *prev, void *cur, GcbBlendStats *st)
{
    RdlBlendStats s;
    rdl_blend_match((const RdlBlendFrame *)prev, (RdlBlendFrame *)cur, NULL, &s);
    blend_stats_out(&s, st);
}
void gcb_hle_blend_match(void *prev, void *cur, GcbBlendStats *st)
{
    view_scope_enter();
    gcb_hle_blend_match_unscoped(prev, cur, st);
    view_scope_leave();
}
void gcb_hle_blend_check(void *prev, void *cur, const uint8_t *packed_cur_verts, GcbBlendCheck *o)
{
    RdlBlendCheck c;
    rdl_blend_selfcheck((const RdlBlendFrame *)prev, (const RdlBlendFrame *)cur, packed_cur_verts, &c);
    o->t1_bytes = c.t1_bytes; o->t1_diff = c.t1_diff; o->t0_pairs = c.t0_pairs; o->t0_verts = c.t0_verts;
    o->t0_diff = c.t0_diff; o->mid_verts = c.mid_verts; o->mid_nonfinite = c.mid_nonfinite;
}
static int gcb_hle_blend_verts_unscoped(void *prev, void *cur, float t, uint8_t *out, size_t cap, GcbBlendStats *st)
{
    const RdlBlendFrame *b = (const RdlBlendFrame *)cur;
    if (!b || cap < (size_t)rdl_blend_nverts(b) * 40u) return -1;
    RdlBlendStats s; memset(&s, 0, sizeof s);
    rdl_blend_verts((const RdlBlendFrame *)prev, b, t, out, &s);
    blend_stats_out(&s, st);
    return (int)rdl_blend_nverts(b);
}
int gcb_hle_blend_verts(void *prev, void *cur, float t, uint8_t *out, size_t cap, GcbBlendStats *st)
{
    view_scope_enter();
    int r = gcb_hle_blend_verts_unscoped(prev, cur, t, out, cap, st);
    view_scope_leave();
    return r;
}

/* Host view: output aspect of the MTKView drawable. 4/3
 * reproduces the ROM; wider widens the RSP x clip for the next build. */
void gcb_dev_paint(int car, int first, int second, int third) { app_car_paint_set(car, first, second, third); }

void gcb_paint_colors(uint32_t out[32]) { memcpy(out, paint_colors_rgba5551, 32 * sizeof(uint32_t)); }
void gcb_paint_colors_set(const uint32_t colors[32]) { memcpy(paint_colors_rgba5551, colors, 32 * sizeof(uint32_t)); }

void gcb_view_build_settings(GcbBuildSettings *out)
{
    const RdlHostView *v = rdl_host_view();
    const ViewDetail *d = view_detail();
    out->aspect = v->aspect; out->margin = v->margin; out->scenery_force_all = v->scenery_force_all;
    out->lod_distance_scale = d->lod_distance_scale; out->draw_distance_scale = d->draw_distance_scale;
}

void gcb_view_build_settings_set(const GcbBuildSettings *s)
{
    RdlHostView v = *rdl_host_view();
    v.aspect = s->aspect; v.margin = s->margin; v.scenery_force_all = s->scenery_force_all;
    rdl_set_host_view(&v);
    view_detail_set(s->lod_distance_scale, s->draw_distance_scale);
    boot_menu_remaster_set(s->lod_distance_scale > 1.0f);   /* the drawing instance's high-quality look (gcb_set_view_detail) */
}

int gcb_paint_index(uint16_t color)
{
    for (int k = 0; k < 32; k++)
        if ((uint16_t)paint_colors_rgba5551[k] == color) return k;
    return -1;
}

void gcb_hle_set_aspect(float aspect)
{
    RdlHostView v = *rdl_host_view();
    if (v.aspect == aspect) return;
    v.aspect = aspect < 4.0f / 3.0f ? 4.0f / 3.0f : aspect;
    /* the scenery-mask call site 0x8009EBC0 runs in the live build (hand port,
     * render_adapters.c -> rdl_scenery_cull_hook). Forcing scenery on writes
     * node flags in the mirror, so it stays opt-in: RUSH_WIDE_SCENERY=1. */
    const char *ws = getenv("RUSH_WIDE_SCENERY");
    v.scenery_force_all = ws && ws[0] == '1';
    rdl_set_host_view(&v);
}

void gcb_hle_set_view_margin(float margin)
{
    RdlHostView v = *rdl_host_view();
    if (v.margin == margin) return;
    v.margin = margin > 1.0f ? margin : 1.0f;
    rdl_set_host_view(&v);
}

void gcb_view_state_set(const GcbViewState *s)
{
    g_remote_view.on = 1;
    g_remote_view.state = *s;
}

void gcb_view_track_path_set(int path, const float *xz, int count)
{
    if (path < 0 || path >= GCB_VIEW_TRACK_PATHS) return;
    if (count < 0) count = 0;
    if (count > GCB_VIEW_TRACK_PATH_MAX) count = GCB_VIEW_TRACK_PATH_MAX;
    memcpy(g_remote_view.path_xz[path], xz, (size_t)count * 2 * sizeof(float));
    g_remote_view.path_count[path] = count;
}

void gcb_view_look(GcbViewLook *out)
{
    if (g_remote_view.on) { *out = g_remote_view.state.look; return; }
    memset(out, 0, sizeof *out);
    out->venue = app_track_index();
    int car = app_player_car();
    out->speed = app_car_speed(car);
    out->boost_pad = app_car_on_boost_pad(car);
}

void gcb_set_view_detail(int on)
{
    float scale = on ? 2.0f : 1.0f;
    view_detail_set(scale, scale);
    boot_menu_remaster_set(on);
}

void gcb_frame_blocks_original(int on)
{
    frame_blocks_force_original(on);
}

void gcb_frame_list_peaks(GcbFrameListPeaks *out, int reset)
{
    GfxFramePeaks p;

    gfx_frame_peaks(&p);
    out->frames = p.frames;
    out->wide_frames = p.wide_frames;
    out->cmds = p.cmds;
    out->matrices = p.matrices;
    out->lookats = p.lookats;
    out->vertices = p.vertices;
    out->cmds_2d = p.cmds_2d;
    out->dropped_frames = p.dropped_frames;
    if (reset) gfx_frame_peaks_reset();
}

void gcb_pool_peaks(GcbPoolPeaks *out, int reset)
{
    PoolPeaks p;
    GcbPoolPeak *to[POOL_KINDS] = { &out->scene_sim, &out->scene_view, &out->sound_sources, &out->sound_cmds };

    pool_peaks(&p);
    for (int k = 0; k < POOL_KINDS; k++) {
        to[k]->used = p.used[k];
        to[k]->capacity = p.capacity[k];
        to[k]->skipped = p.skipped[k];
    }
    if (reset) pool_peaks_reset();
}

void gcb_pool_test_limits(uint32_t scene_sim, uint32_t scene_view, uint32_t sound_sources, uint32_t sound_cmds)
{
    pool_test_limit_set(POOL_SCENE_SIM, scene_sim);
    pool_test_limit_set(POOL_SCENE_VIEW, scene_view);
    pool_test_limit_set(POOL_SOUND_SOURCES, sound_sources);
    pool_test_limit_set(POOL_SOUND_CMDS, sound_cmds);
}

/* Synchronous convenience (tests): probe, then build when the hash changed. */
int gcb_hle_frame(uint64_t *hash, uint32_t *task_out, int *source, size_t *packed_len)
{
    uint64_t h = 0; uint32_t task = 0; int src = 0;
    int n = gcb_hle_probe(&h, &task, &src);
    if (n <= 0) return 0;
    if (packed_len) *packed_len = 0;
    if (h != *hash) {
        uint8_t *blob; size_t len;
        if (gcb_hle_build(gcb_hle_snapshot(), task, &blob, &len) > 0 && packed_len) *packed_len = len;
        free(blob);
        *hash = h;
    }
    if (task_out) *task_out = task;
    if (source) *source = src;
    return n;
}

/* ---- state ------------------------------------------------------------------ */
void gcb_car(int i, GcbCar *o)
{
    AppCar c;
    app_car(i, &c);
    memset(o, 0, sizeof *o);
    memcpy(o->pos, c.pos, sizeof o->pos);
    memcpy(o->vel, c.vel, sizeof o->vel);
    memcpy(o->M, c.M, sizeof o->M);
    o->speed = c.speed;
    o->rpm = c.rpm;
    o->gear = c.gear;
    o->steer = c.steer; o->gas = c.gas; o->brake = c.brake;
    o->lap = c.lap;
    o->nextCp = c.next_cp;
    o->kind = c.kind;
    o->place = c.place;
    o->finished = c.finished;
    o->finishTime = c.finish_time;
    o->raceDist = c.race_dist;
}

void gcb_place_car(int i, const float pos[3], const float M[9]) { app_place_car(i, pos, M); }
int gcb_road_header(uint16_t counts[6]) { return app_road_header(counts); }
int gcb_road_swap(const uint8_t *road, size_t len) { return app_road_swap(road, len); }
void gcb_road_clear_caches(void) { app_road_clear_caches(); }
void gcb_car_wreck(int i, GcbWreck *o)
{
    AppWreck w;
    app_wreck(i, &w);
    o->crash = w.crash; o->wreck = w.wreck; o->respawnEvent = w.respawn_event; o->respawn = w.respawn; o->selected = w.selected; o->clock = w.clock;
}

float gcb_race_time(void) { return app_race_time(); }
int   gcb_laps_to_win(void) { return app_laps_to_win(); }
float gcb_race_length(void) { return app_race_length(); }
void  gcb_set_laps_to_win(int n) { app_set_laps_to_win(n); }
int   gcb_num_checkpoints(void) { return app_num_checkpoints(); }
void  gcb_checkpoint(int i, float p[3]) { app_checkpoint(i, p); }

int gcb_car_body(int slot) { return app_car_body(slot); }
int gcb_track_id(void) { return app_track_id(); }
int gcb_track_path(int path, float *xz, int max)
{
    if (!g_remote_view.on) return app_track_path(path, xz, max);
    if (path < 0 || path >= GCB_VIEW_TRACK_PATHS) return 0;
    int n = g_remote_view.path_count[path] < max ? g_remote_view.path_count[path] : max;
    memcpy(xz, g_remote_view.path_xz[path], (size_t)n * 2 * sizeof(float));
    return n;
}
uint32_t gcb_game_state(void) { return g_remote_view.on ? g_remote_view.state.game_state : app_game_state(); }
uint32_t gcb_race_panel(void) { return app_race_panel(); }

/* the x / z of road point i (ft) as the autopilot reads them */
static int road_xz(int i, float *x, float *z)
{
    int px, pz;
    if (!app_road_point(i, &px, &pz)) return 0;
    *x = (float)px; *z = (float)pz;
    return 1;
}
int8_t gcb_autopilot_stick(int ahead) { return gcb_autopilot_stick_car(gcb_player_car(), ahead); }

static int8_t autopilot_stick_car(int car, int ahead);
/* A host query between fields reads the game's state as a view pass does (native/view_pass.h): online, a heap object with no record is read
 * through the view's cache instead of getting a record, so what each peer asks (its own seat's pilot) never changes the simulation. */
int8_t gcb_autopilot_stick_car(int car, int ahead)
{
    view_pass_enter();
    int8_t stick = autopilot_stick_car(car, ahead);
    view_pass_leave();
    return stick;
}

static int8_t autopilot_stick_car(int car, int ahead)
{
    int n = app_road_points();
    if (n < 2 || car < 0) return 0;
    GcbCar c; gcb_car(car, &c);
    int best = 0; float bd = 1e30f;
    for (int i = 0; i < n; i++) {
        float x, z;
        if (!road_xz(i, &x, &z)) return 0;
        float dx = x - c.pos[0], dz = z - c.pos[2];
        float d = dx * dx + dz * dz; if (d < bd) { bd = d; best = i; }
    }
    /* lap direction: pick the neighbour that points along the car's nose */
    float fx = c.M[6], fz = c.M[8];
    int nx = (best + 1) % n, pv = (best + n - 1) % n;
    float nxx, nxz, pvx, pvz;
    if (!road_xz(nx, &nxx, &nxz) || !road_xz(pv, &pvx, &pvz)) return 0;
    float ax = nxx - pvx, az = nxz - pvz;
    int dir = (ax * fx + az * fz) >= 0 ? 1 : -1;
    int t = (((best + dir * ahead) % n) + n) % n;
    float tpx, tpz;
    if (!road_xz(t, &tpx, &tpz)) return 0;
    float tx = tpx - c.pos[0], tz = tpz - c.pos[2];
    /* signed angle from nose to target in the x/z plane; body x (row0) sign
     * decides which stick direction turns toward it */
    float cross = fx * tz - fz * tx, dot = fx * tx + fz * tz;
    float ang = atan2f(cross, dot);
    float lx = c.M[0], lz = c.M[2];
    float side = lx * tx + lz * tz;        /* >0: target on the body-x side */
    (void)ang;
    float a = fabsf(atan2f(fabsf(cross), dot));
    float k = a * 2.5f; if (k > 1) k = 1;
    float s = (side > 0 ? 1.0f : -1.0f) * k * 80.0f;   /* sign checked on a full Track 1 lap */
    return (int8_t)s;
}

/* ---- rollback: the view regions ----------------------------------------------------------------------
 * The statics of the bridge's view side and of the audio output (gc_audio_view_regions): snapshots leave them out and restores keep them
 * (the view section above). */
typedef struct { GcbRegion *out; int max, n; } RegionList;
void gcb_match_host_region(const void **p, size_t *n);   /* gcb_match.c */
static void region_add(void *user, const void *p, size_t n)
{
    RegionList *l = (RegionList *)user;
    if (l->n < l->max) { l->out[l->n].p = p; l->out[l->n].n = n; }
    l->n++;
}
int gcb_view_state_regions(GcbRegion *out, int max)
{
    RegionList l = { out, max, 0 };
    view_state_regions(region_add, &l);
    return l.n;
}

int gcb_view_sound_handle_regions(GcbRegion *out, int max)
{
    RegionList l = { out, max, 0 };
    view_sound_handle_regions(region_add, &l);
    return l.n;
}

int gcb_view_voice_handle_regions(GcbRegion *out, int max)
{
    RegionList l = { out, max, 0 };
    view_voice_handle_regions(region_add, &l);
    return l.n;
}

int gcb_view_regions(GcbRegion *out, int max)
{
    RegionList l = { out, max, 0 };
    region_add(&l, &g_boot_snap, sizeof g_boot_snap);
    region_add(&l, &g_built, sizeof g_built);
    region_add(&l, &g_built_ticks, sizeof g_built_ticks);
    region_add(&l, &g_frame_cars, sizeof g_frame_cars);
    region_add(&l, &g_recorded_cars, sizeof g_recorded_cars);
    region_add(&l, &g_tex_cache, sizeof g_tex_cache);
    region_add(&l, &g_build_on_record, sizeof g_build_on_record);
    region_add(&l, &g_boot_task, sizeof g_boot_task);
    region_add(&l, &g_boot_gfx, sizeof g_boot_gfx);
    region_add(&l, &g_hle_records, sizeof g_hle_records);
    region_add(&l, &g_view_frames_recorded, sizeof g_view_frames_recorded);
    region_add(&l, &g_view_frames_skipped, sizeof g_view_frames_skipped);
    region_add(&l, &g_view_audio_mixed, sizeof g_view_audio_mixed);
    region_add(&l, &g_view_audio_skipped, sizeof g_view_audio_skipped);
    region_add(&l, &g_view_post_race_hidden, sizeof g_view_post_race_hidden);
    region_add(&l, &g_view_build_us, sizeof g_view_build_us);
    region_add(&l, &g_resimulating, sizeof g_resimulating);
    region_add(&l, &g_record_at_submit, sizeof g_record_at_submit);
    region_add(&l, &g_recorded_at_submit, sizeof g_recorded_at_submit);
    region_add(&l, &g_frames_off, sizeof g_frames_off);
    region_add(&l, car_update_save, sizeof car_update_save);
    {   /* the view detail (gcb_set_view_detail): this machine's high-quality choice */
        const void *p; size_t n;
        view_detail_region(&p, &n);
        region_add(&l, p, n);
        frame_bounds_region(&p, &n);   /* the frame areas' bounds and peaks (native/gfx3d.h): the view side's */
        region_add(&l, p, n);
        frame_blocks_force_original_region(&p, &n);
        region_add(&l, p, n);
        pool_peaks_region(&p, &n);   /* the scene node and sound pools' peaks and run-out log (native/pool_peaks.h) */
        region_add(&l, p, n);
        rdl_host_view_region(&p, &n);   /* the host view (gcb_hle_set_aspect, gcb_hle_set_view_margin): this machine's window and look */
        region_add(&l, p, n);
    }
    gc_audio_view_regions(region_add, &l);
    audio_task_view_regions(region_add, &l);
    heap_view_cache_regions(region_add, &l);   /* the view passes' record cache (native/view_pass.h) */
    {   /* the bytes a view pass keeps to put back (native/view_pass.h view_pass_keep): empty between passes */
        const void *p; size_t n;
        view_pass_kept_region(&p, &n);
        region_add(&l, p, n);
        heap_record_index_region(&p, &n);   /* the heap's record index: a cache, rebuilt when a lookup first needs it */
        region_add(&l, p, n);
        coll_poly_scratch_region(&p, &n);   /* the polygon test's zeroed vertex array: a cache */
        region_add(&l, p, n);
        nl_map_host_index_region(&p, &n);   /* the loaders' address maps' host index (nl_map_find_host): a cache */
        region_add(&l, p, n);
    }
    {   /* the view seat: this machine's choice of the player it watches (race_seats.h race_view_seat_set) */
        const void *p; size_t n;
        race_view_seat_region(&p, &n);
        region_add(&l, p, n);
        car_view_smooth_region(&p, &n);   /* the other cars' drawn offsets (race/car_view_smooth.h) */
        region_add(&l, p, n);
    }
    /* the ONLINE screens, their mailbox, the demo lobby and the bridge's hand-over: this machine's player, room, seat and timing */
    boot_online_view_regions(region_add, &l);
    online_link_view_regions(region_add, &l);
    online_demo_view_regions(region_add, &l);
    if (gcb_online_handoff_regions) gcb_online_handoff_regions(region_add, &l);
    /* the online records' mailbox and the records screens' online view (NEW) */
    records_link_view_regions(region_add, &l);
    records_online_view_regions(region_add, &l);
    {   /* the online match's host record (gcb_match.c) */
        const void *p; size_t n;
        gcb_match_host_region(&p, &n);
        region_add(&l, p, n);
    }
    return l.n;
}
