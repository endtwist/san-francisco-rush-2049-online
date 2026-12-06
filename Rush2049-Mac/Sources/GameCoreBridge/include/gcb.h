/* GameCoreBridge -- the app's only door into the game. The game boots from its own code (gcb_boot_start) and runs on its native state;
 * this header exposes plain host types to Swift. Not game code. */
#ifndef GCB_H
#define GCB_H
#include <stdint.h>
#include <stddef.h>
#include "gcb_online.h"
#include "gcb_records.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float pos[3];        /* car+0x22C world position (ft; ROM x,y,z) */
    float vel[3];        /* car+0x220 world velocity (ft/s) */
    float M[9];          /* car+0x2EC body->world rotation, row-major as stored */
    float speed;         /* |vel| ft/s */
    int   rpm;           /* car+0x7D0 (s16) */
    int   gear;          /* car+0x730 (s8) */
    float steer, gas, brake;  /* car+0x720 / +0x72C / +0x728 (input chain outputs) */
    int   lap;           /* car+0x7E8 */
    int   nextCp;        /* car+0x7E4 */
    int   place;         /* record+0xEE (0 = first) */
    int   finished;      /* record+0xEF */
    float finishTime;    /* record+0xF0 */
    float raceDist;      /* record+0x100 */
    int   kind;          /* car+0x7CC: 2 human, 1 AI */
} GcbCar;

/* Start-up: the runtime and the dispatch tables (the hand adapters and the production ports). */
int  gcb_init(void);
/* Controller port p (0..3): raw OSContPad button word (N64 bits: A 0x8000,
 * B 0x4000, Z 0x2000, START 0x1000, DU..DR 0x0800..0x0100, L 0x20, R 0x10,
 * CU..CR 0x08..0x01) and stick bytes (-80..80 typical). Read by the game at its next pad read. */
/* the pad of port 0..15 for the next fields: 0..3 the console's controllers, 4..15 the online version's seat pads (a remote player's pad per
 * field; a seat port is connected from its first gcb_set_pad until gcb_clear_pad) */
void gcb_set_pad(int port, uint16_t buttons, int8_t sx, int8_t sy);
void gcb_clear_pad(int port);
/* The host's match (the online version's 16 seats, race/race_seats.h), set before the race loads: cars in the race, the humans of them (local
 * and remote), the humans with a view on this machine (the first ones), the last N humans driven by the game's AI (a dropped player).
 * 0 everywhere: the original's rules. */
void gcb_set_seat_match(int cars, int humans, int local_views, int autopilot);
/* A remote seat's own choices (race_seats.h SeatSetup), from the host's seat table: car body 0..12, gearbox (bit 0 manual), the parts it
 * picked for that car (parts[0..5]: tune, engine, tires, frame, paint, wing: the per-car values of car_trans .. car_param_idx), the wheel scales
 * and the name (up to 12 characters). gcb_clear_seat_setup: the seat takes the local setup rows again. */
void gcb_set_seat_setup(int seat, int model, int transmission, const int8_t parts[6], float wheel_front, float wheel_rear, const char *name);
void gcb_clear_seat_setup(int seat);

/* HOST dev switch "AI off": car updates of cars that are not human are skipped while it is off (default on). */
void gcb_set_ai_enabled(int on);
long gcb_ai_skipped(void);     /* AI car updates skipped by the dev switch */

int   gcb_num_cars(void);
int   gcb_player_car(void);
void  gcb_car(int i, GcbCar *out);
/* the wreck chain of car i and its race record (crash byte, wreck state, respawn event / counter, selector, clock): the crash-test tools */
typedef struct { int crash, wreck, respawnEvent, respawn, selected; float clock; } GcbWreck;
void  gcb_car_wreck(int i, GcbWreck *out);
/* teleport/orient a car (pos ft, M row-major), zero velocities */
void  gcb_place_car(int i, const float pos[3], const float M[9]);

/* the venue's road resource (dev tools, tools/xtrack): header counts (segments, grid, polygons, vertices, movers, vertex indices),
 * a replacement block (copied; the tables are re-pointed as the game's own road loader does; 0 = swapped, -1 = block shorter than its header
 * names) and the cars' ground caches cleared */
int   gcb_road_header(uint16_t counts[6]);
int   gcb_road_swap(const uint8_t *road, size_t len);
void  gcb_road_clear_caches(void);

/* race globals */
float gcb_race_time(void);      /* record[player]+4 or race clock */
int   gcb_laps_to_win(void);
float gcb_race_length(void);   /* the race's length along the road: a car's race distance (GcbCar.raceDist) at its finish */
void  gcb_set_laps_to_win(int n);
int   gcb_num_checkpoints(void);
void  gcb_checkpoint(int i, float pos[3]);

