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
 *   state (9 i32, web_view_car_state), texels flush (1: the drawing instance forgets the texels it keeps, below), the cars' brake lights
 *   (u32, bit i: car i's lit; gcb_view_cars), the wheel count and 16 x 4 x 4 f32 tyres (gcb_hle_frame_wheels at the tick: contact
 *   point x, y, z, height over the road: 0 on the ground);
 *   then the packed RDLF blob (gcb_hle_take_built_views) less the pixels the drawing instance already has, then the blend copy
 *   (gcb_hle_blend_pack).
 *
 * Texels go once. A frame's blob carries every texture's pixels (RGBA8, most of its bytes: the same textures frame after frame). The
 * drawing instance keeps the pixels it has been sent by texture key (the texel store) and the renderer reads them from there
 * (hle_frame_set_texel_source); the simulating instance remembers which keys it sent (the sent set) and sends only the pixels of the
 * others, marking those textures "pixels elsewhere" (game/render/rdl_pack.c). The sent set mirrors the store exactly: every message
 * reaches the store in order (a frame the page drops still goes through web_view_keep_texels), and the store forgets only when a
 * message says so: when the keys sent reach TEXEL_STORE_BYTES, the next message carries the flush and all of its own pixels again. The
 * sent set lies in the host's statics, which the match's snapshots leave out: a rollback never takes it back.
 * The other way, rarely: the build settings the drawing instance's renderer chose for its window and look (web_view_build_settings ->
 * web_sim_set_build_settings), and once per venue the track's paths and the paint table (web_sim_track_paths -> web_view_set_track_paths,
 * web_sim_paint_colors -> web_view_set_paint_colors). */
#include <emscripten.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "gcb.h"
#include "hle.h"

void web_view_car_state(unsigned out);   /* web_match.c */

#define FRAME_MAGIC 0x4D465352u   /* "RSFM" */
enum {
    W_MAGIC, W_BLOB_BYTES, W_BLEND_BYTES, W_TASK, W_DRAWS, W_TICK, W_GAME_STATE, W_FIELD, W_VENUE, W_SPEED, W_BOOST,
    W_VIEW_COUNT, W_MIRRORED, W_EYES, W_CAR_COUNT = W_EYES + 12, W_CARS, W_CAR_STATE = W_CARS + 64, W_TEXELS_FLUSH = W_CAR_STATE + 9,
    W_CAR_LIGHTS, W_WHEEL_COUNT, W_WHEELS, FRAME_HEADER_WORDS = W_WHEELS + 16 * 4 * 4
};
/* the RDLF blob's offsets this file reads and writes (game/render/rdl_pack.c) */
enum { RDLF_NTEX = 24, RDLF_OFF_TEX = 60, RDLF_OFF_PIXELS = 72, RDLF_TOTAL = 88, RDLF_TEX_BYTES = 48,
       TEX_KEY = 0, TEX_ELSEWHERE = 18, TEX_PIXEL_OFFSET = 36, TEX_PIXEL_BYTES = 40 };
/* what the drawing instance keeps of the texels at most (the sent set's bytes before a flush): the view zone's room */
#define TEXEL_STORE_BYTES ((size_t)12 << 20)
#define TEXEL_SLOTS 8192   /* keys in the sent set and the store at most (a power of two) */

