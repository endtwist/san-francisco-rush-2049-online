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
 *
 * The same walk draws the race's own cars in their grace period after a re-placement translucent (GHOSTING_TRANSLUCENT), and
 * car_bodies_view_begin / _end set up every racing car for render_view's walk: the grace period's blink at the N64's rate, a car beyond its
 * cull distance at its last level (render/ghost_car.h "Cars in their grace period", "Cars beyond their cull distance"). They change node
 * flags for the walk only and put them back after it, so the simulation is the same with or without them.
 */
#include "render/ghost_car.h"
#include "render/scene_native.h"
#include "race/race_seats.h"
#include "render/view_detail.h"
#include "native/view_pass.h"   /* view_pass_isolation: on in an online match */
#include "native/loaders/nl_objs.h"
#include <math.h>

s32 scene_walk(GfxCmd **gp, const ModelRec *parent, ModelRec *node, s32 view, s32 count, s32 more_in, s32 flags6, const NlPalette *pal);

#define GHOST_ALPHA 128u
#define FAR_NODES_PER_CAR 32          /* a car's subtree, for its nodes drawn beyond their cull distance */
#define KEPT_NODES (GHOSTING_CARS * FAR_NODES_PER_CAR)
#define NODE_LEVEL_FORCED 4u          /* scene_node_model_draw: the level is the node flags' low two bits */
#define NODE_FACE_CAMERA 524288u      /* scene_node_model_draw: a node that faces the camera */
#define NODE_FADE_OUT 2097152u        /* scene_node_model_draw: a node that fades out between 24 and 80 feet */
#define GHOST_MAX_NODES 96            /* a car's subtree: body, four wheels, parts, trails and effects (about 20) */
#define NODE_VIEW_HIDDEN_BITS 0xF00u  /* scene_node_hide mode 1: hidden in view v by bit 8 + v */

