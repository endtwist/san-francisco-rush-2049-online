/*
 * scene_node_find_parent — finds the scene node whose first child is a given node.
 *
 * Scans the live scene nodes (models, scene_node_count entries) for one whose child field equals the argument. Returns its index, or -1 when there
 * is none (the node is not a first child).
 *
 * ROM: 0x8009002C (92 bytes)
 */
#include "native/types.h"
#include "scene_native.h"

s16 scene_node_find_parent(s16 node)
{
    s32 i;

    SCENE_NODE_SEARCH(i) {   /* the simulation's nodes, then the view's (scene_native.h) */
        if (node == SCENE_NODE(i).child)
            return (s16)i;
    }
    return -1;
}
