/*
 * ghost_car — another run's car drawn into this machine's views as a ghost (NEW, the online version's leaderboards; render/ghost_car.h).
 *
 * The model drawn is the subtree of car `car`'s root node (car_part_slots[car].model_nodes[0]: the body, its wheels and parts), walked once
 * more by scene_walk after the scene's root chain with, for the walk only:
 *   the root's transform set to the ghost's pose and its sibling link cut (the root alone, not the chain it hangs in);
 *   the nodes of the subtree that are hidden in some views but not in all of them shown (the player's own car is hidden in its cockpit
 *   view, the ghost is not); a node hidden in every view (a trail or effect not in use, scene_node_hide mode 1 with all four views, or
 *   the hidden bit) stays hidden; and every node's colour alpha at most 128 (the game's GHOST RACE alpha, render/car_draw_cb.c);
 * and everything put back afterwards: the nodes' transforms, links, flags and colours, and scene_extra (the walk may note an extra root).
 * Like the root chain's walk in render_view, it is followed by scene_ortho_state -1 and no texture loaded, so what the frame draws next
 * is the same with or without the ghost.
 */
#include "render/ghost_car.h"
#include "render/scene_native.h"

s32 scene_walk(GfxCmd **gp, const ModelRec *parent, ModelRec *node, s32 view, s32 count, s32 more_in, s32 flags6, const NlPalette *pal);

#define GHOST_ALPHA 128u
#define GHOST_MAX_NODES 96            /* a car's subtree: body, four wheels, parts, trails and effects (about 20) */
#define NODE_VIEW_HIDDEN_BITS 0xF00u  /* scene_node_hide mode 1: hidden in view v by bit 8 + v */

typedef struct GhostCar {
    s32 active;
    s32 car;
    Xform pose;
    s32 models_drawn;   /* the models the ghost's walks drew so far (a test reads it: ghost_car_models_drawn) */
} GhostCar;

static GhostCar ghost_car;

void ghost_car_set(s32 active, s32 car, const f32 rotation[9], const f32 position[3])
{
    s32 i;

    ghost_car.active = active != 0 && car >= 0 && car < (s32)(sizeof car_part_slots / sizeof car_part_slots[0]);
    ghost_car.car = car;
    if (!ghost_car.active)
        return;
    for (i = 0; i < 9; i++)
        ghost_car.pose.m[i] = rotation[i];
    ghost_car.pose.pos_x = position[0];
    ghost_car.pose.pos_y = position[1];
    ghost_car.pose.pos_z = position[2];
}

s32 ghost_car_active(void) { return ghost_car.active; }
s32 ghost_car_models_drawn(void) { return ghost_car.models_drawn; }

void ghost_car_region(const void **p, size_t *n)
{
    *p = &ghost_car;
    *n = sizeof ghost_car;
}

/* what the walk changes in one node, to put back */
typedef struct SavedNode {
    ModelRec *node;
    u32 flags;
    u32 color;
} SavedNode;

/* the nodes of the subtree under `index` (its children and their siblings, depth first) after the `count` already listed; the new count */
static s32 subtree_collect(s32 index, SavedNode *out, s32 count)
{
    s32 child;

    if (index < 0 || count >= GHOST_MAX_NODES)
        return count;
    out[count].node = &SCENE_NODE(index);
    count++;
    for (child = SCENE_NODE(index).child; child >= 0 && count < GHOST_MAX_NODES; child = SCENE_NODE(child).sibling)
        count = subtree_collect(child, out, count);
    return count;
}

void ghost_car_draw(GfxCmd **gp, s32 view)
{
    SavedNode saved[GHOST_MAX_NODES];
    scene_extra_t extra = scene_extra;
    s32 root_index, count, i;
    ModelRec *root;
    Xform root_pose;
    s16 root_sibling;

    if (!ghost_car.active)
        return;
    root_index = (s32)ARRAY_AT(car_part_slots, ghost_car.car).model_nodes[0];
    if (root_index <= 0 || root_index >= (s32)(sizeof models / sizeof models[0]) || SCENE_NODE(root_index).obj == NULL)
        return;
    root = &SCENE_NODE(root_index);
    count = subtree_collect(root_index, saved, 0);
    for (i = 0; i < count; i++) {
        ModelRec *node = saved[i].node;

        saved[i].flags = node->flags;
        saved[i].color = node->v3C;
        if ((node->flags & NODE_VIEW_HIDDEN_BITS) != NODE_VIEW_HIDDEN_BITS)
            node->flags &= ~NODE_VIEW_HIDDEN_BITS;   /* hidden in some views only (the player's cockpit view): shown */
        if (node->alpha > GHOST_ALPHA)
            node->alpha = (u8)GHOST_ALPHA;
    }
    root_pose = *root->obj;
    root_sibling = root->sibling;
    *root->obj = ghost_car.pose;
    root->sibling = -1;

    /* more_in 1: the root's matrix is pushed and popped again, so the walks after it start from the same matrix stack */
    ghost_car.models_drawn += scene_walk(gp, NULL, root, view, 0, 1, 0, root->pal);

    root->sibling = root_sibling;
    *root->obj = root_pose;
    for (i = 0; i < count; i++) {
        saved[i].node->flags = saved[i].flags;
        saved[i].node->v3C = saved[i].color;
    }
    scene_extra = extra;
    scene_ortho_state = -1;
    gfx_state.last_texture = 0;
}
