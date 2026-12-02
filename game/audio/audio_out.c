/*
 * audio_out — ring buffer between the MusyX mixer and the host audio callback.
 *
 * Implements audio_out.h. gc_audio_submit_task renders one audio task into a
 * scratch buffer with the mixer and copies as many frames as fit into a
 * lock-free single-producer / single-consumer ring of 32768 stereo float frames
 * (about 0.68 s at 48 kHz); frames that do not fit are counted as dropped.
 * gc_audio_render copies the available frames to the host buffer, zero-fills
 * the rest and counts it as an underrun.
 *
 * ROM: none (C helper)
 */
#include "../native/platform.h"
#include "../native/layout.h"
#include "../native/gbi.h"
#include "mixer.h"
#include <stdatomic.h>

#define RING_FRAMES 32768u            /* power of two; ~0.68 s at 48 kHz */

static GcMixer g_mix;
static float g_ring[RING_FRAMES * 2];
static _Atomic unsigned g_wr, g_rd;   /* frame counters (wrap naturally) */
static _Atomic unsigned g_under, g_drop;
static float g_scratch[2 * 8192];

void gc_audio_init(double out_rate, int interp)
{
    gc_mixer_init(&g_mix, out_rate, interp);
    atomic_store(&g_wr, 0u);
    atomic_store(&g_rd, 0u);
    atomic_store(&g_under, 0u);
    atomic_store(&g_drop, 0u);
}

void gc_audio_set_gain(float g) { g_mix.gain = g; }
void gc_audio_set_interp(int interp) { g_mix.interp = interp; }

int gc_audio_submit_task(const AudioBlock* blocks, u32 nblocks)
{
    int n = gc_mixer_render_task(&g_mix, blocks, nblocks, g_scratch, 8192), i;
    unsigned wr = atomic_load_explicit(&g_wr, memory_order_relaxed);
    unsigned rd = atomic_load_explicit(&g_rd, memory_order_acquire);
    unsigned room = RING_FRAMES - (wr - rd);
    int q = n <= (int)room ? n : (int)room;
    for (i = 0; i < q; i++) {
        unsigned k = (wr + (unsigned)i) & (RING_FRAMES - 1);
        g_ring[2 * k] = g_scratch[2 * i];
        g_ring[2 * k + 1] = g_scratch[2 * i + 1];
    }
    atomic_store_explicit(&g_wr, wr + (unsigned)q, memory_order_release);
    if (q < n) atomic_fetch_add(&g_drop, (unsigned)(n - q));
    return q;
}

int gc_audio_render(float* out, int frames)
{
    unsigned rd = atomic_load_explicit(&g_rd, memory_order_relaxed);
    unsigned wr = atomic_load_explicit(&g_wr, memory_order_acquire);
    unsigned avail = wr - rd;
    int n = frames <= (int)avail ? frames : (int)avail, i;
    for (i = 0; i < n; i++) {
        unsigned k = (rd + (unsigned)i) & (RING_FRAMES - 1);
        out[2 * i] = g_ring[2 * k];
        out[2 * i + 1] = g_ring[2 * k + 1];
    }
    if (n < frames) {
        memset(out + 2 * n, 0, (size_t)(frames - n) * 2 * sizeof(float));
        atomic_fetch_add(&g_under, (unsigned)(frames - n));
    }
    atomic_store_explicit(&g_rd, rd + (unsigned)n, memory_order_release);
    return n;
}

int gc_audio_buffered(void)
{
    return (int)(atomic_load(&g_wr) - atomic_load(&g_rd));
}

unsigned gc_audio_underruns(void) { return atomic_load(&g_under); }
unsigned gc_audio_dropped(void) { return atomic_load(&g_drop); }

/* the sample bytes of the engine's caches: the bytes a command word names (the physical address of the RSP's DMA, in the kernel segment) */
#define RSP_KSEG0 (1u << 31)
static const u8* sample_host_bytes(u32 phys, u32 n)
{
    (void)n;
    return (const u8*)gfx_object_at(RSP_KSEG0 | phys);
}

static void audio_sink(const AudioTask* task, void* ud)
{
    (void)ud;
    gc_audio_submit_task(task->commands, task->blocks);
}

void gc_audio_attach(void)
{
    gc_mixer_sample_bytes = sample_host_bytes;
    audio_set_sink(audio_sink, NULL);
}

/* The output side is per-machine view state (the mixer's voices, the ring and its counters, the scratch): a rollback snapshot leaves it
 * out and a restore leaves it alone, so a rollback never replays or rewinds sound that already played. */
void gc_audio_view_regions(void (*region)(void* user, const void* p, size_t n), void* user)
{
    region(user, &g_mix, sizeof g_mix);
    region(user, g_ring, sizeof g_ring);
    region(user, (const void*)&g_wr, sizeof g_wr);
    region(user, (const void*)&g_rd, sizeof g_rd);
    region(user, (const void*)&g_under, sizeof g_under);
    region(user, (const void*)&g_drop, sizeof g_drop);
    region(user, g_scratch, sizeof g_scratch);
    gc_mixer_view_regions(region, user);
}
