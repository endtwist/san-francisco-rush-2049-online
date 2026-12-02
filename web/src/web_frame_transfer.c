/* web/src/web_frame_transfer.c — an online match split over two instances of the app (web/online/src/browser/sim-worker.ts):
 *
 *   the simulating instance (RUSH_MATCH_INSTANCE=sim, in a Worker: no window, no renderer) runs the match and builds every frame at its
 *   gfx task's start (gcb_hle_set_build_on_record); web_sim_take_frame packs the newest built frame with what the renderer reads of the
 *   game into one message the page carries over as bytes;
 *   the drawing instance (RUSH_MATCH_INSTANCE=view, on the page's canvas: no game of its own) takes it (web_view_put_frame) as the frame
 *   its own bridge built (gcb_hle_put_built) and draws it as the match instance draws its own frames (web_match_frame).
 *
 * Both are the same module (rush2049.wasm), so a record is copied as it is laid out. The message, all little-endian:
 *   FRAME_HEADER_WORDS u32: magic, blob bytes, blend bytes, task, draws, tick (i32), game state, field, venue, speed (f32), boost pad,
 *   view count, mirrored, 12 f32 eyes, car count, 16 x 4 f32 cars (gcb_hle_frame_cars at the tick: x, y, z, kind), the watched car's
 *   state (9 i32, web_view_car_state);
 *   then the packed RDLF blob (gcb_hle_take_built_views), then the blend copy (gcb_hle_blend_pack).
 * The other way, rarely: the build settings the drawing instance's renderer chose for its window and look (web_view_build_settings ->
 * web_sim_set_build_settings), and once per venue the track's paths and the paint table (web_sim_track_paths -> web_view_set_track_paths,
 * web_sim_paint_colors -> web_view_set_paint_colors). */
#include <emscripten.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "gcb.h"

void web_view_car_state(unsigned out);   /* web_match.c */

#define FRAME_MAGIC 0x4D465352u   /* "RSFM" */
enum {
    W_MAGIC, W_BLOB_BYTES, W_BLEND_BYTES, W_TASK, W_DRAWS, W_TICK, W_GAME_STATE, W_FIELD, W_VENUE, W_SPEED, W_BOOST,
    W_VIEW_COUNT, W_MIRRORED, W_EYES, W_CAR_COUNT = W_EYES + 12, W_CARS, W_CAR_STATE = W_CARS + 64, FRAME_HEADER_WORDS = W_CAR_STATE + 9
};