/* HUD (game/hud bodies) */

/* HOST fault guard (gcb.c): faults caught in ported code, last message */
long  gcb_fault_count(void);
const char *gcb_last_fault(void);
/* car body index (0..12) of race slot i: Config.body 0x80153E88 + i*8 + 1 */
int  gcb_car_body(int slot);
int  gcb_track_id(void);                    /* 0x80151CE8 checkpoint header +0 */
/* The track's paths as x / z pairs (app_track_path): 0 the minimap's route, 1..4 the AI's route lists; the number of points written. */
int  gcb_track_path(int path, float *xz, int max);
uint32_t gcb_game_state(void);              /* 0x801174B4 */
/* the in-race panel kind 0x801170FC (pause_panel_setup stores it; references/input-and-controls.md): 0 = driving, 1 = the pause menu,
 * other values = its sub-screens / panels. While it is nonzero in a race state the game's own game_loop
 * skips the race sim (and explosion_flipbook_update returns), so the race is paused. */
uint32_t gcb_race_panel(void);

/* TEST DRIVER (host, not ROM code): stick x that steers the player toward
 * the ROM road graph (0x801407F0) `ahead` nodes past its nearest node.
 * Used only for unattended runs (RUSH_AUTOPILOT) — it produces pad input,
 * the car is still driven by the ROM physics. */
int8_t gcb_autopilot_stick(int ahead);
int8_t gcb_autopilot_stick_car(int car, int ahead);   /* the same for car `car` (the online match's drone pilot) */

/* ---- audio: game/audio high-level mixer bridge. The audio tasks the booted game starts on the RSP go to the mixer (gcb_boot_*). */
/* The single resources folder: serve cartridge (PI) reads from
 * <dir>/data (boot.bin + raw resources, MANIFEST.txt). Returns files mapped
 * or -1 (no data/MANIFEST.txt). */
int      gcb_resources_init(const char *dir);
void     gcb_audio_init(double rate, int interp);   /* interp: 0 cubic, 1 sinc (GC_MIX_INTERP_*) */
int      gcb_audio_render(float *interleaved_lr, int frames);  /* real-time thread */
void     gcb_audio_set_gain(float g);
void     gcb_audio_set_interp(int interp);   /* the resampler from the next task on (GC_MIX_INTERP_*), the mixer's state kept */
int      gcb_audio_buffered(void);
unsigned gcb_audio_underruns(void);
unsigned gcb_audio_dropped(void);                   /* frames lost to a full ring */
long     gcb_audio_tasks(void);                     /* audio OSTasks submitted */

/* ---- HLE renderer feed (references/display-lists-and-textures.md phase 2) ----
 * The gfx task the booted game's scheduler starts on the RSP -> game/render rdl_run_frame -> "RDLF" packed blob (rdl_pack_frame) ->
 * RenderHLE RHLEFrame(packed:). Fast probe on the main thread (no texture decode; hash of geometry + draw state; returns draws, 0 = no gfx
 * task yet; source 3 = the frame the scheduler started), then the slow build (texture decode + keys) on the pages the snapshot recorded,
 * off the main thread. */
int   gcb_hle_probe(uint64_t *hash, uint32_t *task, int *source);
void *gcb_hle_snapshot(void);              /* the pages the frame reads, recorded at the RSP start (NULL: no frame); released by a build or gcb_hle_snapshot_free */
/* Build at the RSP start (a host on one thread, the web build): each gfx task is built where it starts (texture decode included), in one
 * pass over the live state, instead of being recorded there and probed and built later. The probe and the snapshot then have no frame;
 * gcb_hle_take_built hands over the newest built frame: its draws (0: no frame newer than the last one taken), the packed blob (free
 * with gcb_hle_free) and its interpolation copy (gcb_hle_blend_free). */
void gcb_hle_set_build_on_record(int on);
/* record (and build) each frame when the game closes its display list, not when the scheduler starts its task 1-3 fields later (gcb.c) */
void gcb_hle_set_record_at_submit(int on);
/* tests: the newest frame built n times now, summed over the builds into out: each part's ms (object map, interpretation, blob and
 * interpolation copy, interpretation without textures), then the interpretation's texture lookups, those found by state, in the memo,
 * in the texture cache, decoded, the frame's textures, its TMEM loads and its draws; the builds made */
#define GCB_BUILD_BENCH_FIELDS 12
int gcb_hle_build_bench(int n, double out[GCB_BUILD_BENCH_FIELDS]);
/* An online match's draw-time interpolation clock: the match tick whose fields run now (gcb_match_advance sets it; -1 outside a match), and
 * the tick that was running when the frame gcb_hle_take_built took last was built (-1: none, or built outside a match). */
