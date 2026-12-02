/* Rush2049-Win/src/hle.h — HLE display path (port of the Mac app's HLEView +
 * Sources/RenderHLE): the game's own frame display list, interpreted by
 * game/render (gcb_hle_* in GameCoreBridge), drawn with OpenGL 3.3.
 * Presentation only; no game logic. */
#ifndef RUSH_HLE_H
#define RUSH_HLE_H

#include <stdint.h>

typedef struct HleView HleView;

/* GL context must be current. NULL if the shaders cannot be built. */
HleView *hle_create(void);
void hle_destroy(HleView *h);

/* Once per display frame, main thread, before hle_draw: probe the gfx task
 * the game's scheduler started (gcb_hle_probe, every frame) and, on a new
 * content hash, build the frame off the main thread (gcb_hle_snapshot ->
 * gcb_hle_build_ex on a worker thread). A finished build is picked up here.
 * After hle_latch: build the latched frame here, on the main thread. */
void hle_update(HleView *h, int frame_no);

/* Fixed-step runs: called while the game thread waits at the retrace of the
 * field the app granted last (between gcb_boot_wait_field and gcb_boot_tick):
 * latch the newest gfx task started before that retrace; from then on
 * hle_update builds each latched frame synchronously. */
void hle_latch(HleView *h);

/* Draw the newest built frame into the current framebuffer (width x height
 * pixels; the caller has cleared colour + depth). has_tick/present_tick: gcb
 * ticks + accumulator fraction at this refresh for draw-time interpolation
 * (has_tick = 0: no blend). */
void hle_draw(HleView *h, int width, int height, int has_tick, double present_tick);

/* draw-time interpolation switch (F6 in the quick start; RUSH_HLE_INTERP=0 starts it off) */
void hle_set_interp(HleView *h, int on);
int  hle_interp(const HleView *h);
/* blend factor of the last hle_draw (1 = newest frame, no blend) */
double hle_last_factor(const HleView *h);
/* out: the newer built frame's tick, the older's (-1: none), the last draw's blend factor, the frames built */
void hle_frame_clock(const HleView *h, double out[4]);

/* High quality (RUSH_HQ=1/0 on the desktop; the web page's option, web_set_high_quality; default: on when a texture pack is
 * loaded): 4x MSAA, mip chains with trilinear + 16x anisotropic filtering, alpha-to-coverage cut-outs, and the game's longer
 * view-side LOD and draw distances (gcb_set_view_detail). Off draws today's frames. */
void hle_set_high_quality(HleView *h, int on);
/* the setting a new view starts with; the web page's choice (hle_set_high_quality_choice, -1 = none) comes first */
int  hle_high_quality_default(void);
void hle_set_high_quality_choice(int on);
int  hle_high_quality(const HleView *h);
/* hle_draw into a multisampled target with high quality: game_render calls these round its clear + hle_draw */
int  hle_target_begin_view(HleView *h, int width, int height);
void hle_target_end_view(HleView *h, int width, int height);

/* one-line status for the overlay ("HLE: task ..., N draws, ... - BOOT: ...") */
const char *hle_label(HleView *h);
/* the last frame's car body calls with a GLB substitute and a draw in the scene (out[0]), and those whose substitute was drawn (out[1]) */
void hle_car_bodies(const HleView *h, int out[2]);
/* the frame shown as its packed draw list (FILE: frame.rdlf for tools/render/rhle_render and hle_gl_render); 0 written */
int hle_write_shown_frame(const HleView *h, const char *path);
/* where the pixels of the frames' textures that carry none (a frame blob's "pixels elsewhere" textures, game/render/rdl_pack.c) are, by
 * key: the web build's drawing instance keeps them (web/src/web_frame_transfer.c). Unset: such a texture has no pixels. */
void hle_frame_set_texel_source(const uint8_t *(*source)(uint64_t key, uint32_t *bytes));

#endif
