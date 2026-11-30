/*
 * scene_native.h -- the scene-node pool as the native conversion of game/render sees it.
 *
 * The scene nodes are the ModelRec records of native/types.h (`models`, the 68-byte records: the original's 600, more in the online
 * version, SCENE_POOL_NODES below). The count of nodes in use (one more than the highest used index) is `scene_node_count`; `scene.root` is the first node of the root chain. An index into the pool is tested
 * against the real length (array_bounds.h): a node index outside the pool is a fault, not an access to the neighbouring global.
 */
#ifndef SCENE_NATIVE_H
#define SCENE_NATIVE_H
#include <string.h>
#include "native/types.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/view_pass.h"

#define SCENE_NODE(i) ARRAY_AT(models, i)
#define SCENE_NODE_COUNT (scene_node_count)
#define SCENE_NODE_HIDDEN (1u << 31)

/* The pool (NEW, the online version): `models` holds the original's 600 records and, past them, host-only records for 16 cars in up to 4 views
 * (tools/native/heap_types.spec `rootattr models | seats`; the original's records keep their N64 home). */
#define SCENE_POOL_NODES ((s32)(sizeof models / sizeof models[0]))

/* The view's nodes (NEW, the online version; native/view_pass.h). A view pass of an online match (view_pass_isolation) makes and frees the
 * nodes of the HUD's icons as its own view needs them; from the pool the simulation uses, that would move the nodes the simulation makes next,
 * peer by peer. Its nodes come from the top of the pool instead, [SCENE_VIEW_FIRST, SCENE_VIEW_FIRST + scene_view_node_count), and its root-level
 * nodes hang on their own chain (scene_view_root), which the drawing walks after the root chain. The simulation's nodes stay below
 * SCENE_VIEW_FIRST. With the isolation off (every local game) the count stays 0 and the simulation has the whole pool.
 *
 * The discard records (NEW): a full pool gives a request its discard record, the last record of the part that asked (the simulation's: below
 * SCENE_VIEW_FIRST in an online match, the pool's last in a local game; the view's: the pool's last). The record is initialised as a node, is
 * never linked into a chain and never counted in use, so the node is not drawn and every later write to it lands there; a node made under it
 * is the discard record too, and freeing, linking or moving it does nothing (scene_node_free / _link / _reparent). Each part has its own, so
 * the simulation's stays simulation state (hashed and snapshotted) and the view's stays view state. A discard record's transform is its part's
 * scratch transform (scene_discard_xforms), a copy of the requester's. */
/* the simulation's part: 1023 nodes and its discard record (measured peak 601: 16 cars, every venue, 1-4 views, tools/rollback/dl_peak.c); the
 * view's: the 63 nodes and the discard record from there to the pool's end (measured peak 17) */
#define SCENE_VIEW_FIRST 1024
#define SCENE_VIEW_DISCARD (SCENE_POOL_NODES - 1)
/* the transforms the discard records point at (a copy of the last skipped node's): [0] the simulation's, simulation state; [1] the view's, a view
 * region (race/view_state.c). A write through a skipped node's transform reaches no owner's. */
extern Xform scene_discard_xforms[2];
/* the simulation's discard record, and the end of the part it allocates from */
static inline s32 scene_sim_discard(void)
{
    return view_pass_isolation ? SCENE_VIEW_FIRST - 1 : SCENE_POOL_NODES - 1;
}
static inline int scene_node_is_discard(s32 i)
{
    return i == SCENE_VIEW_DISCARD || i == scene_sim_discard();
}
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