void gcb_hle_set_record_tick(long tick);
long gcb_hle_built_tick(void);
/* the cars' positions as the frame of a match tick shows them (gcb_match_advance notes them: each car's dead-reckoned position, at the tick of
 * the state the frame shows, gcb_hle_built_retag): x, y, z (ft) and kind (2 human, 1 AI) per car;
 * the number of cars, 0 when that tick is not among the last few noted */
void gcb_hle_note_frame_cars(long tick);
/* after match tick field_tick's fields: the frame built in them carries the tick of the state it shows (the tick before, or that one);
 * returns it (field_tick when none was built) */
long gcb_hle_built_retag(long field_tick);
int  gcb_hle_frame_cars(long tick, float out[16][4]);
int   gcb_hle_take_built(uint8_t **out, size_t *len, void **blend, uint32_t *task);
void  gcb_hle_snapshot_free(void *snap);
/* The views a frame was drawn with, recorded with it at the RSP start: each view's eye in game units (a frame's world positions are
 * (position - eye) * 16, x negated unless `mirrored`), views in the order the frame draws them. */
typedef struct { int count; int mirrored; float eye[4][3]; } GcbFrameViews;
void  gcb_hle_snapshot_views(void *snap, GcbFrameViews *out);   /* a snapshot's (before the build releases it); zeros for NULL */
int   gcb_hle_take_built_views(uint8_t **out, size_t *len, void **blend, uint32_t *task, GcbFrameViews *views);   /* gcb_hle_take_built and its views */
int   gcb_hle_build(void *snap, uint32_t task, uint8_t **packed, size_t *len);
void  gcb_hle_free(void *p);
void  gcb_hle_set_aspect(float aspect);
/* View detail (NEW; the hosts' high-quality setting): 1 = longer view-side level-of-detail switch distances (x2) and draw
 * distances (x2, model cull and fog cull), 0 = the ROM's. Read only by the view pass's scene walk; the block it writes is a view
 * region (left out of the sim hash and snapshots), so peers may differ. */
void gcb_set_view_detail(int on);
/* The high-quality look (NEW; view only, nothing here reaches the sim). gcb_hle_set_view_margin widens the interpreter's x and y clip
 * for the next build by `margin` (>= 1; the FOV kick and camera shake show past the game's frustum: nothing the game culled for its own
 * view may pop in at the edges). gcb_view_look reads what the look follows of the watched player's car: the venue (track_index: 0-5
 * TRACK 1-6, 6-13 BATTLE 1-8, 14-17 STUNT 1-4, 18 OBSTACLE 1), its speed (Car.magvel, world units per second) and whether a wheel is on a
 * boost pad (Car.roadboost). */
typedef struct { int32_t venue; float speed; int32_t boost_pad; } GcbViewLook;
void gcb_hle_set_view_margin(float margin);
void gcb_view_look(GcbViewLook *out);
/* NEW (web): a frame built in one instance of the module and drawn in another (the simulation in a worker, the drawing on the page).
 * The simulating instance takes each built frame (gcb_hle_take_built_views), its blend copy as bytes (gcb_hle_blend_pack: the bytes
 * needed, written when cap is enough) and what the renderer reads of the game with it (GcbViewState: the game state, the field, the
 * look); the drawing instance makes the blend copy again (gcb_hle_blend_unpack), sets the view state (gcb_view_state_set: from then
 * on gcb_game_state, gcb_view_look, gcb_track_path and gcb_boot_info's field and state answer from it, this instance runs no game)
 * and hands the frame to its renderer as if built there (gcb_hle_put_built: blob and blend copy become the bridge's). The build
 * settings the drawing instance's renderer chose (its window's aspect, the look's margin, the view detail) go the other way
 * (gcb_view_build_settings, gcb_view_build_settings_set); the paint table, which the renderer reads for the car models, once. */
typedef struct { uint32_t game_state; int32_t field; GcbViewLook look; } GcbViewState;
typedef struct { float aspect, margin; int32_t scenery_force_all; float lod_distance_scale, draw_distance_scale; } GcbBuildSettings;
#define GCB_VIEW_TRACK_PATHS 5
#define GCB_VIEW_TRACK_PATH_MAX 4096
size_t gcb_hle_blend_pack(void *blend, uint8_t *out, size_t cap);
void  *gcb_hle_blend_unpack(const uint8_t *in, size_t len);
void   gcb_hle_put_built(uint8_t *blob, size_t len, void *blend, uint32_t task, int draws, const GcbFrameViews *views, long tick);
void   gcb_view_state_set(const GcbViewState *state);
void   gcb_view_track_path_set(int path, const float *xz, int count);
void   gcb_view_build_settings(GcbBuildSettings *out);
void   gcb_view_build_settings_set(const GcbBuildSettings *settings);
void   gcb_paint_colors(uint32_t out[32]);
void   gcb_paint_colors_set(const uint32_t colors[32]);
/* NEW (online): the most a frame used of its display-list areas (native/gfx3d.h GfxFramePeaks: 3D commands, the scene walk's matrices, the poly
 * list's vertices, 2D commands) over the frames submitted since the last reset; reset != 0 starts over after the read. A frame that ran out of an
 * area counts in dropped_frames. Tools (tools/rollback/dl_peak.c) size the frame blocks from it. */
