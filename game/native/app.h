/*
 * app.h -- the race and car state the Mac bridge (gcb.c) reports to the app, read from the native records.
 *
 * The bridge is plain C that cannot include native/types.h (its names clash with the system headers), so the typed reads and writes of the game's
 * records live here, in game/native/app.c: cars[] (Car), game_car[] (CarData, the per-player race record), players[], slots[], checkpoints[], cp_hdr,
 * route_pts. Values are plain C types.
 */
#ifndef NATIVE_APP_H
#define NATIVE_APP_H
#include <stdint.h>
#include <stddef.h>

typedef struct AppCar {
    float pos[3];
    float vel[3];
    float M[9];             /* orientation, row major */
    float speed;            /* |vel| */
    int rpm;
    int gear;               /* -1 reverse, 1..4 */
    float steer, gas, brake;
    int lap;                /* laps completed */
    int next_cp;            /* next checkpoint */
    int kind;               /* 2: human */
    int place;              /* 0: first (race record of the car's player slot; 0 when the car has no slot) */
    int finished;
    float finish_time;
    float race_dist;
} AppCar;

/* the RSP's address word of the OSTask inside a scheduler task record (the display-list boundary, gbi.h gfx_address_of): what the renderer is handed */
struct OSScTask;
uint32_t gfx_rsp_task_word(const struct OSScTask *task);
/* The frame's output buffers as the RSP reads them: the bytes [phys, phys + n) (physical addresses, n a multiple of 4, phys word aligned) that
 * fall in a frame block (frame_dl, at taskrec[i].commands) or a vertex buffer (vtx_buffer) are written to dst as the big-endian words of the
 * typed records; the other bytes of dst are left as they are. */
void gfx_frame_bytes(uint32_t phys, uint8_t *dst, uint32_t n);
/* the original's bytes of physical [phys, phys + n) composed from the typed state (game/native/records.c; gbi.h): the renderer's page source */
void gfx_page_read(uint32_t phys, uint8_t *dst, uint32_t n);
/* the page index of a pass of page reads (gbi.h): begin before them, end after */
int gfx_page_index_begin(void);
void gfx_page_index_end(void);
int app_num_cars(void);                          /* cars in the race, 0..16 */
int app_player_car(void);                        /* car index of the first local player */
int app_player_car_of(int player);
/* the scores the results screen orders by (frontend/results_sort.c): a battle car's kills (CarData.pl_kills) and its team's kills (team_kills of
 * team_table), a stunt car's score (stunt_scores[].key) */
int app_car_battle_kills(int car);
int app_car_team_kills(int car);
int app_car_stunt_score(int car);
/* the battle bot's view of a car (gcb_battle_pilot): in the game, its position, its nose (the matrix's third row) and the weapon it holds (8: none) */
int app_car_battle_view(int car, float pos[3], float nose[3], int *weapon);
/* weapon pickup i of the level objects (kinds 350..360) when it is on show: its position; 0 otherwise or past the last (app_level_objects) */
int app_battle_pickup(int i, float pos[3]);
int app_level_objects(void);               /* car index of player `player` (0..15: the seats of a 16-seat match) */
void app_car(int i, AppCar *o);
/* the wreck chain of a car and its race record (the crash-test tools: crash byte, wreck state, respawn event, respawn counter, selector, clock) */
typedef struct AppWreck {
    int crash;              /* the car's crash byte */
    int wreck;              /* the race record's wreck state */
    int respawn_event;      /* the race record's respawn event */
    int respawn;            /* the car's respawn counter */
    int selected;
    float clock;
} AppWreck;
void app_wreck(int i, AppWreck *o);
/* teleport / orient a car (pos feet, M row major), zero velocities */
void app_place_car(int i, const float pos[3], const float M[9]);
/* the road resource of the venue: its header counts, a replacement block (tables re-pointed as the loader road_tables_init does; the block is copied
 * and kept) and the cars' ground caches (grid leaf words, last wheel polygons, surface polygon) cleared */
