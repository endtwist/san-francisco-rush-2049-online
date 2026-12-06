/* Rush2049-Win/src/hle.c — HLE display path (port of the Mac app's HLEView,
 * Rush2049-Mac/Sources/Rendering/Renderer.swift).
 *
 * Probe (fast, main thread, every `every` frames) -> on a new content hash,
 * build (texture decode + references/display-lists-and-textures.md keys, on the pages the snapshot recorded) and parse
 * the packed "RDLF" blob on a worker thread -> hle_renderer_encode() into the
 * caller's framebuffer every frame (references/display-lists-and-textures.md app API).
 *
 * The Swift serial DispatchQueue is one SDL worker thread with a one-slot job
 * and a one-slot result; DispatchQueue.main.async is the result being picked
 * up at the start of the next hle_update (main thread).
 *
 * Fixed-step runs (RUSH_SHOT, RUSH_FIXEDSTEP, RUSH_AUTOPILOT): hle_latch takes
 * the frame at a fixed point of the game's timeline and hle_update builds it
 * on the main thread before it is drawn (HLEView.latch / buildLatched).
 * Presentation only. */
#include "hle.h"
#include "hle_internal.h"
#include "util.h"
#include "gcb.h"

#include <SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    HleFrame *frame;
    void *blend;
    long tick;
    int source;
    long session;
} Built;

/* The built frames the draw-time interpolation keeps: enough that the time it shows (the present tick less the frames' arrival lag) lies
 * between two of them when the frames come unevenly (a busy simulation's frames 0-4 ticks late), not past the newest. */
#define HLE_FRAME_QUEUE 6

struct HleView {
    HleRenderer rhle;

    /* worker */
    SDL_Thread *thread;
    SDL_mutex *mx;
    SDL_cond *cv;
    int quit;
    int job_ready;
    void *job_snap;
    uint32_t job_task;
    uint64_t job_hash;
    int job_src;
    long job_tick, job_sess;
    int res_ready;
    HleFrame *res_frame;
    void *res_blend;
    double res_ms;
    uint64_t res_hash;
    int res_src;
    long res_tick, res_sess;

    /* HLEView state */
    uint64_t hash, shownHash;
    uint32_t task;
    int source;
    int draws;
    HleFrame *frame;
    int lastProbe;
    int building;
    int builds;
    double buildMs;
    HleRenderStats lastStats;

    /* fixed step: the latched gfx task (hle_latch), built by the next hle_update */
    int syncBuild;
    int hasLatched;
    void *latchedSnap;
    uint32_t latchedTask;
    uint64_t latchedHash;
    int latchedSource;
    long latchedTick;               /* the match tick the latched built frame was built in (gcb_hle_built_tick; 0: none) */
    GcbFrameViews latchedViews;     /* the latched built frame's views (buildOnRecord) */
    /* the web build: the bridge builds each frame at its RSP start (gcb_hle_set_build_on_record); the latch takes the built frame */
    int buildOnRecord;
    uint8_t *latchedBlob;
    size_t latchedLen;
    void *latchedBlend;

    /* draw-time interpolation (references/display-lists-and-textures.md/061 P6): the last HLE_FRAME_QUEUE built frames, oldest first;
     * ringMatched[i]: what frame i's blend copy is matched against (MATCHED_TO_NEXT: the frame after it, the pair's drawing; MATCHED_TO_PREVIOUS:
     * the frame before it, the newest frame's motion; 0 none). prevB / curB are the pair the last draw blended (copies: the ring owns them) */
    Built ring[HLE_FRAME_QUEUE];
    int ringMatched[HLE_FRAME_QUEUE];
    int nring;
    Built prevB, curB;
    int hasPrev, hasCur;
    int interpEnabled;
    GcbBlendStats blendStats;
    double lastFactor;
    uint8_t *vbuf;
    size_t vbufLen;
    int traceInterp, trace1;
    int encodes, blendedEncodes;
    int hasLastPresent;
    double lastPresentTick;
    double arrivalLag;          /* the lag the draws use: it follows arrivalLagTarget at most ARRIVAL_LAG_SLEW of the time drawn */
    double arrivalLagTarget;
    double extrapolateTicks;    /* how far past the newest frame its time may be shown (RUSH_VIEW_EXTRAPOLATE, ticks; 0: held there) */
    double viewLead;            /* the time shown this much later than the frames' arrival allows (RUSH_VIEW_LEAD, ticks): drawn ahead */

    char label[512];

    /* the high-quality look (hle_look.c): made on first use; the previous positions of the draw-list vertices for its motion */
    HleLook *look;
    int lookFailed;
    uint8_t *pairStart;     /* the motion's other end: the drawn frame's vertices at the other frame of the pair's transforms */
    size_t pairStartLen;
    const HleFrame *pairStartFrame;
    int pairMatched;
    uint8_t *prevVerts;
    size_t prevVertsLen;
    int fieldsPerFrame, lastBuildField;
    int hasLastShown, lastShownBuilds;
    double lastShownFactor;
    uint64_t lastRefreshTicks;
};

/* ---- worker (Swift: queue.async) ---- */

/* A built frame's views (gcb_hle_snapshot_views: the eyes it was drawn with), for the model trees. */
static void set_frame_views(HleFrame *f, const GcbFrameViews *v)
{
    if (!f) return;
    f->nviewEyes = v->count < 0 ? 0 : v->count > 4 ? 4 : v->count;
    memcpy(f->viewEyes, v->eye, sizeof f->viewEyes);
    f->mirrored = v->mirrored;
}

