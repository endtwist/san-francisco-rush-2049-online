/*
 * rdl_driver -- host view parameters for game-side culling (widescreen), see rdl.h RdlHostView.
 *
 * The object identity of the track scene is read from the typed native state when a frame is recorded (rdl_driver_native.c).
 *
 * ROM: none (C helper)
 */
#include "rdl.h"

/* ---- host view ----------------------------------------------------------- */

static RdlHostView g_view = { 4.0f / 3.0f, 0, 1.0f, 1.0f };

const RdlHostView *rdl_host_view(void) { return &g_view; }

void rdl_host_view_region(const void **p, size_t *n) { *p = &g_view; *n = sizeof g_view; }

void rdl_set_host_view(const RdlHostView *v)
{
    if (!v) { g_view = (RdlHostView){ 4.0f / 3.0f, 0, 1.0f, 1.0f }; return; }
    g_view = *v;
    if (!(g_view.aspect > 0.0f)) g_view.aspect = 4.0f / 3.0f;
    if (!(g_view.lod_distance_scale > 0.0f)) g_view.lod_distance_scale = 1.0f;
    if (!(g_view.draw_distance_scale > 0.0f)) g_view.draw_distance_scale = 1.0f;
}

float rdl_host_clip_x_scale(void)
{
    float k = g_view.aspect / (4.0f / 3.0f);
    return k > 1.0f ? k : 1.0f;
}
