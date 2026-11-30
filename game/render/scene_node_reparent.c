/*
 * scene_node_reparent — moves a scene node under a new parent.
 *
 * Moves scene node `arg0` under parent `arg1`. Does nothing if its current parent (scene_node_find_parent) is already arg1. Otherwise it unlinks the
 * node: with a parent, the parent's child link is replaced by the node's own sibling link without looking for a previous sibling, so the node is
 * expected to be its parent's first child; without one the node is removed from the root chain (head scene.root, or after its predecessor from
 * scene_node_find_prev). Then the node's sibling link is cleared and it is appended under arg1 with scene_node_link.
 * NEW (the online version): a discard record (scene_native.h) is not moved, and nothing is moved under one.
 *
 * ROM: 0x800A7AE4 (276 bytes)
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "scene_native.h"
s16 scene_node_find_parent(s16 node);
s16 scene_node_find_prev(s16 node);
void scene_node_link(s16 node, s16 parent);

void scene_node_reparent(s16 node, s16 parent)
{
    s16 old_parent;
    s16 prev;

    if (scene_node_is_discard(node) || (parent >= 0 && scene_node_is_discard(parent)))
        return;
    old_parent = scene_node_find_parent(node);

    if (old_parent != -1 && old_parent == parent)
        return;
    if (old_parent >= 0) {
        /* the node is taken to be its parent's first child: the parent's child link becomes the node's sibling */
        ARRAY_AT(models, old_parent).child = ARRAY_AT(models, node).sibling;
    } else if (node == scene.root) {
        scene.root = ARRAY_AT(models, node).sibling;
    } else {
        prev = scene_node_find_prev(node);
        if (prev >= 0)
            ARRAY_AT(models, prev).sibling = ARRAY_AT(models, node).sibling;
    }
    ARRAY_AT(models, node).sibling = -1;
    scene_node_link(node, parent);
}