static int worker_main(void *arg)
{
    HleView *h = arg;
    SDL_LockMutex(h->mx);
    for (;;) {
        while (!h->job_ready && !h->quit) SDL_CondWait(h->cv, h->mx);
        if (h->quit) break;
        void *snap = h->job_snap;
        uint32_t t = h->job_task;
        uint64_t hash = h->job_hash;
        int src = h->job_src;
        long tick = h->job_tick, sess = h->job_sess;
        h->job_ready = 0;
        h->job_snap = NULL;
        SDL_UnlockMutex(h->mx);

        double t0 = now_s();
        uint8_t *blob = NULL;
        size_t len = 0;
        void *bh = NULL;
        GcbFrameViews views;
        gcb_hle_snapshot_views(snap, &views);
        (void)gcb_hle_build_ex(snap, t, &blob, &len, &bh);   /* releases snap */
        HleFrame *f = blob ? hle_frame_parse(blob, len) : NULL;   /* takes blob */
        set_frame_views(f, &views);
        double ms = (now_s() - t0) * 1000;

        SDL_LockMutex(h->mx);
        h->res_frame = f;
        h->res_blend = bh;
        h->res_ms = ms;
        h->res_hash = hash;
        h->res_src = src;
        h->res_tick = tick;
        h->res_sess = sess;
        h->res_ready = 1;
    }
    SDL_UnlockMutex(h->mx);
    return 0;
}

/* ---- interpolation bookkeeping ---- */

static void built_free(Built *b)
{
    if (b->blend) gcb_hle_blend_free(b->blend);
    hle_frame_release(b->frame);
    memset(b, 0, sizeof *b);
}

/* Keep the last HLE_FRAME_QUEUE built frames; match each against the one before it.
 * Arrival lag: a frame reaches the view only after its build (and, in the web build's worker split, its trip to the page), some ticks
 * after the game ended it; the blend clock runs that much behind, so the time shown lies between two frames the view has instead of
 * past the newest. The lag follows the late frames: it rises at once towards a later arrival and comes back down slowly, so frames that
 * come unevenly (a busy simulation's) still have their successor in hand when the clock reaches them (no hold, then a jump). */
#define ARRIVAL_LAG_RISE 0.5
#define ARRIVAL_LAG_EASE 0.02
/* The lag the draws use moves towards that at most this share of the time between two draws: a change of the lag is the picture running
 * a little slower or faster (at most 10 %), never a jump back or forth of every car on screen */
#define ARRIVAL_LAG_SLEW 0.1
/* the default of HleView.extrapolateTicks: two ticks. The game draws a race's frame every two fields, and now and then (the game and sim
 * threads' order changes) a frame shows its own field's state and the next one three fields later: with frames that come at an even
 * pace, the one after such a gap is due a tick before it can come (measured: 14 holds of about two ticks in 30 s, each followed by a
 * jump of every car, at 50 ms) */
#define VIEW_EXTRAPOLATE_TICKS 2.0
#define VIEW_BLEND_T_MAX 3.0
/* the default of HleView.viewLead: one tick (measured at 50 ms and at 150 ms with 1 % loss: input to screen a tick sooner with no more
 * jitter; at two ticks every frame was carried on and a turn's first tick drawn wrong: 351 car jumps over 2 ft in 30 s) */
#define VIEW_LEAD_TICKS 1.0
#define VIEW_FRAME_TICKS 2.0   /* the ticks between two of a race's frames (the game draws every other field) */   /* game/render/rdl.h RDL_BLEND_T_MAX: the blend's furthest factor */
enum { MATCHED_TO_NEXT = 1, MATCHED_TO_PREVIOUS = 2 };

static int blendable(const Built *p, const Built *b)
{
    return p->blend && b->blend && p->source == 1 && b->source == 1 && b->tick > p->tick && p->session == b->session;
}

static void push(HleView *h, Built b)
{
    if (h->hasLastPresent && b.source == 1) {
        double sample = h->lastPresentTick - (double)b.tick;
        if (sample < 0) sample = 0;
        if (h->nring == 0) h->arrivalLag = h->arrivalLagTarget = sample;
        else h->arrivalLagTarget += (sample > h->arrivalLagTarget ? ARRIVAL_LAG_RISE : ARRIVAL_LAG_EASE) * (sample - h->arrivalLagTarget);
    }
    GcbBootInfo bi;
    gcb_boot_info(&bi);
    if (h->lastBuildField > 0 && (int)bi.field > h->lastBuildField) {
        int d = (int)bi.field - h->lastBuildField;
        h->fieldsPerFrame = d < 1 ? 1 : d > 4 ? 4 : d;
    }
    h->lastBuildField = (int)bi.field;
    if (h->nring == HLE_FRAME_QUEUE) {
        built_free(&h->ring[0]);
        memmove(h->ring, h->ring + 1, sizeof h->ring[0] * (HLE_FRAME_QUEUE - 1));
        memmove(h->ringMatched, h->ringMatched + 1, sizeof h->ringMatched[0] * (HLE_FRAME_QUEUE - 1));
        h->nring--;
    }
    int n = h->nring;
    h->ring[n] = b;
    h->ringMatched[n] = 0;
    memset(&h->blendStats, 0, sizeof h->blendStats);
    /* the pair (n - 1, n) is drawn from the older frame's draw list moved toward the newer one (hle_draw): the older frame matched against
     * the newer */
    if (n > 0) h->ringMatched[n - 1] = 0;
    if (n > 0 && blendable(&h->ring[n - 1], &b)) {
        gcb_hle_blend_match(b.blend, h->ring[n - 1].blend, &h->blendStats);
        h->ringMatched[n - 1] = MATCHED_TO_NEXT;
    }
    h->nring = n + 1;
    /* the newest pair until a draw with a clock picks the one its time lies in (choose_pair) */
    h->pairStartFrame = NULL;
    h->hasCur = 1;
    h->curB = h->ring[n];
    h->hasPrev = n > 0;
    if (n > 0) h->prevB = h->ring[n - 1];
    h->pairMatched = n > 0 && h->ringMatched[n - 1] == MATCHED_TO_NEXT;
}

