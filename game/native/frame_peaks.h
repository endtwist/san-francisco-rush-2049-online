/*
 * frame_peaks.h -- the most a frame used of its display-list areas (NEW, online; native/gfx3d.h). A high-water mark of the frames submitted since the
 * last reset, kept by frontend/gfx_frame_begin.c (frame_task_submit and ui_dl_end note each frame); host code and tools read it to size the frame
 * blocks (gcb_frame_list_peaks, tools/rollback/dl_peak.c). Not game state. Plain C types: the bridge includes it without the native state's headers.
 */
#ifndef NATIVE_FRAME_PEAKS_H
#define NATIVE_FRAME_PEAKS_H
#include <stddef.h>
#include <stdint.h>

typedef struct GfxFramePeaks {
    uint32_t frames;            /* frames submitted */
    uint32_t wide_frames;       /* of those, built in a wide block */
    uint32_t cmds;              /* 3D commands */
    uint32_t matrices;          /* the scene walk's matrices */
    uint32_t lookats;           /* the look-at records of the nodes that face the camera */
    uint32_t vertices;          /* the poly list's vertices */
    uint32_t cmds_2d;           /* 2D (HUD) commands */
    uint32_t dropped_frames;    /* frames that ran out of an area */
} GfxFramePeaks;

void gfx_frame_peaks(GfxFramePeaks *out);
void gfx_frame_peaks_reset(void);
/* frame_task_submit: the frame's use into the peaks */
void gfx_frame_peaks_note(void);
/* ui_dl_end: the 2D list's use of a frame */
void gfx_frame_peaks_note_2d(uint32_t cmds);
/* the bounds' state and the peaks (frontend/gfx_frame_begin.c): a view region of the bridge (gcb_view_regions), written by the view side */
void frame_bounds_region(const void **p, size_t *n);
/* tools: every frame in the original's blocks (on), whatever the match: frames that outgrow them check the bounds (tools/rollback/dl_peak.c
 * --original-blocks). Its flag is a view region too (frame_blocks_force_original_region). */
void frame_blocks_force_original(int on);
void frame_blocks_force_original_region(const void **p, size_t *n);

#endif
