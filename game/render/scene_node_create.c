/*
 * scene_node_create — allocates and initialises a scene node and links it under a parent.
 *
 * Arguments: key/id, owner (matrix) pointer, parent node and the flags word. Takes the first free record (id 0xFFFF) of models, growing the live
 * count scene_node_count (and the high-water mark gObjectMaxCount) when the table has no gap. The node gets the flags, a zero second word, the
 * owner, scale 1.0 twice, the id, child / sibling / mode links of -1 and its light and texture members zeroed, then is linked as the last child
 * of parent (scene_node_link). Returns the new node's index.
 *
 * NEW (the online version): a full pool part gives the part's discard record (scene_native.h), logged once per run (native/pool_peaks.h),
 * where the original ran past the array's end.
 *
 * ROM: 0x8008E26C (300 bytes)
 */
#include "native/types.h"
#include "scene_native.h"
void scene_node_link(s16 node, s16 parent);   /* scene_node_link.c */
s16 scene_node_last_sibling(s16 node);
#include "native/view_pass.h"
#include "native/pool_peaks.h"

/* `object` is the transform the node follows (the Xform embedded in the owner: a pool transform, a particle, an object, a menu row). Returns the node index. */
s32 scene_view_node_count;
s16 scene_view_root = -1;
Xform scene_discard_xforms[2];

void scene_view_nodes_reset(void)
{
    scene_view_node_count = 0;
    scene_view_root = -1;
}

/* a free node of the view's part of the pool (scene_native.h); its discard record when the part is full */
static s32 scene_view_node_take(void)
{
    s32 i;
    s32 capacity = (s32)pool_limited(POOL_SCENE_VIEW, (u32)(SCENE_VIEW_DISCARD - SCENE_VIEW_FIRST));

    for (i = SCENE_VIEW_FIRST; i < SCENE_VIEW_FIRST + scene_view_node_count; i++)
        if (SCENE_NODE(i).id == 0xFFFF)
            return i;
    if (scene_view_node_count >= capacity) {
        pool_ran_out(POOL_SCENE_VIEW, (u32)capacity);
        return SCENE_VIEW_DISCARD;
    }
    scene_view_node_count++;
    pool_peaks_note(POOL_SCENE_VIEW, (u32)scene_view_node_count, (u32)capacity);
    return SCENE_VIEW_FIRST + scene_view_node_count - 1;
}

/* a free node of the simulation's part of the pool, growing the count in use; its discard record when the part is full */
static s32 scene_sim_node_take(void)
{
    s32 i;
    s32 capacity = (s32)pool_limited(POOL_SCENE_SIM, (u32)scene_sim_discard());

    for (i = 0; i < SCENE_NODE_COUNT; i++) {
        if (SCENE_NODE(i).id == 0xFFFF)
            return i;
    }
    if (SCENE_NODE_COUNT >= capacity) {
        pool_ran_out(POOL_SCENE_SIM, (u32)capacity);
        return scene_sim_discard();
    }
    SCENE_NODE_COUNT++;
    if (gObjectMaxCount < SCENE_NODE_COUNT)
        gObjectMaxCount = SCENE_NODE_COUNT;
    pool_peaks_note(POOL_SCENE_SIM, (u32)SCENE_NODE_COUNT, (u32)capacity);
    return i;
}

s32 scene_node_create(s32 id, Xform *object, s16 parent, s32 flags)
{
    ModelRec *node;
    s32 i;
    s32 k;
    int view = view_pass_active();

    if (parent >= 0 && scene_node_is_discard(parent))   /* under a node that was skipped: skipped too, in the asking part's record */
        i = view ? SCENE_VIEW_DISCARD : scene_sim_discard();
    else if (view)
        i = scene_view_node_take();
    else
        i = scene_sim_node_take();
    node = &SCENE_NODE(i);
    node->flags = (u32)flags;
    node->lights = 0;
    node->obj = object;
    node->scaleA = 1.0f;
    node->scaleB = 1.0f;
    node->id = (u16)id;
    node->child = -1;
    node->sibling = -1;
    node->mode = -1;
    node->light = NULL;
    for (k = 0; k < 4; k++)
        node->tex[k] = NULL;
    node->rect = NULL;
    node->clip = NULL;
    node->pal = NULL;
    node->v3C = 0;
    if (scene_node_is_discard(i)) {   /* a skipped node: never linked, never drawn; its transform a copy, so writes through it reach no owner */
        Xform *scratch = &scene_discard_xforms[i == scene_sim_discard() ? 0 : 1];

        if (object != NULL)
            *scratch = *object;
        node->obj = scratch;
        return (s16)i;
    }
    if (view && parent < 0) {   /* the view's root chain */
        if (scene_view_root < 0)
            scene_view_root = (s16)i;
        else
            SCENE_NODE(scene_node_last_sibling(scene_view_root)).sibling = (s16)i;
        return (s16)i;
    }
    scene_node_link((s16)i, parent);
    return (s16)i;
}