/* The game time a draw at present tick T shows: T less the frames' arrival lag and one frame interval (the newest frame is reached one
 * game-frame interval after it came). The interval is the race's (VIEW_FRAME_TICKS), not the pair's own: the game's frames are two
 * ticks apart, and now and then three then one (the game and sim threads' order), and a time measured from the pair's newer frame back
 * by the pair's own span jumped two ticks forward at every such pair (measured: every 182 ticks, each car on screen a jump ahead). */
static double shown_time(const HleView *h, double T) { return T - h->arrivalLag - VIEW_FRAME_TICKS + h->viewLead; }

/* The pair of kept frames the time shown lies in: the newest pair once it is past the newest frame, the oldest before the oldest. */
static void choose_pair(HleView *h, double present_tick)
{
    if (h->nring < 2) return;
    double t = shown_time(h, present_tick);
    int i = h->nring - 1;
    while (i > 1 && (double)h->ring[i - 1].tick > t) i--;
    if (h->curB.frame == h->ring[i].frame && h->prevB.frame == h->ring[i - 1].frame) return;
    h->prevB = h->ring[i - 1];
    h->curB = h->ring[i];
    h->hasPrev = h->hasCur = 1;
    h->pairMatched = h->ringMatched[i - 1] == MATCHED_TO_NEXT;
    h->pairStartFrame = NULL;
}

/* the ring index of the frame of built record b, -1 when it has left the ring */
static int ring_index(const HleView *h, const Built *b)
{
    for (int i = 0; i < h->nring; i++) if (h->ring[i].frame == b->frame) return i;
    return -1;
}

/* The look's previous positions (Renderer.swift HLEView.previousPositions): each vertex moves by (the pair's newer pose - its older pose)
 * per game frame, a game frame being fieldsPerFrame 1/60 s. f is the frame drawn: the pair's older one (its draw list moved toward the
 * newer frame, hle_draw), or the newer one as built. NULL: no pair. */
static const uint8_t *previous_positions(HleView *h, const uint8_t *cur, const HleFrame *f)
{
    if (!h->hasPrev || !h->hasCur || !h->prevB.blend || !h->curB.blend) return NULL;
    int fromOlder = f == h->prevB.frame && h->pairMatched;
    if (!fromOlder && f != h->curB.frame) return NULL;
    size_t n = (size_t)f->nverts * HLE_VERTEX_STRIDE;
    if ((size_t)gcb_hle_blend_nverts(fromOlder ? h->prevB.blend : h->curB.blend) * HLE_VERTEX_STRIDE != n || n == 0) return NULL;
    if (h->pairStartFrame != f) {
        GcbBlendStats st;
        memset(&st, 0, sizeof st);
        if (h->pairStartLen < n) { uint8_t *b = realloc(h->pairStart, n); if (!b) return NULL; h->pairStart = b; h->pairStartLen = n; }
        if (fromOlder) {   /* the older frame's vertices at the newer frame's transforms */
            if (gcb_hle_blend_verts(h->curB.blend, h->prevB.blend, 0, h->pairStart, n, &st) < 0) return NULL;
        } else {           /* the newer frame's at the older frame's: its copy matched against the older frame, unless a later frame took it */
            int i = ring_index(h, &h->curB);
            if (i < 0 || h->ringMatched[i] == MATCHED_TO_NEXT || !blendable(&h->prevB, &h->curB)) return NULL;
            if (h->ringMatched[i] != MATCHED_TO_PREVIOUS) { gcb_hle_blend_match(h->prevB.blend, h->curB.blend, &st); h->ringMatched[i] = MATCHED_TO_PREVIOUS; }
            if (gcb_hle_blend_verts(h->prevB.blend, h->curB.blend, 0, h->pairStart, n, &st) < 0) return NULL;
        }
        h->pairStartFrame = f;
    }
    if (h->prevVertsLen < n) { uint8_t *b = realloc(h->prevVerts, n); if (!b) return NULL; h->prevVerts = b; h->prevVertsLen = n; }
    memcpy(h->prevVerts, cur, n);
    float step = 1.0f / (float)(h->fieldsPerFrame > 0 ? h->fieldsPerFrame : 2);
    const uint8_t *older = fromOlder ? f->verts : h->pairStart, *newer = fromOlder ? h->pairStart : f->verts;
    for (int v = 0; v < f->nverts; v++) {
        float o[4], a[4], b[4];
        size_t at = (size_t)v * HLE_VERTEX_STRIDE;
        memcpy(o, h->prevVerts + at, sizeof o); memcpy(a, older + at, sizeof a); memcpy(b, newer + at, sizeof b);
        for (int k = 0; k < 4; k++) o[k] -= (b[k] - a[k]) * step;
        memcpy(h->prevVerts + at, o, sizeof o);
    }
    return h->prevVerts;
}