typedef struct GhostCar {
    s32 active;
    s32 car;
    Xform pose;
    s32 models_drawn;   /* the models the ghost's walks drew so far (a test reads it: ghost_car_models_drawn) */
    /* the cars in their grace period (car_bodies_view_begin): this frame's, bit per car */
    u32 ghosting;
    s32 ghosting_models_drawn;   /* the models their translucent walks drew so far */
    /* the bodies of the last frame of view 0 (car_bodies_counts) */
    s32 bodies_expected;
    u32 bodies_hidden;
    u32 frames_checked, frames_with_hidden_bodies;
    /* the ghosting cars' bodies in view 0: frames, frames shown, runs of shown frames ended and those one frame long (car_bodies_counts) */
    u32 ghosting_shown;               /* this frame's ghosting cars whose body the scene walk draws (bit per car) */
    u32 in_run;                       /* the cars in a run of shown frames (bit per car) */
    f32 run_start[GHOSTING_CARS];     /* the race clock at the first frame of the car's current run */
    u32 grace_frames, grace_shown, shown_runs, short_runs;
    /* the same frames and frames shown by the time into the grace period (GRACE_BANDS: the game's blink sets its flag on 3 steps of 4
     * before 2 s, 2 of 3 before 4 s, 1 of 2 after; a test weighs the game's own pattern by them) */
    u32 band_frames[GRACE_BANDS], band_shown[GRACE_BANDS];
    s32 ghosting_style;   /* GHOSTING_* (ghosting_cars_style_set) */
    /* each car's grace period on the race clock (grace_elapsed): the CarData.collide_time it began at and the race clock then */
    f32 grace_collide_time[GHOSTING_CARS], grace_start[GHOSTING_CARS];
    /* this frame's view: the racing cars' roots (-1: none), the cars drawn beyond their cull distance and those whose root model the walk
     * skipped (bit per car), and the flags of the nodes car_bodies_view_begin changed, put back by car_bodies_view_end */
    s32 roots[GHOSTING_CARS];
    u32 far, skipped;
    struct { s32 node; u32 flags; } kept[KEPT_NODES];
    s32 nkept;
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

/* Walks the subtree of the car root `root_index` once, translucent (every node's colour alpha at most GHOST_ALPHA), at `pose` (NULL: the
 * root's own), the root alone (its sibling link cut), with `root_flags` as the root's flags for the walk; with `show_view_hidden` the nodes
 * hidden in some views but not in all of them are shown. Everything is put back afterwards. The models drawn. */
static s32 subtree_draw_translucent(GfxCmd **gp, s32 view, s32 root_index, const Xform *pose, u32 root_flags, s32 show_view_hidden)
{
    SavedNode saved[GHOST_MAX_NODES];
    scene_extra_t extra = scene_extra;
    s32 count, i, drawn;
    ModelRec *root;
    Xform root_pose;
    s16 root_sibling;

    if (root_index <= 0 || root_index >= (s32)(sizeof models / sizeof models[0]) || SCENE_NODE(root_index).obj == NULL)
        return 0;
    root = &SCENE_NODE(root_index);
    count = subtree_collect(root_index, saved, 0);
    for (i = 0; i < count; i++) {
        ModelRec *node = saved[i].node;

        saved[i].flags = node->flags;
        saved[i].color = node->v3C;
        if (node == root)
            node->flags = root_flags;
        if (show_view_hidden && (node->flags & NODE_VIEW_HIDDEN_BITS) != NODE_VIEW_HIDDEN_BITS)
            node->flags &= ~NODE_VIEW_HIDDEN_BITS;   /* hidden in some views only (the player's cockpit view): shown */
        if (node->alpha > GHOST_ALPHA)
            node->alpha = (u8)GHOST_ALPHA;
    }
    root_pose = *root->obj;
    root_sibling = root->sibling;
    if (pose != NULL)
        *root->obj = *pose;
    root->sibling = -1;

    /* more_in 1: the root's matrix is pushed and popped again, so the walks after it start from the same matrix stack */
    drawn = scene_walk(gp, NULL, root, view, 0, 1, 0, root->pal);

    root->sibling = root_sibling;
    *root->obj = root_pose;
    for (i = 0; i < count; i++) {
        saved[i].node->flags = saved[i].flags;
        saved[i].node->v3C = saved[i].color;
    }
    scene_extra = extra;
    scene_ortho_state = -1;
    gfx_state.last_texture = 0;
    return drawn;
}

void ghost_car_draw(GfxCmd **gp, s32 view)
{
    s32 root_index;

    if (!ghost_car.active)
        return;
    root_index = (s32)ARRAY_AT(car_part_slots, ghost_car.car).model_nodes[0];
    if (root_index <= 0 || root_index >= (s32)(sizeof models / sizeof models[0]))
        return;
    ghost_car.models_drawn += subtree_draw_translucent(gp, view, root_index, &ghost_car.pose, SCENE_NODE(root_index).flags, 1);
}

/* ---- cars in their grace period after a re-placement (NEW, not original behaviour; render/ghost_car.h) ---- */

/* the root scene node of car `car`, or -1 */
static s32 car_root(s32 car)
{
    s32 root_index = (s32)ARRAY_AT(car_part_slots, car).model_nodes[0];

    if (root_index <= 0 || root_index >= (s32)(sizeof models / sizeof models[0]) || SCENE_NODE(root_index).obj == NULL)
        return -1;
    return root_index;
}

/* a car the game is racing (in the race, not retired, not in a respawn flight, not hidden by a respawn) */
static s32 car_racing(s32 car)
{
    const Car *m = &cars[car];
    const CarData *c = &game_car[car];

    return m->in_game && c->pl_excluded < 2 && m->respawn == -1 && !m->hide_car;
}

/* a racing car in the grace period whose body the game blinks: not collidable, or the blink's flag (CarData.flags bit 3: car_draw_cb hides
 * the root while it is set; update_game_data sets it on the frame the car becomes collidable again, when the root is still hidden); not the
 * battle's own respawn hiding, the GHOST RACE's own translucency, the hidden-car cheat or the mines' hidden car (CarData.flags bit 4) */
static s32 car_ghosting(s32 car)
{
    const CarData *c = &game_car[car];

    return car_racing(car) && c->data_valid && (!c->collidable || (c->flags & 8)) && !(c->flags & 16) && cheat_invisible_car == 0
        && game_mode != 2 && game_mode != 6;
}

#define N64_FRAMES_PER_SECOND 24.0f   /* GHOSTING_BLINK: the game's frame rate on the N64 in a race, about 2.5 fields a frame */

#define SHORT_RUN_SECONDS (1.5f / 60.0f)   /* a run of shown frames shorter than this (on the race clock: the time it was on screen)
                                             * showed the body for one 60 Hz field */

void ghosting_cars_style_set(int style) { ghost_car.ghosting_style = style; }

/* the time ghosting car `car` has been in its grace period, on the race clock. The game steps its blink once a frame for every car at once
 * (player_update calls blink_resurrecting_cars each frame), so the blink's steps follow the race clock, not the car's own: a drone's clock
 * moves on only when the AI's round robin steps it, which made its blink uneven. The grace period's start is taken once, when a new
 * CarData.collide_time (the car's clock when it stopped being collidable, update_game_data) is first seen: the race clock then, less the
 * car's time into the period by its own clock. collide_time goes back to 0 on the frame the car is collidable again; the start is kept. */
static f32 grace_elapsed(s32 car)
{
    f32 collide_time = game_car[car].collide_time;

    if (collide_time != 0.0f && collide_time != ghost_car.grace_collide_time[car]) {
        f32 into = cars[car].clock - collide_time;

        ghost_car.grace_collide_time[car] = collide_time;
        ghost_car.grace_start[car] = race_clock - (into > 0.0f ? into : 0.0f);
    }
    return race_clock - ghost_car.grace_start[car];
}

#define BLINK_SETTLED_STEPS (8 * (s32)N64_FRAMES_PER_SECOND)   /* from 4 s on the blink repeats every 2 steps: a later step is replayed as its match in the window */

/* GHOSTING_BLINK: whether the body of ghosting car `car` is shown now. The game's own blink (blink_resurrecting_cars, then car_draw_cb's
 * toggle of the root's hidden bit while the blink's flag is set) replayed from the start of the grace period, one step per N64 frame of the
 * race clock (the same on every peer and in every view) instead of one per 60 Hz field: shown and hidden in turn, a frame of the N64 each,
 * every third step shown twice from 2 s to 4 s, and on for as long as the grace period lasts. A car collidable again is shown (its last
 * ghosting frame, when the blink's flag is still set). */
static s32 blink_shown(s32 car)
{
    f32 elapsed = grace_elapsed(car);
    s32 steps, k, state = -1, count = -1, flag = 0, hidden = 0;

    if (elapsed < 0.0f || game_car[car].collidable)
        return 1;
    steps = (s32)(elapsed * N64_FRAMES_PER_SECOND);
    if (steps > BLINK_SETTLED_STEPS)   /* the same step of the two-step cycle, within the replayed window */
        steps = BLINK_SETTLED_STEPS - ((steps - BLINK_SETTLED_STEPS) & 1);
    for (k = 0; k <= steps; k++) {
        f32 at = (f32)k / N64_FRAMES_PER_SECOND;

        state--;
        if (state < 0) {
            count++;
            if (count & 1) {
                state = 0;
                flag = 0;
            } else {
                state = at < 2.0f ? 2 : at < 4.0f ? 1 : 0;
                flag = 1;
            }
        }
        hidden = flag ? !hidden : 0;
    }
    return !hidden;
}

/* a node of a car's subtree may be drawn at its model's last level beyond that level's cull distance (car_bodies_view_begin): one with a
 * model, not one that faces the camera or fades out with distance (the parts the game shows near the car only) */
static const NlModel *far_drawable_model(const ModelRec *node)
{
    const model_tabs_t *list;

    if (node->flags & (NODE_FACE_CAMERA | NODE_FADE_OUT | NODE_LEVEL_FORCED))
        return NULL;
    list = &ARRAY_AT(model_tabs, node->id >> 10);
    if (list->ptr == NULL || (s32)(node->id & 1023) >= list->count)
        return NULL;
    return &list->ptr[node->id & 1023];
}

/* the flags of a scene node, kept before car_bodies_view_begin first changes them (put back by car_bodies_view_end) */
static void keep_flags(s32 node)
{
    s32 i;

    for (i = 0; i < ghost_car.nkept; i++)
        if (ghost_car.kept[i].node == node)
            return;
    if (ghost_car.nkept < KEPT_NODES) {
        ghost_car.kept[ghost_car.nkept].node = node;
        ghost_car.kept[ghost_car.nkept].flags = SCENE_NODE(node).flags;
        ghost_car.nkept++;
    }
}

/* the nodes of car `car`'s subtree (as subtree_collect, into indices): their count */
static s32 car_subtree(s32 index, s32 *out, s32 count)
{
    s32 child;

    if (index < 0 || count >= FAR_NODES_PER_CAR)
        return count;
    out[count++] = index;
    for (child = SCENE_NODE(index).child; child >= 0 && count < FAR_NODES_PER_CAR; child = SCENE_NODE(child).sibling)
        count = car_subtree(child, out, count);
    return count;
}

/* a racing car beyond its model's last cull distance (scaled by the view detail): every node of its subtree with a model drawn at its last
 * level, as at that distance (NODE_LEVEL_FORCED), instead of the game's cull */
static void draw_far_car(s32 car, s32 root, s32 view)
{
    const View *camera = &ARRAY_AT(views, view);
    f32 x = xform_pos(SCENE_NODE(root).obj, 0) - camera->eye[0];
    f32 y = xform_pos(SCENE_NODE(root).obj, 1) - camera->eye[1];
    f32 z = xform_pos(SCENE_NODE(root).obj, 2) - camera->eye[2];
    f32 distance = sqrtf(x * x + y * y + z * z);
    s32 nodes[FAR_NODES_PER_CAR];
    s32 n = car_subtree(root, nodes, 0), i;

    for (i = 0; i < n; i++) {
        ModelRec *node = &SCENE_NODE(nodes[i]);
        const NlModel *set = far_drawable_model(node);
        s32 last;

        if (set == NULL || set->nlevels <= 0 || set->nlevels > 4)
            continue;
        last = set->nlevels - 1;
        if (set->level[last].dist == 0.0f || set->level[last].dist * node->scaleA * view_detail()->draw_distance_scale >= distance)
            continue;
        keep_flags(nodes[i]);
        node->flags = (node->flags & ~3u) | NODE_LEVEL_FORCED | (u32)last;
        if (nodes[i] == root)
            ghost_car.far |= 1u << car;
    }
}

void car_bodies_view_begin(s32 view)
{
    s32 car, cars_n = race_car_slots();

    ghost_car.nkept = 0;
    ghost_car.ghosting = 0;
    ghost_car.ghosting_shown = 0;
    ghost_car.far = 0;
    ghost_car.skipped = 0;
    for (car = 0; car < GHOSTING_CARS; car++) {
        s32 root = car < cars_n ? car_root(car) : -1;

        ghost_car.roots[car] = -1;
        if (root < 0 || !car_racing(car))
            continue;
        ghost_car.roots[car] = root;
        /* the high-quality view (gcb_set_view_detail), and every look of an online match (NEW: the original look culled a racing car past its
         * model's last level, so far cars of a full field were not drawn at all; a local game keeps the original's cull, which ends at fog) */
        if (view_detail()->draw_distance_scale > 1.0f || view_pass_isolation)
            draw_far_car(car, root, view);
        if (ghost_car.ghosting_style == GHOSTING_ORIGINAL || !car_ghosting(car))
            continue;
        keep_flags(root);
        ghost_car.ghosting |= 1u << car;
        if (ghost_car.ghosting_style == GHOSTING_TRANSLUCENT)
            ghost_car.ghosting_shown |= 1u << car;
        if (ghost_car.ghosting_style == GHOSTING_BLINK && blink_shown(car)) {
            ghost_car.ghosting_shown |= 1u << car;
            SCENE_NODE(root).flags &= ~SCENE_NODE_HIDDEN;   /* shown in the scene walk, whatever the game's blink did this frame */
        } else {
            SCENE_NODE(root).flags |= SCENE_NODE_HIDDEN;    /* TRANSLUCENT: drawn after the walk; BLINK: hidden for this step */
        }
    }
}

s32 car_body_drawn_root(s32 car, s32 view)
{
    s32 root = car >= 0 && car < GHOSTING_CARS ? ghost_car.roots[car] : -1;
    u32 flags;

    if (root < 0)
        return -1;
    if ((ghost_car.ghosting & (1u << car)) && ghost_car.ghosting_style == GHOSTING_TRANSLUCENT)
        return root;   /* drawn translucent after the walk */
    flags = SCENE_NODE(root).flags;
    return (flags & SCENE_NODE_HIDDEN) || (flags & (256u << view)) ? -1 : root;
}

void car_bodies_model_skipped(const ModelRec *node, s32 view)
{
    s32 car, index = (s32)(node - &models[0]);

    if (view != 0)
        return;
    for (car = 0; car < GHOSTING_CARS; car++)
        if (ghost_car.roots[car] == index)
            ghost_car.skipped |= 1u << car;
}

/* a racing car whose root model is not where the car is (more than MISPLACED_UNITS away): its body is drawn somewhere else, a missing body
 * (an online match's remote human, whose model no camera of this machine placed, stayed at the origin: race/player_update.c) */
#define MISPLACED_UNITS 50.0f
static s32 root_misplaced(s32 car, s32 root)
{
    const CarData *c = &game_car[car];
    f32 x = xform_pos(SCENE_NODE(root).obj, 0) - c->pos[0];
    f32 z = xform_pos(SCENE_NODE(root).obj, 2) - c->pos[2];

    return x * x + z * z > MISPLACED_UNITS * MISPLACED_UNITS;
}

/* the band of ghosting car `car`'s time into its grace period (as blink_shown measures it): before 2 s, 2-4 s, 4-8 s, 8 s on */
static s32 grace_band(s32 car)
{
    f32 elapsed = grace_elapsed(car);

    return elapsed < 2.0f ? 0 : elapsed < 4.0f ? 1 : elapsed < 8.0f ? 2 : 3;
}

void car_bodies_view_end(GfxCmd **gp, s32 view)
{
    s32 car, i;

    for (car = 0; car < GHOSTING_CARS; car++) {
        s32 root = ghost_car.roots[car];

        /* TRANSLUCENT: every frame of the grace period, whatever the game's blink did to the root this frame */
        if (root >= 0 && (ghost_car.ghosting & (1u << car)) && ghost_car.ghosting_style == GHOSTING_TRANSLUCENT)
            ghost_car.ghosting_models_drawn += subtree_draw_translucent(gp, view, root, NULL, SCENE_NODE(root).flags & ~SCENE_NODE_HIDDEN, 0);
    }
    for (i = ghost_car.nkept - 1; i >= 0; i--)
        SCENE_NODE(ghost_car.kept[i].node).flags = ghost_car.kept[i].flags;
    ghost_car.nkept = 0;
    if (view != 0)
        return;
    /* the bodies of view 0 this frame: a racing car whose root the walk left hidden everywhere, or whose root model it skipped (beyond its
     * cull distance, or no level to draw) other than in this view's own cockpit, is a missing body (tests: web_car_bodies) */
    ghost_car.bodies_expected = 0;
    ghost_car.bodies_hidden = 0;
    for (car = 0; car < GHOSTING_CARS; car++) {
        s32 root = ghost_car.roots[car];

        if (root < 0 || cheat_invisible_car != 0 || game_mode == 6 || (ghost_car.ghosting & (1u << car)))
            continue;
        ghost_car.bodies_expected++;
        if ((SCENE_NODE(root).flags & SCENE_NODE_HIDDEN) || ((ghost_car.skipped & (1u << car)) && !(SCENE_NODE(root).flags & (256u << 0)))
            || root_misplaced(car, root))
            ghost_car.bodies_hidden |= 1u << car;
    }
    for (car = 0; car < GHOSTING_CARS; car++) {
        s32 ghosting = (ghost_car.ghosting >> car) & 1, shown = ghosting && ((ghost_car.ghosting_shown >> car) & 1);
        f32 now = race_clock;   /* not the car's clock: a drone's moves on only when the AI's round robin steps it */

        if (ghosting) {
            s32 band = grace_band(car);

            ghost_car.grace_frames++;
            ghost_car.grace_shown += (u32)shown;
            ghost_car.band_frames[band]++;
            ghost_car.band_shown[band] += (u32)shown;
        }
        if (shown && !(ghost_car.in_run & (1u << car))) {
            ghost_car.in_run |= 1u << car;
            ghost_car.run_start[car] = now;
        } else if (!shown && (ghost_car.in_run & (1u << car))) {   /* a run of shown frames ended: hidden again, or the grace period over */
            if (ghosting) {
                ghost_car.shown_runs++;
                ghost_car.short_runs += now - ghost_car.run_start[car] < SHORT_RUN_SECONDS;
            }
            ghost_car.in_run &= ~(1u << car);
        }
    }
    ghost_car.frames_checked++;
    if (ghost_car.bodies_hidden)
        ghost_car.frames_with_hidden_bodies++;
}

void car_bodies_counts(s32 out[CAR_BODIES_COUNTS])
{
    s32 i;

    out[0] = (s32)ghost_car.frames_checked;
    out[1] = (s32)ghost_car.frames_with_hidden_bodies;
    out[2] = (s32)ghost_car.bodies_hidden;
    out[3] = (s32)ghost_car.ghosting;
    out[4] = ghost_car.bodies_expected;
    out[5] = ghost_car.ghosting_models_drawn;
    out[6] = (s32)ghost_car.grace_frames;
    out[7] = (s32)ghost_car.grace_shown;
    out[8] = (s32)ghost_car.shown_runs;
    out[9] = (s32)ghost_car.short_runs;
    out[10] = (s32)ghost_car.far;
    for (i = 0; i < GRACE_BANDS; i++) {
        out[11 + 2 * i] = (s32)ghost_car.band_frames[i];
        out[12 + 2 * i] = (s32)ghost_car.band_shown[i];
    }
}
