/*
 * scene_node_free — frees a scene node, optionally with its children and later siblings.
 *
 * Arguments: node index, free-children flag, free-siblings flag. Later siblings are freed first (recursively, children and siblings included), then
 * the first child chain. The node is then unlinked: if it is some node's first child that node takes over its sibling; otherwise if it is the scene
 * root (scene.root) the root moves to its sibling; otherwise the previous sibling's link skips it. Its id is set to 0xFFFF and its links to -1, and
 * when it was the last record the live count scene_node_count shrinks past trailing free records.
 * NEW (the online version): a discard record (a node a full pool skipped, scene_native.h) is no node: freeing it does nothing.
 *
 * ROM: 0x80090088 (416 bytes)
 */
#include "native/types.h"
#include "scene_native.h"

s16 scene_node_find_parent(s16 node);
s16 scene_node_find_prev(s16 node);

void scene_node_free(s16 index, s32 free_children, s32 free_siblings)
{
    ModelRec *node;
    s32 link;

    if (scene_node_is_discard(index))
        return;

    if (free_siblings) {
        node = &SCENE_NODE(index);
        if (node->sibling >= 0) {
            scene_node_free(node->sibling, 1, 1);
            node->sibling = -1;
        }
    }
    node = &SCENE_NODE(index);
    if (free_children) {
        if (node->child >= 0) {
            scene_node_free(node->child, 1, 1);
            node->child = -1;
        }
    }
    /* unlink: the node is a first child, the root, or a later sibling of some node */
    link = scene_node_find_parent(index);
    if (link >= 0) {
        SCENE_NODE(link).child = node->sibling;
    } else if (index == scene.root) {
        scene.root = node->sibling;
    } else if (index == scene_view_root) {   /* the head of the view's root chain (scene_native.h) */
        scene_view_root = node->sibling;
    } else {
        link = scene_node_find_prev(index);
        if (link >= 0)
            SCENE_NODE(link).sibling = node->sibling;
    }
    node->id = 0xFFFF;
    node->child = -1;
    node->sibling = -1;
    if (scene_view_node_count > 0 && index >= SCENE_VIEW_FIRST && index + 1 == SCENE_VIEW_FIRST + scene_view_node_count) {   /* the view's part shrinks the same way */
        do {
            scene_view_node_count--;
        } while (scene_view_node_count > 0 && SCENE_NODE(SCENE_VIEW_FIRST + scene_view_node_count - 1).id == 0xFFFF);
    } else if (index + 1 == SCENE_NODE_COUNT) {
        /* the freed node was the last in use: the count shrinks past the free records below it */
        do {
            SCENE_NODE_COUNT--;
        } while (SCENE_NODE_COUNT > 0 && SCENE_NODE(SCENE_NODE_COUNT - 1).id == 0xFFFF);
    }
}
