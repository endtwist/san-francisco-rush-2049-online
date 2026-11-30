/*
 * scene_walk — walks a chain of scene nodes and emits their commands into the 3D display list.
 *
 * Arguments: the display-list cursor, the parent node, the first node of the chain, the view, the nesting count (0 at the root, 1 for a child,
 * which is placed relative to its parent), whether more nodes follow the chain in the caller, the inherited node flag 8 and the inherited palette.
 * For each node that is not hidden it emits the vertex of the view's light direction (flag 0x1000), the node's matrix (flags 0x10000 axes, 0x8000
 * billboard, 0x400000 far, else the instance matrix; flag 0x80 means no matrix; it is pushed only when more nodes follow in the chain), light
 * commands chosen by the node's mode field, a pushed sub-list (flags 0x10 and 0x20, or a light-vertex block culled by distance when the lights
 * field is set), then the node's model through scene_node_model_draw, then its children, then a matrix pop for a pushed matrix. A pushed sub-list
 * is dropped again if nothing was drawn into it. Returns the number of models drawn. Nodes can also be skipped by the filters
 * scene_extra.root_a_filter / root_b_filter, which remember the first skipped node in root_a / root_b.
 *
 * Nodes are ModelRec records (the pool `models`), the cursor a GfxCmd pointer into the frame block, a command's address word the address of the
 * object it names (gfx_emit_ptr, gfx_patch_ptr). The matrices go to the frame block's matrix area, which gfx_frame.mtx_cursor addresses. The branch of
 * a pushed sub-list is patched through dl_patch, the command after the two it emitted.
 *
 * ROM: 0x8009DD88 (2712 bytes)  scene_walk
 *
 */
#include "native/types.h"
#include "native/gbi.h"
#include "native/gfx3d.h"
#include "native/loaders/nl_objs.h"
#include "scene_native.h"
#include "render/view_detail.h"

s32 scene_node_model_draw(GfxCmd **gp, const ModelRec *parent, s32 count, s32 flag, ModelRec *node, s32 view, const NlPalette *pal);
s32 scene_node_visible(const ModelRec *node, s32 view);
s32 scene_mtx_axes(s32 view, const f32 (*axes)[4], const f32 *pos, u32 *out, f32 w, s32 absolute);
void scene_mtx_far(s32 view, const f32 (*obj)[3], u32 *m, f32 scale, s32 absolute);
typedef struct SceneInstance { f32 m[9]; f32 pos[3]; } SceneInstance;
s32 pp_scene_mtx_instance(s32 idx, const SceneInstance *src, GuMtx *out, f32 w, s32 absolute);

#define NODE_HIDDEN_BY_MASK (1u << 31)       /* flag: not drawn (the scenery mask) */
#define NODE_FILTER_A 0x40000u              /* flag: belongs to the first extra root */
#define NODE_FILTER_B 0x800000u             /* flag: belongs to the second extra root */
#define NODE_LIGHT_VERTEX 0x1000u           /* flag: emit the view's light-direction vertex */
#define NODE_NO_MATRIX 0x80u                /* flag: the node has no matrix of its own */
#define NODE_AXES 0x10000u                  /* flag: the matrix comes from the view matrix (scaled by scaleA when it is not 1) */
#define NODE_BILLBOARD 0x8000u              /* flag: the matrix comes from the billboard matrix */
#define NODE_FAR 0x400000u                  /* flag: far backdrop matrix */
#define NODE_BOX_A 0x10u                    /* flag: sub-list culled by the first bounding box */
#define NODE_BOX_B 0x20u                    /* flag: sub-list culled by the second bounding box */
#define NODE_MEASURE 0x8u                   /* flag handed down: always measure the distance */

