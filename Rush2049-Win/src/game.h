/* Rush2049-Win/src/game.h — the app's game session (port of Game/Game.swift,
 * Game/GameCore.swift, Input/PadInput.swift, Core/Settings.swift). */
#ifndef RUSH_GAME_H
#define RUSH_GAME_H
#include <SDL.h>

/* the bridge + resources, then the game's own boot (RUSH_VENUE: with the
 * quick start's menu presses); GL context current (renderers). 0 ok */
int  game_init(void);
/* a session that only draws: the machine is started by someone else (the web host's online match instance runs
 * gcb_match_begin), so no boot, no pads; game_latch takes the frame the game started last, game_render draws it */
int  game_init_view(void);
void game_latch(void);
void game_take_frame(void);   /* the newest built frame installed without a draw (game.c) */
/* one display frame: held[] / pressed[] are SDL scancode states (pressed =
 * key-down edges since the last call). */
void game_update(const Uint8 *held, const Uint8 *pressed);
/* draw the frame into the current framebuffer (W x H pixels) */
void game_render(int W, int H, float dt);
int  game_wants_quit(void);
/* the VI field the game has reached (screenshot log) */
long game_field(void);
void game_shutdown(void);

/* The game controller the host reads (game.c maps it to the N64 pad): buttons by role (bit HOST_PAD_*), sticks up / right
 * positive, triggers 0..1. host_gamepad_read: 0 when no controller is connected. Windows: SDL's first game controller (game.c);
 * web: the Gamepad API's first "standard"-mapping pad (web/src/web_main.c). */
enum { HOST_PAD_A, HOST_PAD_B, HOST_PAD_X, HOST_PAD_Y, HOST_PAD_LEFT_SHOULDER, HOST_PAD_RIGHT_SHOULDER, HOST_PAD_START,
       HOST_PAD_DPAD_UP, HOST_PAD_DPAD_DOWN, HOST_PAD_DPAD_LEFT, HOST_PAD_DPAD_RIGHT, HOST_PAD_BUTTONS };
typedef struct { unsigned buttons; float left_x, left_y, right_x, right_y, left_trigger, right_trigger; } HostGamepad;
int  host_gamepad_read(HostGamepad *o);
void host_gamepad_rumble(int on);   /* the Rumble Pak's motor on the controller, renewed every 0.4 s while on */
#ifdef __EMSCRIPTEN__
#define WEB_PAK_DIR "/pak"           /* the web host's Controller Pak folder (IndexedDB, IDBFS) */
#endif

/* High quality (hle.h): the user's choice, 1 / 0, or -1 = the default (on with a texture pack); applies to the live view at once */
void game_set_high_quality(int on);
/* An online match's draw clock: the present time in match ticks (fractional), so the frames interpolate between the last two built
 * (hle.c factor_at); has 0: none (the frame drawn as built) */
void game_set_present_tick(int has, double tick);
/* the frames on screen (hle_frame_clock): the newer frame's tick, the older's, the blend factor of the last draw (1: the newer as built),
 * the frames built so far */
void game_view_frame_clock(double out[4]);
/* the last frame drawn: its car body calls with a GLB substitute and a draw in the scene (out[0]), those whose substitute was drawn (out[1]) */
void game_car_bodies(int out[2]);
/* the frame shown, as its packed draw list (hle_write_shown_frame); 0 written */
int  game_write_frame(const char *path);

#endif
