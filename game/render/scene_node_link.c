/*
 * scene_node_link — appends a scene node to a parent's child chain or to the root chain.
 *
 * Appends scene node `a` to a child chain. With a parent b >= 0 it becomes the last child of b (the first one if b has none). With b < 0 it goes at
 * the end of the root chain whose first node index is scene.root. The end of a chain is found with scene_node_last_sibling.
 * NEW (the online version): a discard record (scene_native.h) is never linked, and nothing is linked under one.
 *
 * ROM: 0x8008E19C (208 bytes)
 */
#include "native/types.h"
#include "scene_native.h"
s16 scene_node_last_sibling(s16 node);

void scene_node_link(s16 node, s16 parent)
{
    if (scene_node_is_discard(node) || (parent >= 0 && scene_node_is_discard(parent)))
        return;
    if (parent < 0) {
        if (scene.root < 0)
            scene.root = node;
        else
            SCENE_NODE(scene_node_last_sibling(scene.root)).sibling = node;
    } else {
        ModelRec *p = &SCENE_NODE(parent);

        if (p->child == -1)
            p->child = node;
        else
            SCENE_NODE(scene_node_last_sibling(p->child)).sibling = node;
    }
}