int app_road_header(uint16_t counts[6]);         /* 0 when there is no road */
int app_road_swap(const uint8_t *road, size_t len);   /* 0 = swapped; -1 = block too small for its header */
void app_road_clear_caches(void);
float app_race_time(void);
/* the sim tick count (framecount) and the tick of the state the newest frame shows: the latest clock any racing car's record took
 * (update_game_data copies Car.clock to CarData.time when the frame is made), in ticks; -1 when no car is racing */
uint32_t app_sim_ticks(void);
long app_frame_state_tick(void);
/* where the newest frame shows car i (CarData.pos: its position dead-reckoned to the frame's time by update_game_data); 0 when no such car */
int app_car_shown_pos(int i, float out[3]);
/* NEW (render2): car i's four tyres where the newest frame shows them: the physics' tyre contact point (Car.TIRERWR, game feet) moved
 * with the car to its shown place (CarData.pos - Car.RWR), and the tyre's height over the road under it (Car.wheel_gap, feet, moved the
 * same way; 0 while the wheel is on the ground: compression >= 0 and road code not 8, as the physics marks it). View only. 0 when no such car */
int app_car_wheels(int i, float out[4][4]);
int app_car_brake_lit(int i);   /* NEW (render2): car i's brake lights drawn lit (car_light_tex_select's test: game_car flags 0x1000 set, 0x10 clear) */
int app_laps_to_win(void);
void app_set_laps_to_win(int n);
void app_set_random_seed(uint32_t state);   /* the game's generator (seed.state, game/math/rand.c): the online match seed */
int app_num_checkpoints(void);
void app_checkpoint(int i, float p[3]);
int app_car_body(int slot);                      /* the car model of a player slot */
void app_car_paint_set(int car, int first, int second, int third);   /* dev review only: repaint a car (-1 keeps a colour; game state) */
int app_track_id(void);
/* the high-quality look (view only): the venue (track_index), a car's speed (Car.magvel) and whether a wheel is on a boost pad (Car.roadboost) */
int app_track_index(void);
float app_car_speed(int car);
int app_car_on_boost_pad(int car);
uint32_t app_game_state(void);
uint32_t app_race_panel(void);                   /* the walk-disable word the race panel code reads */
int app_road_points(void);                       /* number of road points, 0 when there is no road */
int app_road_point(int i, int *x, int *z);       /* the x and z of road point i */
/* The track's paths as x / z pairs into xz (at most max points; the number written): path 0 the minimap's route (route_pts, a loop),
 * 1..4 the AI's route lists (routes[]); 0 for a path the track does not have. Read only (the view: the model trees keep off the road). */
int app_track_path(int path, float *xz, int max);
/* The views the last frame was drawn with (render_view): each view's eye (game units: the frame's world positions are (position - eye) * 16,
 * x negated unless the track is mirrored) into eyes[view] (at most max views); *mirrored = the mirrored track's flag. The number of views. */
int app_view_eyes(float (*eyes)[3], int max, int *mirrored);


/* the car record around the car update the bridge guards: a fault inside the update restores the car and its player's race record */
#define APP_CAR_STATE_MAX 4096                  /* upper bound of app_car_state_size() (checked in app.c) */
size_t app_car_state_size(void);
void app_car_state_save(int i, void *dst);
void app_car_state_restore(int i, const void *src);
int app_car_kind(int i);                         /* 2: human */

uint32_t app_game_frames(void);                  /* game_loop passes */

/* the main menu and the CHEATS screen the standalone start and the options of the app drive */
int app_cheat_code(int k, int *n, uint32_t held[20], uint32_t pressed[20]);   /* code record k: step count and the held / pressed controller bits of each step (game button bits); 0 when k is not a record */
void app_menu_row_enable(int row);                                            /* the main menu's row enable table */
int app_menu_selected(void);                                                  /* the main menu's selected row */

/* "Unlock all" (Rush2049-Mac/Sources/GameCoreBridge/gcb_unlock_all.h): the CHEATS screen's ALL CARS / ALL TRACKS / ALL PARTS switches and the game's unlock recompute */
int app_unlock_switches_apply(void);                                          /* the three switches to 1; 1 when any of them was not 1 */
int app_unlock_players_ready(void);                                           /* every local player's profile chain (reference, slot, data link, block) is there for the recompute */
void app_unlock_recompute(void);                                              /* unl_recompute: the unlock tables of every local player */

#endif