typedef struct { uint32_t frames, wide_frames, cmds, matrices, lookats, vertices, cmds_2d, dropped_frames; } GcbFrameListPeaks;
void gcb_frame_list_peaks(GcbFrameListPeaks *out, int reset);
/* NEW (online): the most the game used of its scene node pool (the simulation's part; an online match's view part) and its sound pools (the
 * sound sources, the sound command blocks) since the last reset, each pool's size, and the requests a full pool gave nothing (native/pool_peaks.h:
 * a skipped node, a sound not played, a command not posted); reset != 0 starts over after the read. Tools (tools/rollback/dl_peak.c) size the
 * pools from it. */
typedef struct { uint32_t used, capacity, skipped; } GcbPoolPeak;
typedef struct { GcbPoolPeak scene_sim, scene_view, sound_sources, sound_cmds; } GcbPoolPeaks;
void gcb_pool_peaks(GcbPoolPeaks *out, int reset);
/* tools: each pool counts as full at the given number in use (0: its size), to run what a full pool does (dl_peak --pool-limits) */
void gcb_pool_test_limits(uint32_t scene_sim, uint32_t scene_view, uint32_t sound_sources, uint32_t sound_cmds);
/* tools: every frame in the original's frame blocks (1), whatever the match, to check that frames outgrowing them drop what does not fit */
void gcb_frame_blocks_original(int on);
/* the N64 paint colour index (0..31) whose RGBA5551 colour (paint_colors_rgba5551, car_model_tables_init) is `color`, -1 none:
 * a car body call's paint colour (TLUT entry 32) selects models/<OBJ>_LOD<n>@paint<k>.glb */
int   gcb_paint_index(uint16_t color);
/* dev (RUSH_DEV_PAINT_CYCLE / _TRIM): rebuild car `car`'s paint palette with paint colours first, second, third (-1 keeps the car's own).
 * Game state: review runs only, never in play */
void  gcb_dev_paint(int car, int first, int second, int third);
void gcb_dev_camera_view(int view);   /* review runs only (RUSH_DEV_CAMERA): the player's camera view; game state */
/* development (review frames, RUSH_DEV_FOG): the SELECT TRACK screen's fog option (options.fog_level 0..3), read at the race start */
void  gcb_dev_fog_option(int level);   /* references/display-lists-and-textures.md host view (4/3 = ROM) */
/* probe + build when *hash changed; *packed_len = blob size built (0 = none) */
int   gcb_hle_frame(uint64_t *hash, uint32_t *task, int *source, size_t *packed_len);

/* ---- draw-time HLE interpolation (references/display-lists-and-textures.md/061 P6) ----
 * gcb_hle_build_ex also returns the frame's blend copy (vertices + per-vertex
 * transform provenance). Keep the last two (prev = older, cur = newer):
 * gcb_hle_blend_match(prev, cur) once when cur arrives, then per display
 * refresh gcb_hle_blend_verts(prev, cur, t) writes cur's vertices (RDLF
 * 40-byte records) re-transformed with the blend of the two frames' matrices
 * at t (0 = prev's transforms, 1 = cur exactly). Presentation only. */
typedef struct {
    uint32_t xforms, by_identity, by_slot, unmatched, snapped, screen2d, forced;
    uint32_t verts, verts_blended;
    uint32_t by_nearest, verts_rect, verts_unmatched, verts_snapped;
} GcbBlendStats;
int      gcb_hle_build_ex(void *snap, uint32_t task, uint8_t **packed, size_t *len, void **blend);
void     gcb_hle_blend_free(void *blend);
uint32_t gcb_hle_blend_nverts(void *blend);
void     gcb_hle_blend_match(void *prev, void *cur, GcbBlendStats *st);
int      gcb_hle_blend_verts(void *prev, void *cur, float t, uint8_t *out, size_t cap, GcbBlendStats *st);
/* endpoint proof (game/render rdl_blend_selfcheck): t = 1 vs the packed
 * frame's vertex section (bytes differing), t = 0 vs prev on identical
 * geometry (vertices not bit-identical), t = 0.5 non-finite values */