/* the matrix of the node into the frame block's matrix area; 0 when the position is out of range */
static s32 node_matrix(ModelRec *node, s32 view, s32 count, u32 *out)
{
    SceneInstance record;
    const f32 *pos = record.pos;

    xform_copy(node->obj, record.m);
    if (node->flags & NODE_AXES) {
        s32 i;
        s32 j;

        if (node->scaleA == 1.0f)
            return scene_mtx_axes(view, (const f32 (*)[4])view_mtx.f, pos, out, node->scaleB, count);
        for (i = 0; i < 3; i++)
            for (j = 0; j < 3; j++)
                scaled_view_mtx.f[i * 4 + j] = view_mtx.f[i * 4 + j] * node->scaleA;
        for (j = 0; j < 3; j++) {
            scaled_view_mtx.f[3 * 4 + j] = view_mtx.f[3 * 4 + j];
            scaled_view_mtx.f[j * 4 + 3] = view_mtx.f[j * 4 + 3];
        }
        return scene_mtx_axes(view, (const f32 (*)[4])scaled_view_mtx.f, pos, out, node->scaleB, count);
    }
    if (node->flags & NODE_BILLBOARD)
        return scene_mtx_axes(view, (const f32 (*)[4])billboard_mtx.f, pos, out, node->scaleB, count);
    if (node->flags & NODE_FAR) {
        scene_mtx_far(view, (const f32 (*)[3])record.m, out, node->scaleB, count);
        return 1;
    }
    return pp_scene_mtx_instance(view, &record, (GuMtx *)out, node->scaleB, count);
}

/* the light commands of a node's mode (0: one light, 1: one light, 2: two lights); the light blocks follow the record `node->light` in the data segment */
static void node_lights(GfxCmd **gfx, const ModelRec *node)
{
    switch (node->mode) {
    case 0:
    case 1:
        gfx_emit(gfx, G_MOVEWORD << 24 | 0x20000u, 0x18u);
        gfx_emit_ptr_at(gfx, G_MOVEMEM << 24 | 0x8060Au, node->light, 8);
        gfx_emit_ptr_at(gfx, G_MOVEMEM << 24 | 0x8090Au, node->light, 0);
        break;
    case 2:
        gfx_emit(gfx, G_MOVEWORD << 24 | 0x20000u, 0x30u);
        gfx_emit_ptr_at(gfx, G_MOVEMEM << 24 | 0x8060Au, node->light, 8);
        gfx_emit_ptr_at(gfx, G_MOVEMEM << 24 | 0x8090Au, node->light, 8 + 16);
        gfx_emit_ptr_at(gfx, G_MOVEMEM << 24 | 0x80C0Au, node->light, 0);
        break;
    }
}

/* the next node of the chain that the filters let through, NULL at the end of the chain */
static ModelRec *next_sibling(ModelRec *node)
{
    while (node->sibling >= 0) {
        node = &ARRAY_AT(models, node->sibling);
        if (scene_extra.root_a_filter != 0 && !(node->flags & NODE_FILTER_A))
            continue;
        if (scene_extra.root_b_filter != 0 && !(node->flags & NODE_FILTER_B))
            continue;
        return node;
    }
    return NULL;
}

