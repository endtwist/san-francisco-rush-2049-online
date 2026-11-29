/*
 * scene_reset — resets the scene graph counters and root.
 *
 * Zeroes the node count (scene_node_count) and four other counters (scene_misc_state, ui_sprite_list, xform_count, prim_pool), sets the root chain
 * head scene.root to -1, calls viewport_fullscreen_set to set the full-screen view, sets scene_scale to 1.0, clears viewport_lights_layout and
 * points viewport_ptr at default_view (a typed pointer to that record, spec ViewRecord).
 *
 * ROM: 0x800A5B3C (116 bytes)
 */
#include "native/types.h"
void scene_view_nodes_reset(void);   /* render/scene_node_create.c: the view's nodes (render/scene_native.h) */
void viewport_fullscreen_set(void);

void pp_scene_reset(void)
{
    scene_node_count = 0;
    scene_misc_state.bbox_slot_count = 0;
    ui_sprite_list.sprite_count = 0;
    xform_count = 0;
    prim_pool.count = 0;
    scene.root = -1;
    scene_view_nodes_reset();
    viewport_fullscreen_set();
    scene_scale.view_scale = 1.0f;
    viewport_lights_layout = 0;
    viewport_ptr = &default_view;
}