/* the look with high quality: RUSH_LOOK=1/0 (default on) */
static int look_enabled(void)
{
    const char *e = getenv("RUSH_LOOK");
    return !(e && strcmp(e, "0") == 0);
}

/* Blend factor for present time T (gcb ticks + accumulator fraction): the time shown (shown_time) between the pair's frames.
 * Returns -1 for "no blend" (Swift nil). */
static double factor_at(const HleView *h, int hasT, double T)
{
    if (!h->interpEnabled || !hasT || !h->hasPrev || !h->hasCur) return -1;
    const Built *p = &h->prevB, *c = &h->curB;
    if (!p->blend || !c->blend || p->source != 1 || c->source != 1 || c->tick <= p->tick || p->session != c->session) return -1;
    double k = (shown_time(h, T) - (double)p->tick) / (double)(c->tick - p->tick);
    double most = 1 + h->extrapolateTicks / (double)(c->tick - p->tick);   /* past 1: the newer frame ahead of its time (hle_draw) */
    if (most > VIEW_BLEND_T_MAX) most = VIEW_BLEND_T_MAX;
    if (k < 0) k = 0;
    if (k > most) k = most;
    return k;
}

/* ---- high quality ---- */

/* the web page's choice (web_set_high_quality); -1 = none. A host static: left out of every snapshot and hash
 * (web/tools/host_statics.py), so peers may differ. */
static int g_high_quality_choice = -1;

void hle_set_high_quality_choice(int on) { g_high_quality_choice = on < 0 ? -1 : on != 0; }

/* the page's choice, else RUSH_HQ=1/0 (desktop only: the web environment is the same on every peer), else on with a texture pack */
int hle_high_quality_default(void)
{
    if (g_high_quality_choice >= 0) return g_high_quality_choice;
#ifndef __EMSCRIPTEN__
    const char *e = getenv("RUSH_HQ");
    if (e && *e) return strcmp(e, "1") == 0;
#endif
    return remaster_pack_dir() != NULL;
}

void hle_set_high_quality(HleView *h, int on)
{
    if (!h) return;
    on = on != 0;
    h->rhle.config.highQuality = on;
    hle_tex_set_high_quality(&h->rhle.textures, on);
    gcb_set_view_detail(on);
}

int hle_high_quality(const HleView *h) { return h ? h->rhle.config.highQuality : 0; }

int hle_target_begin_view(HleView *h, int width, int height) { return h ? hle_target_begin(&h->rhle, width, height) : 0; }
void hle_target_end_view(HleView *h, int width, int height) { if (h) hle_target_end(&h->rhle, width, height); }

/* ---- public API ---- */

HleView *hle_create(void)
{
    HleView *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    if (hle_renderer_init(&h->rhle, res_dir(), remaster_pack_dir()) != 0) { hle_renderer_free(&h->rhle); free(h); return NULL; }
    h->rhle.paintIndex = gcb_paint_index;   /* a call's paint colours -> the N64 paint indices (reads the paint table only) */
    if (remaster_pack_dir())
        fprintf(stderr, "[pack] %s: %d models\n", remaster_pack_dir(), h->rhle.models.packCount);
    const char *e = getenv("RUSH_HLE_INTERP");
    h->interpEnabled = !(e && strcmp(e, "0") == 0);
    /* the newest frame drawn up to this many ticks ahead of its time while the next one is late: its transforms carried on along the
     * last pair's motion, the picture moving on instead of holding still and then jumping (VIEW_EXTRAPOLATE_TICKS; RUSH_VIEW_EXTRAPOLATE=0: held) */
    e = getenv("RUSH_VIEW_EXTRAPOLATE");
    h->extrapolateTicks = e && *e ? atof(e) : VIEW_EXTRAPOLATE_TICKS;
    if (!(h->extrapolateTicks >= 0)) h->extrapolateTicks = 0;
    /* the time shown up to this much ahead of what the frames in hand cover: the newest frame carried on (the extrapolation above) for
     * part of every frame interval, the picture that much nearer the present (VIEW_LEAD_TICKS; RUSH_VIEW_LEAD=N) */
    e = getenv("RUSH_VIEW_LEAD");
    h->viewLead = e && *e ? atof(e) : VIEW_LEAD_TICKS;
    if (!(h->viewLead >= 0)) h->viewLead = 0;
    if (h->viewLead > h->extrapolateTicks) h->viewLead = h->extrapolateTicks;
    e = getenv("RUSH_HLE_TRACE");
    h->traceInterp = e && strcmp(e, "interp") == 0;
    h->trace1 = e && strcmp(e, "1") == 0;
    h->lastProbe = -1000;
    h->lastFactor = 1;
    hle_set_high_quality(h, hle_high_quality_default());
#ifdef __EMSCRIPTEN__
    /* the web build has one thread: every frame is built where the game starts its gfx task, in one pass (no recording pass, probe and
     * later build of the recorded pages); hle_latch takes the newest built frame and hle_update installs it, as in fixed-step runs */
    h->syncBuild = 1;
    h->buildOnRecord = 1;
    gcb_hle_set_build_on_record(1);
    return h;
#endif
    h->mx = SDL_CreateMutex();
    h->cv = SDL_CreateCond();
    h->thread = (h->mx && h->cv) ? SDL_CreateThread(worker_main, "rush.hle", h) : NULL;
    if (!h->thread) {
        fprintf(stderr, "[hle] worker thread failed: %s\n", SDL_GetError());
        if (h->cv) SDL_DestroyCond(h->cv);
        if (h->mx) SDL_DestroyMutex(h->mx);
        hle_renderer_free(&h->rhle);
        free(h);
        return NULL;
    }
    return h;
}