s32 scene_walk(GfxCmd **gp, const ModelRec *parent, ModelRec *node, s32 view, s32 count, s32 more_in, s32 flags6, const NlPalette *pal)
{
    GfxCmd *gfx = *gp;
    FrameHead *head = (FrameHead *)gfx_frame.block;
    s32 total = 0;

    for (; node != NULL; node = next_sibling(node)) {
        s32 more;
        s32 pushed = 0;
        s32 saved = 0;

        do {
            if (node->flags & NODE_HIDDEN_BY_MASK)
                break;
            more = node->sibling >= 0 || more_in;
            if (scene_extra.root_a_filter == 0 && (node->flags & NODE_FILTER_A)) {
                if (scene_extra.root_a < 0)
                    scene_extra.root_a = (s16)(node - models);
                break;
            }
            if (scene_extra.root_b_filter == 0 && (node->flags & NODE_FILTER_B)) {
                if (scene_extra.root_b < 0)
                    scene_extra.root_b = (s16)(node - models);
                break;
            }
            if (!scene_node_visible(node, view))
                break;
            if (node->child >= 0 || !(node->flags & (256u << (view & 31)))) {
                s32 fog_culled = 0;

                if (node->flags & NODE_LIGHT_VERTEX)
                    gfx_emit_ptr(&gfx, G_VTX << 24 | 0x1012u, &ARRAY_AT(head->vtx, view));
                if (node->flags & NODE_NO_MATRIX) {
                    more = 0;
                } else {
                    s32 axis;

                    for (axis = 0; axis < 3; axis++)
                        track_render.node_obj_pos[axis] = xform_pos(node->obj, axis);
                    GuMtx *matrix = gfx3d_matrix_slot();   /* NULL: the frame's matrices ran out (gfx3d.h), the node is not drawn */

                    if (matrix == NULL || !node_matrix(node, view, count, matrix->w))
                        break;
                    gfx_emit_ptr(&gfx, G_MTX << 24 | 0x380000u | ((u32)(more ^ 1) & 0xFF), matrix);
                    gfx_frame.mtx_cursor = matrix + 1;
                }
                if (node->mode >= 0)
                    node_lights(&gfx, node);
                if ((node->flags & NODE_BOX_A) || (node->flags & NODE_BOX_B)) {
                    dl_patch = gfx + 2;
                    gfx_emit_ptr(&gfx, G_DL << 24, dl_patch);
                    gfx_emit(&gfx, G_DL << 24 | 0x10000u, 0);
                    pushed = 1;
                    saved = total;
                    total = 0;
                    gfx_emit_ptr(&gfx, G_VTX << 24 | 8u << 12 | 8u << 1, &((node->flags & NODE_BOX_A) ? cull_box_flag16 : cull_box_flag32)[0]);
                    gfx_emit(&gfx, G_CULLDL << 24, 7 * 2);
                } else if (node->lights & 7) {
                    s32 n = (s32)(node->lights & 7);
                    const BboxVertex *corners = &ARRAY_AT(bbox_vertices, (node->lights & 8184) >> 3);

                    if (!(node->flags & NODE_FAR) && fog.value < 2000.0f) {
                        const View *camera = &ARRAY_AT(views, view);
                        f32 x = (f32)(corners[0].pos16[0] < corners[7].pos16[0] ? (s32)corners[7].pos16[0] : (s32)corners[0].pos16[0]);
                        f32 z = (f32)(corners[0].pos16[2] < corners[7].pos16[2] ? (s32)corners[7].pos16[2] : (s32)corners[0].pos16[2]);
                        f32 radius = sqrtf(x * x + z * z) * 0.0625f;

                        x = xform_pos(node->obj, 0) - camera->eye[0];
                        z = xform_pos(node->obj, 2) - camera->eye[2];
                        /* the host's view detail (NEW; 1 = the ROM) widens the cull, never fog.value (sim state) */
                        if (fog.value * view_detail()->draw_distance_scale < sqrtf(x * x + z * z) - radius)
                            fog_culled = 1;
                    }
                    if (!fog_culled) {
                        dl_patch = gfx + 2;
                        gfx_emit_ptr(&gfx, G_DL << 24, dl_patch);
                        gfx_emit(&gfx, G_DL << 24 | 0x10000u, 0);
                        palette_cache.last_palette_table = 0;
                        pushed = 1;
                        gfx_state.last_texture = 0;
                        saved = total;
                        gfx_emit_ptr(&gfx, G_VTX << 24 | ((u32)(n + 1) & 0xFF) << 12 | ((u32)(n + 1) & 0x7F) << 1, corners);
                        gfx_emit(&gfx, G_CULLDL << 24, (u32)(n * 2) & 0xFFFF);
                        total = 0;
                    }
                }
                if (!fog_culled)
                    total = total + scene_node_model_draw(&gfx, parent, count, flags6, node, view, node->pal != NULL ? node->pal : pal);
            } else {
                more = 0;
            }
            if (node->child >= 0)
                total = total + scene_walk(&gfx, node, &ARRAY_AT(models, node->child), view, more == 1 ? count + 1 : count, node->sibling >= 0,
                                           (s32)((node->flags & NODE_MEASURE) | (u32)flags6), node->pal != NULL ? node->pal : pal);
            if (pushed) {
                pushed = 0;
                if (total == 0) {
                    gfx = dl_patch - 2;
                } else {
                    gfx_emit(&gfx, G_ENDDL << 24, 0);
                    gfx_patch_ptr(&dl_patch[-1], gfx);
                }
                dl_patch = NULL;
                total = total + saved;
                saved = 0;
            }
            if (more == 1) {
                if (total == 0)
                    gfx--;
                else
                    gfx_emit(&gfx, G_POPMTX << 24 | 0x380002u, 1 * 64);
            }
        } while (0);
    }
    *gp = gfx;
    return total;
}
