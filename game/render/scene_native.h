/*
 * scene_native.h -- the scene-node pool as the native conversion of game/render sees it.
 *
 * The scene nodes are the ModelRec records of native/types.h (`models`, the 68-byte records, 61 of them: the
 * array ends where the next global starts). The count of nodes in use (one more than the highest used index) is `scene_node_count`; `scene.root` is the first node of the root chain. An index into the pool is tested
 * against the real length (array_bounds.h): a node index outside the pool is a fault, not an access to the neighbouring global.
 */
#ifndef SCENE_NATIVE_H
#define SCENE_NATIVE_H
#include <string.h>
#include "native/types.h"
#include "native/layout.h"
#include "native/array_bounds.h"

#define SCENE_NODE(i) ARRAY_AT(models, i)
#define SCENE_NODE_COUNT (scene_node_count)
#define SCENE_NODE_HIDDEN (1u << 31)

/* The view's nodes (NEW, the online version; native/view_pass.h). A view pass of an online match (view_pass_isolation) makes and frees the
 * nodes of the HUD's icons as its own view needs them; from the pool the simulation uses, that would move the nodes the simulation makes next,
 * peer by peer. Its nodes come from the top of the pool instead, [SCENE_VIEW_FIRST, SCENE_VIEW_FIRST + scene_view_node_count), and its root-level
 * nodes hang on their own chain (scene_view_root), which the drawing walks after the root chain. The simulation's nodes stay below
 * SCENE_VIEW_FIRST. With the isolation off (every local game) the count stays 0 and the pool is the original's. */
#define SCENE_VIEW_FIRST 560
extern s32 scene_view_node_count;
extern s16 scene_view_root;
void scene_view_nodes_reset(void);
/* a search of the nodes in use: the simulation's [0, count), then the view's (none in a local game: the original's search) */
static inline int scene_search_in(s32 i)
{
    return i < SCENE_NODE_COUNT || (i >= SCENE_VIEW_FIRST && i < SCENE_VIEW_FIRST + scene_view_node_count);
}
static inline s32 scene_search_next(s32 i)
{
    i++;
    return i >= SCENE_NODE_COUNT && i < SCENE_VIEW_FIRST && scene_view_node_count > 0 ? SCENE_VIEW_FIRST : i;
}
#define SCENE_NODE_SEARCH(i) for (i = scene_search_in(0) ? 0 : scene_search_next(-1); scene_search_in(i); i = scene_search_next(i))   /* flags bit: the node is hidden in every view (the per-view bits are 8 to 11, mask << 8) */

/* The object record behind a node's object pointer (`obj`) is a transform, the Xform of native/types.h: a 3x3 matrix (m, 9 floats) and the position
 * (pos_x, pos_y, pos_z). Its owner differs (the transform pool, an effect object, a car part, a row of a menu list), and the pointer is typed with
 * the transform's own struct whichever it is. A node with no object is a fault. */
static inline Xform *scene_node_xform(s32 node)
{
    Xform *xform = SCENE_NODE(node).obj;

    if (xform == NULL)
        pp_fault("scene node has no transform", (u32)node);
    return xform;
}

/* the f32 at byte `off` (0 to 44, a multiple of 4) of the transform of `node`: the matrix at 0 to 32, the position at 36, 40 and 44 */
static inline f32 *scene_node_obj_f32(s32 node, u32 off)
{
    Xform *xform = scene_node_xform(node);

    switch (off) {
    case 36: return &xform->pos_x;
    case 40: return &xform->pos_y;
    case 44: return &xform->pos_z;
    default:
        if (off % 4u != 0 || off > 32)
            pp_fault("scene node transform offset out of range", off);
        return &xform->m[off / 4u];
    }
}

/* the twelve floats of a transform (the 3x3 rotation, then the position) as a record of their own */
static inline void xform_copy(const Xform *obj, f32 out[12])
{
    s32 i;

    for (i = 0; i < 9; i++)
        out[i] = obj->m[i];
    out[9] = obj->pos_x;
    out[10] = obj->pos_y;
    out[11] = obj->pos_z;
}

/* the position component `axis` (0 x, 1 y, 2 z) of a transform */
static inline f32 xform_pos(const Xform *obj, s32 axis)
{
    switch (axis) {
    case 0: return obj->pos_x;
    case 1: return obj->pos_y;
    default: return obj->pos_z;
    }
}

#endif