void hle_destroy(HleView *h)
{
    if (!h) return;
    if (h->thread) {
        SDL_LockMutex(h->mx);
        h->quit = 1;
        SDL_CondSignal(h->cv);
        SDL_UnlockMutex(h->mx);
        SDL_WaitThread(h->thread, NULL);   /* a running build finishes first */
    }
    if (h->job_snap) gcb_hle_snapshot_free(h->job_snap);   /* a snapshot that was never handed to a build */
    if (h->hasLatched && h->latchedSnap) gcb_hle_snapshot_free(h->latchedSnap);
    if (h->hasLatched && h->latchedBlob) { gcb_hle_free(h->latchedBlob); if (h->latchedBlend) gcb_hle_blend_free(h->latchedBlend); }
    if (h->res_ready) {
        hle_frame_release(h->res_frame);
        if (h->res_blend) gcb_hle_blend_free(h->res_blend);
    }
    if (h->cv) SDL_DestroyCond(h->cv);
    if (h->mx) SDL_DestroyMutex(h->mx);
    for (int i = 0; i < h->nring; i++) built_free(&h->ring[i]);
    hle_frame_release(h->frame);
    free(h->vbuf);
    free(h->pairStart);
    free(h->prevVerts);
    hle_look_free(h->look);
    hle_renderer_free(&h->rhle);
    free(h);
}

static void install(HleView *h, HleFrame *f, void *bh, long tick, int src, long sess);

/* Swift: the DispatchQueue.main.async block after a background build. */
static void take_result(HleView *h)
{
    if (!h->thread) return;   /* no worker (the web build): nothing is built off the caller's thread */
    SDL_LockMutex(h->mx);
    if (!h->res_ready) { SDL_UnlockMutex(h->mx); return; }
    HleFrame *f = h->res_frame;
    void *bh = h->res_blend;
    double ms = h->res_ms;
    uint64_t hash = h->res_hash;
    int src = h->res_src;
    long tick = h->res_tick, sess = h->res_sess;
    h->res_ready = 0;
    h->res_frame = NULL;
    h->res_blend = NULL;
    SDL_UnlockMutex(h->mx);

    h->buildMs = ms;
    install(h, f, bh, tick, src, sess);
    h->shownHash = hash;
    h->building = 0;
}

/* a built frame (or a failed build) becomes the frame shown: the main-thread part of a build */
static void install(HleView *h, HleFrame *f, void *bh, long tick, int src, long sess)
{
    if (f) {
        hle_frame_release(h->frame);
        h->frame = f;                 /* the reference the build handed over */
        h->builds++;
        hle_frame_retain(f);          /* + the Built's */
        Built b = { f, bh, tick, src, sess };
        push(h, b);
        /* dev: RUSH_HLE_DUMP=out.png also renders the frame offscreen (RHLERenderer.render) */
        const char *dump = getenv("RUSH_HLE_DUMP");
        if (dump && *dump) {
            uint8_t *px = hle_renderer_render(&h->rhle, f, 640, 476);
            if (px) {
                /* RHLEImage.writePNG writes noneSkipLast: alpha ignored -> opaque */
                for (size_t i = 3; i < (size_t)640 * 476 * 4; i += 4) px[i] = 255;
                png_write(dump, 640, 476, px);
                int lim = f->ntex < 50 ? f->ntex : 50, nz = 0;
                for (int i = 0; i < lim; i++) { uint32_t nb = 0; if (hle_frame_pixels(f, i, &nb) && nb > 0) nz++; }
                fprintf(stderr, "[hle] offscreen dump %s; textures %d, first-50 with pixels %d\n", dump, f->ntex, nz);
                free(px);
            }
        }
    } else if (bh) gcb_hle_blend_free(bh);
}

static void latch_built(HleView *h)
{
    uint8_t *blob = NULL;
    size_t len = 0;
    void *bh = NULL;
    uint32_t task = h->task;
    GcbFrameViews views;
    memset(&views, 0, sizeof views);
    int draws = gcb_hle_take_built_views(&blob, &len, &bh, &task, &views);
    if (!blob) return;   /* no gfx task started since the last latch: the frame shown stays */
    if (draws <= 0) { gcb_hle_free(blob); if (bh) gcb_hle_blend_free(bh); return; }
    h->draws = draws;
    h->task = task;
    h->source = 3;
    h->latchedBlob = blob;
    h->latchedLen = len;
    h->latchedBlend = bh;
    h->latchedTask = task;
    /* a frame built in an online match carries its tick: it is a frame with a clock (source 1, as the Mac app's live builds), so the
     * draw interpolates between the last two (factor_at) when the page passes its present tick to hle_draw */
    long tick = gcb_hle_built_tick();
    h->latchedSource = tick >= 0 ? 1 : 3;
    h->latchedTick = tick >= 0 ? tick : 0;
    h->latchedViews = views;
    h->hasLatched = 1;
}

