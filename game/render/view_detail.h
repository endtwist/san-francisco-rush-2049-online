/*
 * view_detail — the host's view-side level-of-detail and draw-distance scales (NEW, not in the ROM).
 *
 * The hosts' high-quality setting (gcb_set_view_detail) scales the distances the scene walk of the view pass compares against:
 * each model level's switch distance (higher levels of detail stay on further out), each model's cull distance and the fog cull
 * distance. 1 and 1 = the ROM. Read only by scene_node_model_draw and scene_walk, which run only inside the view pass (render_view);
 * the block is a view region (gcb_view_regions): left out of the sim hash and snapshots, so peers may differ.
 */
#ifndef GAME_RENDER_VIEW_DETAIL_H
#define GAME_RENDER_VIEW_DETAIL_H

#include <stddef.h>

typedef struct {
    float lod_distance_scale;    /* x each model level's switch distance             */
    float draw_distance_scale;   /* x each model's cull distance and the fog cull     */
} ViewDetail;

const ViewDetail *view_detail(void);
/* scales <= 0 are taken as 1 */
void view_detail_set(float lod_distance_scale, float draw_distance_scale);
void view_detail_region(const void **p, size_t *n);

#endif
