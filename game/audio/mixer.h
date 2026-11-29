/*
 * mixer.h — high-level MusyX v1 mixer API.
 *
 * Replaces the RSP audio microcode stage (task type 2) with
 * a host synthesiser: it reads the voice state the CPU-side MusyX engine
 * wrote for one audio task (the AudioBlocks of native/types.h that the engine hands to
 * audio_task_hand_off) and synthesises directly at the host output
 * rate (e.g. 48 kHz): ADPCM decode of the sample-cache bytes each voice points
 * at (pieces), resample at the voice pitch with a windowed-sinc interpolator,
 * apply the four per-voice envelope ramps (left, right and the two effect
 * sends) and mix. No RSP command list or DMEM layout is reproduced.
 *
 * The sample bytes are the cache lines the engine streamed from resource 9
 * (samp), the codebooks are the engine's codebook-cache copies; they are read
 * through gc_mixer_sample_bytes. Nothing ROM-derived is compiled in.
 *
 * ROM: none (C helper)
 */
#ifndef GAMECORE_AUDIO_MIXER_H
#define GAMECORE_AUDIO_MIXER_H

#include "../core/core.h"
typedef struct AudioBlock AudioBlock;   /* native/types.h */

#ifdef __cplusplus
extern "C" {
#endif

/* N64 DAC rate Rush programs (dacrate 2207, NTSC clock 48681812 / 2208). */
#define GC_MIXER_N64_RATE      22047.0
#define GC_MIXER_SUBFRAME      192          /* DAC frames per SFD block */

enum {
    GC_MIX_INTERP_CUBIC = 0,   /* 4-point cubic (closest to the RSP's 4-tap kernel) */
    GC_MIX_INTERP_SINC  = 1,   /* 16-tap Kaiser-windowed sinc, band-limited (default) */
};

typedef struct {
    double out_rate;       /* host rate; 0 = exactly 192 frames per SFD (N64 rate) */
    int    interp;         /* GC_MIX_INTERP_* */
    double phase;          /* output-time carry between SFDs, in output frames */
    float  gain;           /* master gain applied to the float output (1.0 = N64 level) */
    int    effects;        /* 1 = model the effect sends (cc0 surround feed); 0 = dry */
    float  cc0_carry[GC_MIXER_SUBFRAME];   /* previous subframe's cc0 send (N64 rate) */
    double base[4];        /* release offsets {L, R, cc0, e50} (see mixer.c) */
    double base_prev[2];   /* L/R offset of the previous subframe (48 kHz ramp) */
    float  last[32][4];    /* last mixed value of each voice slot, per mix */
    s16    tail[32][512];  /* per slot: samples traversed in the previous subframe */
    int    ntail[32];      /*   (history for the interpolator across subframes) */
    unsigned fx_seen;      /* SFDs with a delay-effect pointer (not modelled) */
    int    voices_last;    /* voices mixed in the last SFD (diagnostics) */
} GcMixer;

void gc_mixer_init(GcMixer* m, double out_rate, int interp);

/* The host pointer of `n` bytes of sample data at the N64 physical address `phys` (ADPCM blocks and codebooks, as the engine's tables hold them).
 * Set before the first block is rendered (audio_out.c sets it for the game). */
extern const u8* (*gc_mixer_sample_bytes)(u32 phys, u32 n);

/* Render one block (an AudioBlock of the engine). Writes interleaved float L,R frames (full scale = 1.0) to `out` and
 * returns the frame count (192 at out_rate 0; ~418/419 at 48 kHz). `cap` is
 * the capacity of `out` in frames. */
int gc_mixer_render_block(GcMixer* m, const AudioBlock* blk, float* out, int cap);

/* Render a whole audio task: `nblocks` blocks from `blocks`. Returns frames written. */
int gc_mixer_render_task(GcMixer* m, const AudioBlock* blocks, u32 nblocks, float* out, int cap);

/* reports the mixer's statics (resampler table, scratch) to `region`: view state, left out of rollback snapshots */
void gc_mixer_view_regions(void (*region)(void* user, const void* p, size_t n), void* user);

#ifdef __cplusplus
}
#endif
#endif