typedef struct {
    uint32_t t1_bytes, t1_diff, t0_pairs, t0_verts, t0_diff, mid_verts, mid_nonfinite;
} GcbBlendCheck;
void     gcb_hle_blend_check(void *prev, void *cur, const uint8_t *packed_cur_verts, GcbBlendCheck *out);

/* ---- threaded boot path (references/boot-and-threads.md): the app's run ----
 * The game boots from its own decompiled spine (game/boot boot_run) on a host thread; gcb_boot_tick grants one VI field (call at 60 Hz);
 * pads from gcb_set_pad; audio tasks -> mixer; each gfx task -> the HLE feed (source 3). */
typedef struct {
    int      running;
    uint32_t field;               /* VI field the boot thread is at */
    long     granted;             /* fields granted by the host */
    uint32_t frames;              /* game_loop passes */
    uint32_t state;               /* game state 0x801174B4 */
    long     gfx_tasks, audio_tasks;
    int      stubs;               /* distinct loud stubs reached (process) */
    uint32_t stub_addr[8];
} GcbBootInfo;
/* Developer quick start (call before gcb_boot_start): the game's own menus are driven by controller presses only (title, [CHEATS], PLAYERS,
 * SELECT MODE, SELECT TRACK, car select) up to the race load of this venue (0-5 TRACK 1-6, 6-13 BATTLE 1-8, 14-17 STUNT 1-4, 18 OBSTACLE 1)
 * and car (0-12); after the last press the host pads are read. */
void gcb_boot_quickstart(int venue, int car);
/* the same with 1 or 2 players (battle is always 2; two players: PLAYERS = 2, pad 2 picks the same car and confirms first) */
void gcb_boot_quickstart_players(int venue, int car, int players);
int  gcb_boot_quickstart_end_field(void);   /* the field after the quick start's last press (-1 before the presses are built, field 400) */
/* the match's random seed and laps: the game writes them at the race load (game/race/match_start.h match_race_load), on every peer alike */
void gcb_set_match_seed(uint32_t seed);
void gcb_set_match_laps(int laps);   /* the match's laps (0: the game's own setting) */
int  gcb_boot_start(const char *resources_dir);
int  gcb_booted(void);
long gcb_boot_tick(void);
/* wait (at most ms) until the game has reached VI field `field` (its retrace of that field); 1 when it has. The fixed step (RUSH_SHOT,
 * RUSH_FIXEDSTEP, RUSH_AUTOPILOT) grants a field only once the game has run the previous one, so frame N is field N */
int gcb_boot_wait_field(long field, int ms);
void gcb_boot_info(GcbBootInfo *out);

/* ---- rollback (plans/online.md "Rollback in the game"; the view section of gcb.c) ----
 * While re-simulating, no frame is recorded for the renderer and no audio task is mixed (the game's own display-list build and audio
 * command lists still run). The view scope hooks run around every allocation of the view side (the program heap's view zone in the
 * rollback builds). gcb_view_regions lists the statics of the view side, which snapshots leave out; returns the count (may exceed max). */
typedef struct { const void *p; size_t n; } GcbRegion;
/* build_us: the host time spent recording (and, with gcb_hle_set_build_on_record, building) the recorded frames, in microseconds */
/* tex_*: the decoded-texture cache of the builds (rdl_tmem.c): the tiles found there, the tiles decoded, the times a full cache started over */
/* post_race_hidden: of frames_skipped, the online match's post-race fields whose frame was not recorded (gcb.c online_post_race_hidden) */
typedef struct { long frames_recorded, frames_skipped, audio_mixed, audio_skipped; long long build_us; long long tex_hits, tex_misses, tex_resets; long post_race_hidden; } GcbViewCounts;
void gcb_set_resimulating(int on);
void gcb_set_frame_recording(int on);   /* 0: fields run now record no frame for the renderer (the audio is still mixed); default 1 */
int  gcb_resimulating(void);
void gcb_set_view_scope(void (*enter)(void), void (*leave)(void));
/* The machine scope hooks run around every call that runs the game (gcb_boot_start, gcb_boot_tick, gcb_resources_init,
 * gcb_pak_setup): a host that draws in the view zone throughout (the web host) puts the machine's allocations in the sim zone there. */
void gcb_set_machine_scope(void (*enter)(void), void (*leave)(void));
int  gcb_view_regions(GcbRegion *out, int max);
/* Every region list returns its full count whatever max is, and writes at most max entries: (NULL, 0) only counts, so a host can size its
 * array first (rollback_test checks this at every run, "REGIONS"). */
