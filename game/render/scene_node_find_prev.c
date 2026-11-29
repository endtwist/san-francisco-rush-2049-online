/*
 * scene_node_find_prev — finds the scene node whose next sibling is a given node.
 *
 * Scans the live scene nodes (the scene-node pool, up to its count) for one whose sibling field equals the argument. Returns its index, or -1 when
 * there is none.
 *
 * ROM: 0x8008FFD0 (92 bytes)
 */
#include "native/types.h"
#include "scene_native.h"

s16 scene_node_find_prev(s16 node)
{
    s32 i;

    SCENE_NODE_SEARCH(i) {   /* the simulation's nodes, then the view's (scene_native.h) */
        if (node == SCENE_NODE(i).sibling)
            return (s16)i;
    }
    return -1;
}