static uint32_t f32_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bits_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }   /* little-endian, as the module's memory */
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t key_slot(uint64_t key) { return (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (TEXEL_SLOTS - 1); }

/* what the messages carried (web_sim_frame_bytes): the blobs as built, their pixels as built, the pixels sent, the flushes */
static struct { double blob, pixels, pixels_sent; uint32_t messages, flushes; } g_sent_bytes;

/* ---- the simulating instance's sent set ---- */
static struct {
    uint64_t key[TEXEL_SLOTS];
    uint8_t used[TEXEL_SLOTS];
    uint32_t count;
    size_t bytes;
    int flushed;   /* the first message flushes: the store may hold another match's texels */
} g_sent;

static int sent_has(uint64_t key)
{
    for (uint32_t i = key_slot(key); g_sent.used[i]; i = (i + 1) & (TEXEL_SLOTS - 1))
        if (g_sent.key[i] == key) return 1;
    return 0;
}
static void sent_add(uint64_t key, uint32_t bytes)
{
    uint32_t i = key_slot(key);
    for (; g_sent.used[i]; i = (i + 1) & (TEXEL_SLOTS - 1))
        if (g_sent.key[i] == key) return;
    g_sent.used[i] = 1; g_sent.key[i] = key;
    g_sent.count++;
    g_sent.bytes += bytes;
}

/* The blob without the pixels of the textures the store has (sent before), into out (room for blob_len bytes); its length. Whether this
 * message flushes the store goes to *flush: when the new pixels would take the sent bytes past TEXEL_STORE_BYTES (or the keys past half
 * the slots), the store starts over and the message carries every pixel of its frame. */
static size_t copy_blob_less_sent(const uint8_t *blob, size_t blob_len, uint8_t *out, int *flush)
{
    uint32_t ntex = rd32(blob + RDLF_NTEX), off_tex = rd32(blob + RDLF_OFF_TEX), off_pix = rd32(blob + RDLF_OFF_PIXELS);
    if ((size_t)off_tex + (size_t)ntex * RDLF_TEX_BYTES > blob_len || off_pix > blob_len) {   /* not a blob this file reads: as it is */
        memcpy(out, blob, blob_len);
        *flush = 0;
        return blob_len;
    }
    size_t fresh = 0;
    uint32_t fresh_keys = 0;
    for (uint32_t i = 0; i < ntex; i++) {
        const uint8_t *t = blob + off_tex + (size_t)i * RDLF_TEX_BYTES;
        if (rd32(t + TEX_PIXEL_BYTES) && !sent_has(rd64(t + TEX_KEY))) { fresh += rd32(t + TEX_PIXEL_BYTES); fresh_keys++; }
    }
    *flush = !g_sent.flushed || g_sent.bytes + fresh > TEXEL_STORE_BYTES || g_sent.count + fresh_keys > TEXEL_SLOTS / 2;
    if (*flush) { memset(&g_sent, 0, sizeof g_sent); g_sent.flushed = 1; g_sent_bytes.flushes++; }
    g_sent_bytes.messages++;
    g_sent_bytes.blob += (double)blob_len;
    g_sent_bytes.pixels += (double)(blob_len - off_pix);
    memcpy(out, blob, off_pix);
    size_t po = 0;
    for (uint32_t i = 0; i < ntex; i++) {
        uint8_t *t = out + off_tex + (size_t)i * RDLF_TEX_BYTES;
        uint32_t n = rd32(t + TEX_PIXEL_BYTES), from = rd32(t + TEX_PIXEL_OFFSET);
        if (!n) continue;
        uint64_t key = rd64(t + TEX_KEY);
        if ((size_t)off_pix + from + n > blob_len) { wr32(t + TEX_PIXEL_BYTES, 0); continue; }
        if (sent_has(key)) {   /* the store has it (or this message's earlier texture of the same key) */
            t[TEX_ELSEWHERE] = 1;
            wr32(t + TEX_PIXEL_OFFSET, 0); wr32(t + TEX_PIXEL_BYTES, 0);
            continue;
        }
        memcpy(out + off_pix + po, blob + off_pix + from, n);
        wr32(t + TEX_PIXEL_OFFSET, (uint32_t)po);
        po += n;
        sent_add(key, n);
    }
    size_t len = off_pix + po;
    g_sent_bytes.pixels_sent += (double)po;
    wr32(out + RDLF_TOTAL, (uint32_t)len);
    return len;
}

/* ---- the drawing instance's texel store ---- */
typedef struct { uint64_t key[TEXEL_SLOTS]; uint8_t *pixels[TEXEL_SLOTS]; uint32_t bytes[TEXEL_SLOTS]; } TexelStore;
static TexelStore *g_store;
/* A flushed store is freed only once frames that may still read it are gone: the renderer keeps a few frames (the draw's pair, the
 * frame latched), the page queues two; a flush frees the store before the last after STORE_RETIRE_PUTS frames have come since. */
#define STORE_RETIRE_PUTS 64
static TexelStore *g_retired;
static long g_puts, g_retired_at;

static void store_free(TexelStore *s)
{
    if (!s) return;
    for (uint32_t i = 0; i < TEXEL_SLOTS; i++) free(s->pixels[i]);
    free(s);
}

static const uint8_t *store_lookup(const TexelStore *s, uint64_t key, uint32_t *bytes)
{
    if (!s) return NULL;
    for (uint32_t i = key_slot(key); s->pixels[i]; i = (i + 1) & (TEXEL_SLOTS - 1))
        if (s->key[i] == key) { *bytes = s->bytes[i]; return s->pixels[i]; }
    return NULL;
}
/* the renderer's texel source: the store, and the one a flush retired (for the frames from before the flush still drawn) */
static const uint8_t *store_find(uint64_t key, uint32_t *bytes)
{
    const uint8_t *px = store_lookup(g_store, key, bytes);
    return px ? px : store_lookup(g_retired, key, bytes);
}

static void store_flush(void)
{
    if (g_retired && g_puts - g_retired_at >= STORE_RETIRE_PUTS) { store_free(g_retired); g_retired = NULL; }
    if (g_retired) store_free(g_store);   /* two flushes within a few frames: the newer store goes at once (its frames are drawn
                                            from the message's own pixels, which every flushing message carries) */
    else { g_retired = g_store; g_retired_at = g_puts; }
    g_store = NULL;
}

/* A message's texels into the store (its flush first). Every message the page receives goes through here, in order, drawn or not. */
static void store_take(const uint8_t *msg, size_t len)
{
    const uint32_t *h = (const uint32_t *)msg;
    if (len < FRAME_HEADER_WORDS * 4 || h[W_MAGIC] != FRAME_MAGIC) return;
    if (h[W_TEXELS_FLUSH]) store_flush();
    if (!g_store) {
        g_store = calloc(1, sizeof *g_store);
        if (!g_store) return;
        hle_frame_set_texel_source(store_find);
    }
    const uint8_t *blob = msg + FRAME_HEADER_WORDS * 4;
    size_t blob_len = h[W_BLOB_BYTES];
    if (blob_len < 96 || FRAME_HEADER_WORDS * 4 + blob_len > len) return;
    uint32_t ntex = rd32(blob + RDLF_NTEX), off_tex = rd32(blob + RDLF_OFF_TEX), off_pix = rd32(blob + RDLF_OFF_PIXELS);
    if ((size_t)off_tex + (size_t)ntex * RDLF_TEX_BYTES > blob_len) return;
    for (uint32_t i = 0; i < ntex; i++) {
        const uint8_t *t = blob + off_tex + (size_t)i * RDLF_TEX_BYTES;
        uint32_t n = rd32(t + TEX_PIXEL_BYTES), from = rd32(t + TEX_PIXEL_OFFSET);
        if (!n || (size_t)off_pix + from + n > blob_len) continue;
        uint64_t key = rd64(t + TEX_KEY);
        uint32_t k = key_slot(key);
        for (; g_store->pixels[k] && g_store->key[k] != key; k = (k + 1) & (TEXEL_SLOTS - 1)) {}
        if (g_store->pixels[k]) continue;
        uint8_t *px = malloc(n);
        if (!px) continue;   /* the texture reads no pixels: drawn untextured until the next flush */
        memcpy(px, blob + off_pix + from, n);
        g_store->key[k] = key; g_store->pixels[k] = px; g_store->bytes[k] = n;
    }
}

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
    size_t total = FRAME_HEADER_WORDS * 4 + blob_len + blend_len;   /* at most: the pixels sent before stay out */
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
    {
        float shown[16][3];
        uint32_t lit = 0;
        gcb_view_cars(shown, &lit);
        h[W_CAR_LIGHTS] = lit;
    }
    {   /* every car's tyres as the frame shows them: the contact point and its height over the road (render2's wheel contact) */
        float wheels[16][4][4];
        memset(wheels, 0, sizeof wheels);
        int nw = tick >= 0 ? gcb_hle_frame_wheels(tick, wheels) : 0;
        h[W_WHEEL_COUNT] = (uint32_t)nw;
        memcpy(&h[W_WHEELS], wheels, sizeof wheels);
    }
    int flush = 0;
    size_t sent_len = copy_blob_less_sent(blob, blob_len, msg + FRAME_HEADER_WORDS * 4, &flush);
    h[W_BLOB_BYTES] = (uint32_t)sent_len;
    h[W_TEXELS_FLUSH] = (uint32_t)flush;
    if (blend) gcb_hle_blend_pack(blend, msg + FRAME_HEADER_WORDS * 4 + sent_len, blend_len);
    gcb_hle_free(blob);
    if (blend) gcb_hle_blend_free(blend);
    *(uint32_t *)(uintptr_t)out_len = (uint32_t)(FRAME_HEADER_WORDS * 4 + sent_len + blend_len);
    return (unsigned)(uintptr_t)msg;
}