/* The state of this machine's views (game/race/view_state.h): the cameras, the frame being drawn, the HUD's animations, the sound driver of
 * the view's listener. It differs between peers that watch different seats (gcb_set_view_seat). A snapshot keeps it and a restore puts it
 * back (it is this machine's own past), but the sim hash peers compare leaves it out. Returns the count (may exceed max); the list changes
 * with the heap's records, so take it at every hash. */
int  gcb_view_state_regions(GcbRegion *out, int max);
int  gcb_view_sound_handle_regions(GcbRegion *out, int max);   /* of those, the sound handles the sim keeps (race/view_state.h) */
int  gcb_view_voice_handle_regions(GcbRegion *out, int max);   /* of those, voice_play_3d's (-1 when no voice is free) */
void gcb_view_counts(GcbViewCounts *out);

/* ---- the online match: the game side of the protocol's timeline (gcb_match.c; plans/online.md "Rollback in the game", "Match start") ----
 * One tick of online/lib/protocol is one VI field. The web host (web/online NetMatch) and the native tests call:
 *   gcb_match_begin        the canonical start: no Controller Pak, then the direct start (config.direct: the race state set at the title's
 *                          first frame, game/race/match_start.h) or the quick start's menu presses for the venue, and the host's seed;
 *                          tick 0 is start_after fields after the race's first frame (state 0x200000); afterwards
 *                          the machine waits before tick 0 (simulated tick -1) and the start is saved (ops.save(-1));
 *   gcb_match_advance      one tick: its timeline events first (they apply at the start of the tick), then the seats' pads, the field,
 *                          ops.save(tick), and every hash_interval ticks ops.hash(); a tick at or below the highest one ever simulated is
 *                          a re-simulation (no frame recorded, no audio mixed);
 *   gcb_match_rollback_to  the state after tick - 1 (ops.restore); the next advance is tick;
 *   gcb_match_state_hash   the hash kept after tick (a multiple of hash_interval that was simulated and not rolled back past);
 *   gcb_match_reset_to_start  back to the start (a re-sync by fast-forward follows; the ticks simulated before run again with the view off).
 * The snapshots are the host's (ops): rb_snapshot.c natively, the linear memory in the web build.
 * A packed input is the protocol's PackedInput: buttons * 65536 + (x & 255) * 256 + (y & 255); the low 16 button bits are the N64
 * controller word (A 0x8000, B 0x4000, Z 0x2000, START 0x1000, D-pad 0x0800..0x0100, L 0x0020, R 0x0010, C 0x0008..0x0001).
 * Seat s plays on controller port s.
 * Events: AI_TAKEOVER (1) in a race or circuit the game's own drone AI drives the seat's car (race_seat_drone_request, game/race/race_seats.h:
 * ai_list, the schedule row, the path search; made by the game at its next sim step, and rolled back with the state) until HUMAN_RETURN (2);
 * in battle, stunt and obstacle, which have no AI, it parks the seat. PARK (3) the seat's pad is neutral until HUMAN_RETURN (a seat the AI
 * drove is given back first). HOST_CHANGE (4) changes nothing in the game. */
