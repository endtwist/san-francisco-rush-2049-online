/*
 * rdl_driver -- host view parameters for game-side culling (widescreen), see rdl.h RdlHostView.
 *
 * The object identity of the track scene is read from the typed native state when a frame is recorded (rdl_driver_native.c).
 *
 * ROM: none (C helper)
 */
#include "rdl.h"

/* ---- host view ----------------------------------------------------------- */

static RdlHostView g_view = { 4.0f / 3.0f, 0, 1.0f };

const RdlHostView *rdl_host_view(void) { return &g_view; }

/* NEW (online): the host view is this machine's (its window's aspect, the look's margin), set by its drawing at its own times: a view
 * region (gcb_view_regions), out of the snapshots and the state hash */
void rdl_host_view_region(const void **p, size_t *n)
{
    *p = &g_view;
    *n = sizeof g_view;
}

void rdl_set_host_view(const RdlHostView *v)
{
    if (!v) { g_view.aspect = 4.0f / 3.0f; g_view.scenery_force_all = 0; g_view.margin = 1.0f; return; }
    g_view = *v;
    if (!(g_view.aspect > 0.0f)) g_view.aspect = 4.0f / 3.0f;
    if (!(g_view.margin > 1.0f)) g_view.margin = 1.0f;
}

float rdl_host_clip_x_scale(void)
{
    float k = g_view.aspect / (4.0f / 3.0f);
    return (k > 1.0f ? k : 1.0f) * g_view.margin;
}

float rdl_host_clip_y_scale(void)
{
    return g_view.margin;
}
