/*
 * view_detail — the host's view-side level-of-detail and draw-distance scales (view_detail.h).
 *
 * ROM: none (NEW)
 */
#include "render/view_detail.h"

static ViewDetail g_view_detail = { 1.0f, 1.0f };

const ViewDetail *view_detail(void) { return &g_view_detail; }

void view_detail_set(float lod_distance_scale, float draw_distance_scale)
{
    g_view_detail.lod_distance_scale = lod_distance_scale > 0.0f ? lod_distance_scale : 1.0f;
    g_view_detail.draw_distance_scale = draw_distance_scale > 0.0f ? draw_distance_scale : 1.0f;
}

void view_detail_region(const void **p, size_t *n) { *p = &g_view_detail; *n = sizeof g_view_detail; }