void hle_latch(HleView *h)
{
    if (!h) return;
    h->syncBuild = 1;
    if (h->hasLatched) {
        if (h->latchedSnap) gcb_hle_snapshot_free(h->latchedSnap);
        if (h->latchedBlob) { gcb_hle_free(h->latchedBlob); if (h->latchedBlend) gcb_hle_blend_free(h->latchedBlend); }
        h->hasLatched = 0;
        h->latchedSnap = NULL;
        h->latchedBlob = NULL;
        h->latchedBlend = NULL;
    }
    if (h->buildOnRecord) { latch_built(h); return; }
    uint64_t hv = 0;
    uint32_t task = h->task;
    int src = h->source;
    h->draws = gcb_hle_probe(&hv, &task, &src);
    h->task = task;
    h->source = src;
    h->hash = hv;
    if (!(h->draws > 0 && hv != h->shownHash)) return;
    h->latchedSnap = gcb_hle_snapshot();
    h->latchedTask = task;
    h->latchedHash = hv;
    h->latchedSource = src;
    h->hasLatched = 1;
}

static void build_latched(HleView *h)
{
    if (!h->hasLatched) return;
    h->hasLatched = 0;
    if (h->latchedBlob) {   /* built at the gfx task's start (buildOnRecord) */
        HleFrame *f = hle_frame_parse(h->latchedBlob, h->latchedLen);   /* takes the blob */
        set_frame_views(f, &h->latchedViews);
        void *bh = h->latchedBlend;
        h->latchedBlob = NULL;
        h->latchedBlend = NULL;
        h->buildMs = 0;
        install(h, f, bh, h->latchedTick, h->latchedSource, 0);
        return;
    }
    void *snap = h->latchedSnap;
    h->latchedSnap = NULL;
    double t0 = now_s();
    uint8_t *blob = NULL;
    size_t len = 0;
    void *bh = NULL;
    GcbFrameViews views;
    gcb_hle_snapshot_views(snap, &views);
    (void)gcb_hle_build_ex(snap, h->latchedTask, &blob, &len, &bh);   /* releases snap */
    HleFrame *f = blob ? hle_frame_parse(blob, len) : NULL;            /* takes blob */
    set_frame_views(f, &views);
    h->buildMs = (now_s() - t0) * 1000;
    install(h, f, bh, 0, h->latchedSource, 0);
    h->shownHash = h->latchedHash;
}

void hle_update(HleView *h, int frame_no)
{
    if (!h) return;
    h->rhle.forest.frameNumber = frame_no;   /* the model trees' clock: every refresh, in a race or not (the attract demo draws without the look) */
    take_result(h);
    if (h->syncBuild) { build_latched(h); return; }
    if (h->building) return;
    const int every = 1;   /* the boot path: probe at every display frame (a new game frame about every 2 fields) */
    if (frame_no - h->lastProbe >= every) {
        h->lastProbe = frame_no;
        uint64_t hv = 0;
        /* Swift passes &task / &source straight through: they keep their old
         * values when the probe returns early (gcb leaves them untouched) */
        uint32_t task = h->task;
        int src = h->source;
        h->draws = gcb_hle_probe(&hv, &task, &src);
        h->task = task;
        h->source = src;
        h->hash = hv;
        if (h->trace1)
            fprintf(stderr, "[hle] frame %d probe: task %08X src %d draws %d hash %016llx\n", frame_no, (unsigned)h->task,
                    h->source, h->draws, (unsigned long long)hv);
    }
    if (!(h->draws > 0 && h->hash != h->shownHash)) return;
    void *snap = gcb_hle_snapshot();
    if (!snap) return;   /* out of memory: try again next frame (the Swift would crash in the build) */
    h->building = 1;
    SDL_LockMutex(h->mx);
    h->job_snap = snap;
    h->job_task = h->task;
    h->job_hash = h->hash;
    h->job_src = h->source;
    h->job_tick = 0;   /* no live-build clock: the boot path has no draw-time interpolation pairs */
    h->job_sess = 0;
    h->job_ready = 1;
    SDL_CondSignal(h->cv);
    SDL_UnlockMutex(h->mx);
}

/* The track's paths for the model trees (gcb_track_path: the minimap's route, then the AI's route lists; RHLEForest.setTrackPaths). */
static void set_track_paths(HleView *h, int raceTrack)
{
    static float xz[5][2 * 4096];
    const float *paths[5];
    int counts[5];
    for (int k = 0; k < 5; k++) { counts[k] = raceTrack ? gcb_track_path(k, xz[k], 4096) : 0; paths[k] = xz[k]; }
    hle_forest_set_track_paths(&h->rhle.forest, paths, counts, 5);
}