#define GCB_MATCH_SEATS 16
enum { GCB_EV_AI_TAKEOVER = 1, GCB_EV_HUMAN_RETURN = 2, GCB_EV_PARK = 3, GCB_EV_HOST_CHANGE = 4 };
typedef struct { int32_t type, seat; } GcbTimelineEvent;
typedef struct {
    int32_t tick;
    int32_t canonical;                        /* 1: every input is the host's final one */
    int32_t seat_count;
    uint32_t inputs[GCB_MATCH_SEATS];         /* PackedInput per seat */
    int32_t nevents;
    GcbTimelineEvent events[GCB_MATCH_SEATS];
} GcbTickInputs;
typedef struct {
    void *user;
    void (*save)(void *user, long tick);      /* keep the state after `tick` (-1: the start) */
    int  (*restore)(void *user, long tick);   /* back to the state after `tick`; 0 when it was kept */
    uint64_t (*hash)(void *user);             /* the sim hash of the live state */
} GcbSnapshotOps;
/* GCB_MODE_PRACTICE: the SELECT MODE screen's PRACTICE (game_mode 1), one car on a race track (a leaderboard run, web/README.md "Leaderboards") */
enum { GCB_MODE_RACE = 0, GCB_MODE_CIRCUIT = 1, GCB_MODE_BATTLE = 2, GCB_MODE_STUNT = 3, GCB_MODE_OBSTACLE = 4, GCB_MODE_PRACTICE = 5 };
typedef struct {
    int32_t mode;                             /* GCB_MODE_*: a taken-over seat is the game's drone in a race or circuit, parked elsewhere */
    int32_t venue, car, players;              /* gcb_boot_quickstart_players */
    uint32_t seed;                            /* MatchRequest.seed */
    int32_t start_after;                      /* fields after the race's first frame before tick 0 (60) */
    int32_t hash_interval;                    /* 30 */
    int32_t laps;                             /* a race's laps (0: the game's own setting) */
    int32_t cars, humans, local_views;        /* the 16-seat match (gcb_set_seat_match; all 0: the quick start's players only) */
    int32_t seat_port[GCB_MATCH_SEATS];       /* 1 + the controller port of seat s; 0: none (all 0: seat s plays on port s) */
    /* the direct start (direct = 1; game/race/match_start.h): no menu presses, the race state the menus leave, made at the title's first frame.
     * venue as above (a circuit's: its schedule's), cars, humans, local_views, laps, seed, and: */
    int32_t direct;
    int32_t circuit;                          /* CIRCUIT 0-3 */
    int32_t ai_level, catch_up;               /* -1: the game's default option */
    int32_t backward, mirror;                 /* the track's alternate direction, mirrored */
    int32_t battle_win, points, minutes;      /* battle: 0 points / 1 time, the points, the minutes; stunt: the minutes (0: default) */
    struct { int32_t car, paint, team; char name[16]; } seat_car[GCB_MATCH_SEATS];   /* human seat h (in seat order): car 0-12, paint
                                                                                      (-1: the car's own), battle team, name ("": the profile's) */
    /* a circuit series, one match per race (game/race/match_start.h): the race of the circuit (0: its first) and each car's points so far
     * (the humans in seat order, then the drones) */
    int32_t circuit_race;
    int32_t circuit_points[GCB_MATCH_SEATS];
    /* 1: an online match (gcb_match_config_from_online: a racer's or a spectator's machine). The game's own post-race tables are not drawn
     * there (gcb.c online_post_race_hidden); a leaderboard run or a local game (0) draws them */
    int32_t online;
} GcbMatchConfig;
int  gcb_match_begin(const char *resources_dir, const GcbMatchConfig *config, const GcbSnapshotOps *ops);   /* 0: at tick -1; -1 (stderr says why) for a match the game cannot run: a mode on another mode's venue, more than 4 local views, more than 16 seats */
long gcb_match_simulated_tick(void);
/* the match clock's rate (TimelineClock.rate; 1 the full rate): while it is below 1 the sound side runs ahead of the simulation's fields so that
 * the sound keeps its pitch and tempo at real time (gcb_match.c "the sound at real time") */
void gcb_match_set_sound_rate(double rate);
int  gcb_match_advance(const GcbTickInputs *ti);          /* 0, or -1 when ti->tick is not simulated_tick + 1 */
int  gcb_match_rollback_to(long tick);                    /* 0, or -1 when the state before tick was not kept */
int  gcb_match_state_hash(long tick, uint64_t *out);      /* 1 when the hash after tick is held */
int  gcb_match_reset_to_start(void);
/* after a reset to the start that followed ticks nobody was shown (the renderer's warm-up before tick 0): the race's ticks are drawn and
 * mixed from tick 0 on (not re-simulated with the view off) */
void gcb_match_forget_shown(void);
/* a spectator (web/online spectator): the host wrote another machine's state at a canonical tick over this machine's (its kept state there,
 * written over this machine's start); this drops what was cached of the old state, as a restore does, and the hashes held. The simulated tick
 * came with the state (gcb_match_simulated_tick is the state's tick), and every tick after it is drawn and mixed as new. */
int  gcb_match_state_adopted(void);
/* a spectator: the view watches car slot `car` (any car of the race, a drone's too; -1: the view seat's own) and shows the SPECTATING banner
 * (game/race/race_spectate.h); returns the car watched. View only, as the view seat. */
int  gcb_set_view_car(int car);
/* the seat this machine watches (OnlineMatch.your_seat; gcb_match_config_from_online sets it): its cameras, HUD, radar marker, listener and rumble follow that seat's car; the sim is
 * the same on every peer whichever seat each one watches. Call before gcb_match_begin (a change during a match takes effect at the next race's
 * start); -1: the game's own views (view v watches player v). Kept outside the game state (race_seats.h race_view_seat_set). */
void gcb_set_view_seat(int seat);
int  gcb_view_seat(void);
/* a test driver for battle (HOST): the packed pad of a bot that drives car `car` to the nearest weapon pickup, then at the nearest other car,
 * firing; reads the live state (gcb.c "the battle bot") */
uint32_t gcb_battle_pilot(int car);
/* the rumble the game asks for the watched seat's controller (0 off, 1..40 the level; 10 and above the motor on all the time): an online match
 * has no Rumble Pak, so the host drives the controller's haptics from this, once per frame */
