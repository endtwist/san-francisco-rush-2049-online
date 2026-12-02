/*
 * audio_out — host audio output bridge.
 *
 * Producer (game thread): the platform layer calls gc_audio_submit_task() at
 * the point where the game hands a MusyX audio task to the platform layer
 * (audio_task_hand_off, through the sink gc_audio_attach registers). The task's
 * AudioBlocks are synthesised by the high-level mixer (mixer.h) into a
 * lock-free single-producer / single-consumer ring of float stereo frames.
 *
 * Consumer (real-time audio thread): the host's audio callback (CoreAudio)
 * calls gc_audio_render() to pull interleaved float L,R frames. Underruns are
 * filled with silence. No locks, no allocation on the consumer side.
 *
 * ROM: none (C helper)
 */
#ifndef GAMECORE_AUDIO_AUDIO_OUT_H
#define GAMECORE_AUDIO_AUDIO_OUT_H

#include "../core/core.h"
typedef struct AudioBlock AudioBlock;   /* native/types.h */

#ifdef __cplusplus
extern "C" {
#endif

/* (Re)initialise for a host output rate (e.g. 48000). interp: GC_MIX_INTERP_*.
 * Must not race with gc_audio_render (call before starting the host stream). */
void gc_audio_init(double out_rate, int interp);

/* The resampler (GC_MIX_INTERP_*) from the next task on, the mixer's state kept: a slow machine trades the windowed sinc for the 4-point
 * cubic (a sixth of the work per voice and sample) without a click. */
void gc_audio_set_interp(int interp);

/* Game thread: synthesise one audio task from its AudioBlocks (the commands and their number of the platform layer's AudioTask).
 * Returns frames queued (frames dropped if the ring is full are not counted). */
int gc_audio_submit_task(const AudioBlock* blocks, u32 nblocks);

/* Registers the mixer as the sink of audio_task_hand_off and as the reader of sample bytes (the state's address map). */
void gc_audio_attach(void);

/* Reports every static of the output side (mixer voices, ring, counters, scratch) to `region`: per-machine view state, which rollback
 * snapshots leave out (Rush2049-Mac/Sources/GameCoreBridge gcb_view_regions). */
void gc_audio_view_regions(void (*region)(void* user, const void* p, size_t n), void* user);

/* Audio thread: copy up to `frames` interleaved float stereo frames into out;
 * the rest is zero-filled. Returns the frames that came from the ring. */
int gc_audio_render(float* out, int frames);

/* Frames currently queued (either thread). */
int gc_audio_buffered(void);

/* Master gain (linear, default 1.0). */
void gc_audio_set_gain(float g);

/* Diagnostics: underrun frames since init, dropped (ring full) frames. */
unsigned gc_audio_underruns(void);
unsigned gc_audio_dropped(void);

#ifdef __cplusplus
}
#endif
#endif