static uint32_t f32_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bits_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* The newest built frame as one message (malloc'd in the view zone: the page copies it out and frees it with web_free); its length at
 * out_len (u32). 0: no frame built since the last take. */
EMSCRIPTEN_KEEPALIVE unsigned web_sim_take_frame(unsigned out_len)
{
    *(uint32_t *)(uintptr_t)out_len = 0;
    uint8_t *blob = NULL;
    size_t blob_len = 0;
    void *blend = NULL;
    uint32_t task = 0;
    GcbFrameViews views;
    memset(&views, 0, sizeof views);
    int draws = gcb_hle_take_built_views(&blob, &blob_len, &blend, &task, &views);
    if (!blob) return 0;
    size_t blend_len = blend ? gcb_hle_blend_pack(blend, NULL, 0) : 0;
    size_t total = FRAME_HEADER_WORDS * 4 + blob_len + blend_len;
    uint8_t *msg = malloc(total);
    if (!msg) { gcb_hle_free(blob); if (blend) gcb_hle_blend_free(blend); return 0; }
    uint32_t *h = (uint32_t *)msg;
    memset(h, 0, FRAME_HEADER_WORDS * 4);
    long tick = gcb_hle_built_tick();
    GcbViewLook look;
    gcb_view_look(&look);
    GcbBootInfo boot;
    gcb_boot_info(&boot);
    h[W_MAGIC] = FRAME_MAGIC;
    h[W_BLOB_BYTES] = (uint32_t)blob_len;
    h[W_BLEND_BYTES] = (uint32_t)blend_len;
    h[W_TASK] = task;
    h[W_DRAWS] = (uint32_t)draws;
    h[W_TICK] = (uint32_t)(int32_t)tick;
    h[W_GAME_STATE] = gcb_game_state();
    h[W_FIELD] = (uint32_t)boot.field;
    h[W_VENUE] = (uint32_t)look.venue;
    h[W_SPEED] = f32_bits(look.speed);
    h[W_BOOST] = (uint32_t)look.boost_pad;
    h[W_VIEW_COUNT] = (uint32_t)views.count;
    h[W_MIRRORED] = (uint32_t)views.mirrored;
    for (int v = 0; v < 4; v++)
        for (int c = 0; c < 3; c++) h[W_EYES + 3 * v + c] = f32_bits(views.eye[v][c]);
    float cars[16][4];
    int ncars = tick >= 0 ? gcb_hle_frame_cars(tick, cars) : 0;
    h[W_CAR_COUNT] = (uint32_t)ncars;
    if (ncars > 0) memcpy(&h[W_CARS], cars, (size_t)ncars * sizeof cars[0]);
    web_view_car_state((unsigned)(uintptr_t)&h[W_CAR_STATE]);
    memcpy(msg + FRAME_HEADER_WORDS * 4, blob, blob_len);
    if (blend) gcb_hle_blend_pack(blend, msg + FRAME_HEADER_WORDS * 4 + blob_len, blend_len);
    gcb_hle_free(blob);
    if (blend) gcb_hle_blend_free(blend);
    *(uint32_t *)(uintptr_t)out_len = (uint32_t)total;
    return (unsigned)(uintptr_t)msg;
}

/* A message of web_sim_take_frame (len bytes at msg, the page's copy): the frame this instance draws next (web_match_frame). Returns the
 * frame's tick, -2 for a message that is not a whole frame. */
EMSCRIPTEN_KEEPALIVE int web_view_put_frame(unsigned msg, int len)
{
    const uint8_t *m = (const uint8_t *)(uintptr_t)msg;
    if (len < FRAME_HEADER_WORDS * 4) return -2;
    uint32_t h[FRAME_HEADER_WORDS];
    memcpy(h, m, sizeof h);
    size_t blob_len = h[W_BLOB_BYTES], blend_len = h[W_BLEND_BYTES];
    if (h[W_MAGIC] != FRAME_MAGIC || (size_t)len < sizeof h + blob_len + blend_len || blob_len == 0) return -2;
    uint8_t *blob = malloc(blob_len);
    if (!blob) return -2;
    memcpy(blob, m + sizeof h, blob_len);
    void *blend = blend_len ? gcb_hle_blend_unpack(m + sizeof h + blob_len, blend_len) : NULL;
    GcbViewState state;
    memset(&state, 0, sizeof state);
    state.game_state = h[W_GAME_STATE];
    state.field = (int32_t)h[W_FIELD];
    state.look.venue = (int32_t)h[W_VENUE];
    state.look.speed = bits_f32(h[W_SPEED]);
    state.look.boost_pad = (int32_t)h[W_BOOST];
    gcb_view_state_set(&state);
    GcbFrameViews views;
    memset(&views, 0, sizeof views);
    views.count = (int)h[W_VIEW_COUNT];
    views.mirrored = (int)h[W_MIRRORED];
    for (int v = 0; v < 4; v++)
        for (int c = 0; c < 3; c++) views.eye[v][c] = bits_f32(h[W_EYES + 3 * v + c]);
    gcb_hle_put_built(blob, blob_len, blend, h[W_TASK], (int)h[W_DRAWS], &views, (long)(int32_t)h[W_TICK]);
    return (int)(int32_t)h[W_TICK];
}

/* the header's size, and where the cars and the watched car's state are in it (the page reads them from the message) */
EMSCRIPTEN_KEEPALIVE int web_frame_header_words(void) { return FRAME_HEADER_WORDS; }

/* the build settings as 5 u32 at out (aspect, margin as f32; scenery_force_all; the two view detail scales as f32) */
EMSCRIPTEN_KEEPALIVE void web_view_build_settings(unsigned out)
{
    GcbBuildSettings s;
    gcb_view_build_settings(&s);
    uint32_t *o = (uint32_t *)(uintptr_t)out;
    o[0] = f32_bits(s.aspect); o[1] = f32_bits(s.margin); o[2] = (uint32_t)s.scenery_force_all;
    o[3] = f32_bits(s.lod_distance_scale); o[4] = f32_bits(s.draw_distance_scale);
}

EMSCRIPTEN_KEEPALIVE void web_sim_set_build_settings(unsigned in)
{
    const uint32_t *w = (const uint32_t *)(uintptr_t)in;
    GcbBuildSettings s = { bits_f32(w[0]), bits_f32(w[1]), (int32_t)w[2], bits_f32(w[3]), bits_f32(w[4]) };
    gcb_view_build_settings_set(&s);
}

/* the track's paths for the model trees: GCB_VIEW_TRACK_PATHS counts (i32), then each path's x, z (f32) in turn; the bytes written
 * (out must hold web_track_paths_max_bytes) */
EMSCRIPTEN_KEEPALIVE int web_track_paths_max_bytes(void) { return GCB_VIEW_TRACK_PATHS * 4 + GCB_VIEW_TRACK_PATHS * GCB_VIEW_TRACK_PATH_MAX * 8; }

EMSCRIPTEN_KEEPALIVE int web_sim_track_paths(unsigned out)
{
    int32_t *counts = (int32_t *)(uintptr_t)out;
    float *xz = (float *)(counts + GCB_VIEW_TRACK_PATHS);
    for (int k = 0; k < GCB_VIEW_TRACK_PATHS; k++) {
        counts[k] = gcb_track_path(k, xz, GCB_VIEW_TRACK_PATH_MAX);
        xz += 2 * counts[k];
    }
    return (int)((uint8_t *)xz - (uint8_t *)(uintptr_t)out);
}

EMSCRIPTEN_KEEPALIVE void web_view_set_track_paths(unsigned in)
{
    const int32_t *counts = (const int32_t *)(uintptr_t)in;
    const float *xz = (const float *)(counts + GCB_VIEW_TRACK_PATHS);
    for (int k = 0; k < GCB_VIEW_TRACK_PATHS; k++) {
        gcb_view_track_path_set(k, xz, counts[k]);
        xz += 2 * counts[k];
    }
}

/* the paint table (32 u32 RGBA5551 colours) the renderer picks the car models' paint by */
EMSCRIPTEN_KEEPALIVE void web_sim_paint_colors(unsigned out) { gcb_paint_colors((uint32_t *)(uintptr_t)out); }
EMSCRIPTEN_KEEPALIVE void web_view_set_paint_colors(unsigned in) { gcb_paint_colors_set((const uint32_t *)(uintptr_t)in); }