int  gcb_view_rumble(void);
int  gcb_match_over(void);                                /* 1 once every human seat's car finished */
int  gcb_match_online(void);                              /* 1 while an online match runs (GcbMatchConfig.online) */
long gcb_match_start_field(void);                         /* the field of tick -1 */
int  gcb_player_car_of(int port);                         /* the car of the local player on controller port `port` */
/* the scores the game's results screen orders by (game/frontend/results_sort.c): battle kills, the car's team's kills, the stunt score */
typedef struct { int32_t battle_kills, team_kills, stunt_score; } GcbCarScores;
void gcb_car_scores(int car, GcbCarScores *out);
int  gcb_circuit_points(int car);                         /* a circuit race's points for the car's place (the circuit's place points) */
int  gcb_circuit_races(void);                             /* the races of the match's circuit */
/* the online match from the ONLINE screens' request (gcb_online.h "the match"; gcb_online_match.c) */
int  gcb_match_config_from_online(const OnlineMatch *match, GcbMatchConfig *out);
int  gcb_match_results(const OnlineMatch *match, OnlineResults *out);
/* Optional extra, NOT original behaviour (off by default; ):
 * "Show EXIT GAME" enables the MAIN MENU's hidden row 9 (enable-table byte
 * 0x803B65E4+9 = 1 in every load of the front-end image) and reports the game's
 * call of the empty EXIT GAME hook 0x800EE7AC from that row. Set before
 * gcb_boot_start; poll gcb_exit_game_requested and quit when it is 1. */
void gcb_set_exit_game_option(int on);
int  gcb_exit_game_requested(void);
/* NEW, NOT original behaviour (off by default; references/front-end-screens.md): the ONLINE screens. MAIN
 * MENU row 5 becomes ONLINE and leads to the online screens (state 0x10000000),
 * built on the game's own menu machinery. Their data comes from the host in gcb_online.h (the demo provider unless
 * another is installed). Set before gcb_boot_start (boot path only). */
void gcb_set_online_option(int on);
/* NEW, NOT original behaviour (off by default; the web build's default): start at the title. The start-up screen (the MIDWAY legal
 * screen, front-end state 2) requests the title at once on its first visit (game/boot/boot_frontend.c fe_startup_screen); the attract
 * mode and the menus after it are the game's. Set before gcb_boot_start (boot path only). */
void gcb_set_start_at_title_option(int on);
/* NEW, NOT original behaviour (off by default; references/unlocks-and-cheats.md): "Unlock all". Every track (TRACK 1-6), stunt
 * arena (STUNT 1-4), OBSTACLE, battle arena (BATTLE 1-8), car, circuit and car part is available, as with
 * the CHEATS screen's ALL CARS / ALL TRACKS / ALL PARTS: the game's own switches (s16 0x801164C0/C2/C4)
 * are kept at 1 and the game's own unlock recompute 0x800F2A28 rebuilds the unlock arrays on entry to
 * the MAIN MENU. The switches are not part of the player profile: nothing is saved on the Controller
 * Pak. Set before gcb_boot_start (boot path only). gcb_unlock_all_counts: how often the switches were
 * (re)applied and the recompute run (diagnostics). */
void gcb_set_unlock_all_option(int on);
void gcb_unlock_all_counts(long *applied, long *recomputes);
/* Controller accessories: the controller's accessory slot, served to the game's own libultra
 * Controller Pak / Rumble Pak code (game/boot boot_pfs.c / boot_pak.c). kind 0 none, 1 Controller Pak
 * (32 KB image file `path`, created blank and formatted when missing; NULL = in memory), 2 Rumble Pak.
 * Any time, also while the game runs (hot-plug). gcb_pak_setup(dir): the app's configuration, from
 * RUSH_PAK ("none" or a list like "1:mem,2:rumble"; default "1:mem": a Controller Pak in controller 1)
 * with the images in `dir` (an existing folder: controller_pak_<n>.mpk); call before gcb_boot_start.
 * Returns the number of accessories inserted. gcb_rumble(port): 1 while that Rumble Pak's motor runs
 * (poll it once per frame and drive the host controller's rumble / haptics). */
int  gcb_pak_set(int port, int kind, const char *path);
int  gcb_pak_kind(int port);
int  gcb_pak_setup(const char *dir);
int  gcb_rumble(int port);


/* shipped-port audit: write the app's production dispatch table (TSV; the library has no call registry: header only) */
int  gcb_list_ports(const char *path);
/* bytes [addr, addr+len) of the game's initial data image as the resources folder defines it (the code-image data sections; no boot run).
 * len or -1. */
long gcb_resource_ram_read(const char *resources_dir, uint32_t addr, void *out, long len);


#ifdef __cplusplus
}
#endif
#endif