void hle_draw(HleView *h, int width, int height, int has_tick, double present_tick)
{
    if (!h || !h->frame) return;
    if (has_tick) {
        if (h->hasLastPresent) {
            double room = ARRIVAL_LAG_SLEW * fabs(present_tick - h->lastPresentTick), d = h->arrivalLagTarget - h->arrivalLag;
            h->arrivalLag += d > room ? room : d < -room ? -room : d;
        }
        h->lastPresentTick = present_tick;
        h->hasLastPresent = 1;
    }
    if (has_tick && h->interpEnabled) choose_pair(h, present_tick);
    HleFrame *f = h->hasCur && h->curB.frame ? h->curB.frame : h->frame;   /* the newer frame of the pair the time shown lies in (the older one,
                                                                              moved toward it, while the draw blends: below) */
    h->rhle.config.aspect = (float)width / (float)(height > 1 ? height : 1);   /* widescreen: 3D widened, 2D 4:3 centred */
    /* high quality, in a race (its first frame, racing; the pause menu included): the widescreen race layout (HUD at the edges,
     * split-screen views widened, hle_widescreen.c); the x clip of the next build covers its widest view */
    uint32_t state = gcb_game_state();
    h->rhle.config.raceLayout = h->rhle.config.highQuality && (state == 0x00200000u || state == 0x00400000u);
    /* elsewhere, with high quality: the front end's background across the sides of a wide target, blurred (hle_backdrop.c) */
    h->rhle.config.backdrop = h->rhle.config.highQuality && !h->rhle.config.raceLayout;
    float clipAspect = 4.0f / 3.0f * (h->rhle.config.raceLayout ? h->rhle.layoutViewWidening : 1);
    gcb_hle_set_aspect(clipAspect > h->rhle.config.aspect ? clipAspect : h->rhle.config.aspect);   /* game/render host view (x clip) */
    memset(&h->rhle.stats, 0, sizeof h->rhle.stats);
    const uint8_t *verts = NULL;
    h->lastFactor = 1;
    h->rhle.forest.nshownEyes = 0;
    double k = factor_at(h, has_tick, present_tick);
    /* Between the two frames of the pair the older frame's draw list is drawn, its vertices moved toward the newer frame's transforms
     * (factor k). Each frame's list holds what the game drew for its own camera: the newer frame's, drawn from a camera up to a frame behind
     * it, left out the road just behind its camera, which the earlier camera still sees at the bottom of the screen (a flat area of the
     * clear colour with the next road polygon's edge on top, on 1 % of the blended frames of a solo online room on Track 3, 0 % of the frames
     * as built). Moving forward from the older frame shows less near the camera, and what it lacks is at the far end and the edges. */
    if (k >= 0 && k < 1 && h->pairMatched && h->prevB.frame) {
        f = h->prevB.frame;
        size_t n = (size_t)gcb_hle_blend_nverts(h->prevB.blend) * HLE_VERTEX_STRIDE;
        if (h->vbufLen != n) {
            uint8_t *nb = realloc(h->vbuf, n ? n : 1);
            if (nb) { h->vbuf = nb; h->vbufLen = n; }
        }
        if (h->vbuf && h->vbufLen == n) {
            GcbBlendStats st;
            memset(&st, 0, sizeof st);
            int rc = gcb_hle_blend_verts(h->curB.blend, h->prevB.blend, (float)(1 - k), h->vbuf, n, &st);
            if (rc >= 0) { verts = h->vbuf; h->lastFactor = k; h->blendStats.verts_blended = st.verts_blended; }
            /* the views' eyes where the blended matrices put them (the model trees' place in the game's world) */
            const HleFrame *nf = h->curB.frame;
            if (rc >= 0 && nf && nf->nviewEyes == f->nviewEyes && nf->mirrored == f->mirrored) {
                for (int v = 0; v < f->nviewEyes; v++)
                    for (int c = 0; c < 3; c++) h->rhle.forest.shownEyes[v][c] = f->viewEyes[v][c] + (nf->viewEyes[v][c] - f->viewEyes[v][c]) * (float)k;
                h->rhle.forest.nshownEyes = f->nviewEyes;
            }
            /* Swift: RHLERenderer.encode uses the replacement only when its size matches the frame's */
            if (verts && n != (size_t)f->nverts * HLE_VERTEX_STRIDE) verts = NULL;
        }
        if (!verts) f = h->curB.frame;   /* no blend after all: the newer frame as built */
    } else if (k > 1 && h->prevB.frame && h->curB.frame) {
        /* Past the newest frame (the next one is late): the newest frame's own draw list, its transforms carried on past it along the
         * pair's motion (its copy matched against the frame before it, as previous_positions matches it; a newer frame takes the copy
         * back when it comes). */
        f = h->curB.frame;
        int i = ring_index(h, &h->curB);
        size_t n = (size_t)gcb_hle_blend_nverts(h->curB.blend) * HLE_VERTEX_STRIDE;
        if (i >= 0 && h->ringMatched[i] != MATCHED_TO_NEXT && blendable(&h->prevB, &h->curB) && n == (size_t)f->nverts * HLE_VERTEX_STRIDE && n) {
            GcbBlendStats st;
            memset(&st, 0, sizeof st);
            if (h->ringMatched[i] != MATCHED_TO_PREVIOUS) { gcb_hle_blend_match(h->prevB.blend, h->curB.blend, &st); h->ringMatched[i] = MATCHED_TO_PREVIOUS; }
            if (h->vbufLen != n) {
                uint8_t *nb = realloc(h->vbuf, n);
                if (nb) { h->vbuf = nb; h->vbufLen = n; }
            }
            if (h->vbuf && h->vbufLen == n && gcb_hle_blend_verts(h->prevB.blend, h->curB.blend, (float)k, h->vbuf, n, &st) >= 0) {
                verts = h->vbuf;
                h->lastFactor = k;
                h->blendStats.verts_blended = st.verts_blended;
                const HleFrame *of = h->prevB.frame;
                if (of->nviewEyes == f->nviewEyes && of->mirrored == f->mirrored) {
                    for (int v = 0; v < f->nviewEyes; v++)
                        for (int c = 0; c < 3; c++) h->rhle.forest.shownEyes[v][c] = of->viewEyes[v][c] + (f->viewEyes[v][c] - of->viewEyes[v][c]) * (float)k;
                    h->rhle.forest.nshownEyes = f->nviewEyes;
                }
            }
        }
    }
    if (h->traceInterp) {
        h->encodes++;
        if (verts) h->blendedEncodes++;
        if (h->encodes % 120 == 0) {
            const GcbBlendStats *b = &h->blendStats;
            fprintf(stderr, "[hle] interp: %d of the last 120 refreshes blended; arrival lag %.2f ticks; last f=%.2f, %u/%u vertices, states %u (id %u near %u slot %u new %u snap %u)\n",
                    h->blendedEncodes, h->arrivalLag, h->lastFactor, b->verts_blended, b->verts, b->xforms, b->by_identity,
                    b->by_nearest, b->by_slot, b->unmatched, b->snapped);
            h->blendedEncodes = 0;
        }
    }
    hle_env_update(&h->rhle, f, verts, 1);   /* car reflections (high quality): one face of the environment per refresh */
    /* the look (high quality, in a race): the 3D view in its own passes, then the HUD; the FOV kick and shake need a wider clip */
    GcbViewLook track;
    gcb_view_look(&track);
    set_track_paths(h, track.venue < 6);   /* the model trees keep off a race track's paths (venues 0-5; an arena keeps every tree), in a race or not */
    int lookOn = h->rhle.config.raceLayout && look_enabled();
    gcb_hle_set_view_margin(lookOn ? hle_look_view_margin() : 1);
    if (lookOn && !h->look && !h->lookFailed) { h->look = hle_look_new(&h->rhle); h->lookFailed = h->look == NULL; }
    if (lookOn && h->look) {
        HleLookInputs in;
        memset(&in, 0, sizeof in);
        GcbViewLook info;
        gcb_view_look(&info);
        in.venue = info.venue; in.speed = info.speed; in.boosting = info.boost_pad != 0;
        uint64_t t = SDL_GetPerformanceCounter();
        in.refreshInterval = h->syncBuild || !h->lastRefreshTicks ? 1.0 / 60 : (double)(t - h->lastRefreshTicks) / (double)SDL_GetPerformanceFrequency();
        h->lastRefreshTicks = t;
        in.shownFields = 1;
        if (h->hasLastShown)
            in.shownFields = (float)((double)(h->builds - h->lastShownBuilds) + (h->lastFactor - h->lastShownFactor)) * (float)(h->fieldsPerFrame > 0 ? h->fieldsPerFrame : 2);
        h->hasLastShown = 1; h->lastShownBuilds = h->builds; h->lastShownFactor = h->lastFactor;
        const uint8_t *prev = previous_positions(h, verts ? verts : f->verts, f);
        if (hle_look_draw(h->look, &h->rhle, f, verts, prev, width, height, &in)) { h->lastStats = h->rhle.stats; return; }
    }
    hle_renderer_encode(&h->rhle, f, width, height, verts);
    h->lastStats = h->rhle.stats;
}