/* the messages' bytes so far as 5 f64 at out: messages, blob bytes as built, their pixel bytes, the pixel bytes sent, flushes */
EMSCRIPTEN_KEEPALIVE void web_sim_frame_bytes(unsigned out)
{
    double *o = (double *)(uintptr_t)out;
    o[0] = g_sent_bytes.messages; o[1] = g_sent_bytes.blob; o[2] = g_sent_bytes.pixels; o[3] = g_sent_bytes.pixels_sent;
    o[4] = g_sent_bytes.flushes;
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
    store_take(m, (size_t)len);
    g_puts++;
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
    {   /* the cars where the frame shows them, and their brake lights (render2) */
        float pos[16][3];
        int n = (int)h[W_CAR_COUNT] > 16 ? 16 : (int)h[W_CAR_COUNT];
        memset(pos, 0, sizeof pos);
        for (int i = 0; i < n; i++)
            for (int c = 0; c < 3; c++) pos[i][c] = bits_f32(h[W_CARS + 4 * i + c]);
        gcb_view_cars_set((const float (*)[3])pos, n, h[W_CAR_LIGHTS]);
    }
    {   /* their tyres */
        float wheels[16][4][4];
        memcpy(wheels, &h[W_WHEELS], sizeof wheels);
        gcb_view_wheels_set((const float (*)[4][4])wheels, (int)h[W_WHEEL_COUNT]);
    }
    GcbFrameViews views;
    memset(&views, 0, sizeof views);
    views.count = (int)h[W_VIEW_COUNT];
    views.mirrored = (int)h[W_MIRRORED];
    for (int v = 0; v < 4; v++)
        for (int c = 0; c < 3; c++) views.eye[v][c] = bits_f32(h[W_EYES + 3 * v + c]);
    gcb_hle_put_built(blob, blob_len, blend, h[W_TASK], (int)h[W_DRAWS], &views, (long)(int32_t)h[W_TICK]);
    return (int)(int32_t)h[W_TICK];
}

/* A message the page does not draw (its queue keeps the newest two): its texels still go to the store, which the next messages count on */
EMSCRIPTEN_KEEPALIVE void web_view_keep_texels(unsigned msg, int len)
{
    if (len > 0) store_take((const uint8_t *)(uintptr_t)msg, (size_t)len);
}

/* tests (RUSH_BUILD_BENCH): the newest frame built n times now (gcb_hle_build_bench), each part's ms summed as 4 f64 at out; the
 * builds made */
EMSCRIPTEN_KEEPALIVE int web_sim_build_bench(int n, unsigned out) { return gcb_hle_build_bench(n, (double *)(uintptr_t)out); }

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