void hle_set_interp(HleView *h, int on) { if (h) h->interpEnabled = on != 0; }

void hle_car_bodies(const HleView *h, int out[2])
{
    out[0] = h ? h->lastStats.carBodies : 0;
    out[1] = h ? h->lastStats.carBodiesDrawn : 0;
}
int hle_write_shown_frame(const HleView *h, const char *path)
{
    if (!h || !h->frame || !h->frame->blob) return -1;
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fwrite(h->frame->blob, 1, h->frame->len, f) == h->frame->len;
    return fclose(f) == 0 && ok ? 0 : -1;
}
int  hle_interp(const HleView *h) { return h ? h->interpEnabled : 0; }
double hle_last_factor(const HleView *h) { return h ? h->lastFactor : 1; }
void hle_frame_clock(const HleView *h, double out[4])
{
    out[0] = h && h->hasCur ? (double)h->curB.tick : -1;
    out[1] = h && h->hasPrev ? (double)h->prevB.tick : -1;
    out[2] = h ? h->lastFactor : 1;
    out[3] = h ? (double)h->builds : 0;
}

const char *hle_label(HleView *h)
{
    if (!h) return "HLE: renderer unavailable";
    if (!h->frame) return h->draws > 0 ? "HLE: building frame from the game DL (texture decode)..." : "HLE: no gfx task started yet";
    const char *src = "BOOT: the frame the game's own scheduler started (boot_run)";
    char ip[200];
    const GcbBlendStats *b = &h->blendStats;
    if (h->interpEnabled)
        snprintf(ip, sizeof ip, "  interp f=%.2f (states %u: id %u slot %u new %u snap %u 2d %u)", h->lastFactor, b->xforms,
                 b->by_identity, b->by_slot, b->unmatched, b->snapped, b->screen2d);
    else
        snprintf(ip, sizeof ip, "  interp off");
    snprintf(h->label, sizeof h->label, "HLE: task %08X, %d draws, %d tris, %d tex (%d from resources), %d builds (%.0f ms) - %s%s",
             (unsigned)h->task, h->draws, h->lastStats.triangles, h->lastStats.texturesBound, h->lastStats.texturesSubstituted,
             h->builds, h->buildMs, src, ip);
    return h->label;
}
