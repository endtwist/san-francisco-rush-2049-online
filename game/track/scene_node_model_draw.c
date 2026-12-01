/*
 * scene_node_model_draw — draws a scene node: level-of-detail choice and display list commands.
 *
 * Chooses the model level from the distance to the camera and builds the node's display list: the
 * look-at lights of a node that faces the camera (NODE_FACE_CAMERA), the palette and texture load
 * (tex_tlut_load and render_display_list, shared with the rest of the render chain), the clip, prim and
 * env colours, the G_DL of the level's display list and the state it restores afterwards. Returns 1 when
 * the node was drawn. asin_acos_kernel is the same rational arcsine and arccosine approximation as in
 * game/math.
 *
 * The node and its parent are ModelRec records, the node's textures, palette, rect and clip typed pointers
 * (NlTexture, NlPalette, DlRect), the model of the node an NlModel record of the loader (its levels: texture
 * word, flags, switch distance, display list), the display-list cursor a GfxCmd pointer, the frame block the
 * FrameHead the cursor's list belongs to. The clip rectangle of a node that faces the camera is a local that
 * the node points at until the node is done. The position of a node is read from the transform its obj names.
 * The original read a position vector it had not written when `count` was 2 or more and the distance test ran;
 * the vector is zero there.
 *
 * ROM: 0x8009C8F0 (2900 bytes)  scene_node_model_draw
 */
#include <math.h>
#include "native/types.h"
#include "native/array_bounds.h"
#include "native/gbi.h"
#include "native/gfx3d.h"
#include "native/loaders/nl_objs.h"
#include "render/scene_native.h"
#include "native/layout.h"
#include "render/view_detail.h"
#include "render/ghost_car.h"   /* car_bodies_model_skipped */
f32 pp_atan2f(f32 y, f32 x);


s32 scene_node_model_draw(GfxCmd **gp, const ModelRec *parent, s32 count, s32 flag, ModelRec *node, s32 view, const NlPalette *pal);
void render_display_list(GfxCmd **gp, const NlTexture *tex, const DlRect *rect, const DlRect *clip, const NlPalette *palettes);
void tex_tlut_load(GfxCmd **gfxp, const NlPalette *palette);
f32 asin_acos_kernel(f32 x, s32 flag);
f32 pp_vec3_normalize(f32 *v);
void pp_gfx_lookat_build(GuLookAt *l, f32 xEye, f32 yEye, f32 zEye, f32 xAt, f32 yAt, f32 zAt, f32 xUp, f32 yUp, f32 zUp);

#define NODE_LEVEL_FORCED 4u            /* node flag: the level is the low two bits of the flags */
#define NODE_MEASURE 8u                 /* node flag: always measure the distance */
#define NODE_PRIM_COLOR 8192u           /* node flag: set the prim colour */
#define NODE_ENV_COLOR 16384u           /* node flag: set the env colour */
#define NODE_FACE_CAMERA 524288u        /* node flag: the node faces the camera (look-at lights, a clip rectangle that follows the view direction) */
#define NODE_FADE_OUT 2097152u              /* node flag: the prim alpha fades out between 24 and 80 feet */

#define LEVEL_TEXTURE_LOAD 1u           /* level flag: load the node's texture */
#define LEVEL_PALETTE_RELOAD 2u         /* level flag: forget the palette loaded last, load the parent's */
#define LEVEL_PRIM_COLOR 4u             /* level flag: set the prim colour */
#define LEVEL_GEOMETRY 16u              /* level flag: geometry mode bit 0x20000 around the draw */
#define LEVEL_OWN_TEXTURE 32768u        /* level flag: the level names its own texture (tex) */

/* the display list of a level: the list object, or (no object) the verbatim address word the model holds for an unused level */
static void emit_level_list(GfxCmd **gp, const NlModelLevel *level)
{
    if (level->dl != NULL)
        gfx_emit_ptr(gp, G_DL << 24, level->dl);
    else
        gfx_emit(gp, G_DL << 24, level->raw_dl);
}

s32 scene_node_model_draw(GfxCmd **gp, const ModelRec *parent, s32 count, s32 flag, ModelRec *node, s32 view, const NlPalette *pal)
{
    GfxCmd *gfx = *gp;
    const model_tabs_t *list = &ARRAY_AT(model_tabs, node->id >> 10);
    const NlModel *set;
    const View *camera;
    s32 lod;
    s32 drawn = 0;
    const NlPalette *pals;
    u8 alpha;
    f32 offset[3] = { 0.0f, 0.0f, 0.0f };
    f32 x;
    f32 y;
    f32 z;
    DlRect clip_rect;

    set = &list->ptr[node->id & 1023];   /* the original reads the record without a test of the list's count */
    lod = set->nlevels - 1;
    if (node->flags & NODE_LEVEL_FORCED) {
        lod = (s32)(node->flags & 3);
        if (lod == 0)
            track_render.last_distance = 0.0f;
        else
            track_render.last_distance = ARRAY_AT(set->level, lod - 1).dist;
    } else if ((ARRAY_AT(set->level, lod).dist != 0.0f && !(node->flags & (256u << (view & 31))) && !flag) || (node->flags & NODE_MEASURE)) {
        if (count < 2) {
            camera = &ARRAY_AT(views, view);
            if (count > 0) {
                offset[0] = xform_pos(parent->obj, 0) + xform_pos(node->obj, 0) - camera->eye[0];
                offset[1] = xform_pos(parent->obj, 1) + xform_pos(node->obj, 1) - camera->eye[1];
                offset[2] = xform_pos(parent->obj, 2) + xform_pos(node->obj, 2) - camera->eye[2];
            } else {
                offset[0] = xform_pos(node->obj, 0) - camera->eye[0];
                offset[1] = xform_pos(node->obj, 1) - camera->eye[1];
                offset[2] = xform_pos(node->obj, 2) - camera->eye[2];
            }
        }
        x = offset[0];
        y = offset[1];
        z = offset[2];
        track_render.last_distance = sqrtf((x * x + y * y) + z * z);
    }
    if (node->flags & (256u << (view & 31))) {
        car_bodies_model_skipped(node, view);
        return 0;
    }
    /* the host's view detail (NEW; 1 and 1 = the ROM): this runs only in the view pass (render_view -> scene_walk) */
    const ViewDetail *detail = view_detail();
    if (ARRAY_AT(set->level, lod).dist != 0.0f
        && ARRAY_AT(set->level, lod).dist * node->scaleA * detail->draw_distance_scale < track_render.last_distance) {
        car_bodies_model_skipped(node, view);   /* NEW: tests (render/ghost_car.h); nothing else changes */
        return 0;
    }
    if (node->flags & NODE_LEVEL_FORCED) {
        lod = (s32)(node->flags & 3);
        if (lod >= set->nlevels)
            lod = set->nlevels - 1;
    } else if (lod > 0) {
        while (lod != 0 && track_render.last_distance < ARRAY_AT(set->level, lod - 1).dist * node->scaleA * detail->lod_distance_scale)
            lod--;
    }
    if (ARRAY_AT(set->level, lod).dl == NULL && ARRAY_AT(set->level, lod).raw_dl == 0) {
        car_bodies_model_skipped(node, view);
        return 0;
    }
    camera = &ARRAY_AT(views, view);
    if (node->flags & NODE_FACE_CAMERA) {
        GuLookAt *lights = gfx3d_lookat_slot();   /* the frame block's next look-at record (native/gfx3d.h) */
        f32 direction[3];
        f32 yaw;
        f32 pitch;

        if (lights == NULL)   /* the frame's look-at records are all taken: the node is not drawn */
            return 0;

        pp_gfx_lookat_build(lights, -camera->eye[0], camera->eye[1], camera->eye[2], -track_render.node_obj_pos[0],
                            track_render.node_obj_pos[1], track_render.node_obj_pos[2], 0.0f, 1.0f, 0.0f);
        gfx_emit_ptr(&gfx, G_MOVEMEM << 24 | 0x8000Au, &lights->l[0]);
        gfx_emit_ptr(&gfx, G_MOVEMEM << 24 | 0x8030Au, &lights->l[1]);
        gfx_emit(&gfx, G_GEOMETRYMODE << 24 | 0xFFFFFFu, 0x40000u);
        track_render.lookat_count = (s8)(track_render.lookat_count + 1);
        gfx_emit(&gfx, G_GEOMETRYMODE << 24 | 0xFEFFFFu, 0);
        gfx_emit(&gfx, G_RDPPIPESYNC << 24, 0);
        gfx_emit(&gfx, G_SETOTHERMODE_H << 24 | 0xA01u, 0);
        if (ARRAY_AT(node->tex, lod) != NULL) {
            gfx_emit(&gfx, G_TEXTURE << 24 | 2, ((u32)(ARRAY_AT(node->tex, lod)->width << 7) & 0xFFFF) << 16 | ((u32)(ARRAY_AT(node->tex, lod)->height << 6) & 0xFFFF));
        }
        direction[0] = track_render.node_obj_pos[0] - camera->eye[0];
        direction[1] = track_render.node_obj_pos[1] - camera->eye[1];
        direction[2] = track_render.node_obj_pos[2] - camera->eye[2];
        pp_vec3_normalize(direction);
        yaw = pp_atan2f(direction[0], direction[2]);
        clip_rect.x0 = pp_f2i_u16(-yaw * 1303.7972f + 6144.0f);
        pitch = asin_acos_kernel(direction[1], 0);
        clip_rect.y0 = pp_f2i_u16(-pitch * 1303.7972f + 2048.0f);
        clip_rect.x1 = (u16)(clip_rect.x0 + 4064);
        clip_rect.y1 = (u16)(clip_rect.y0 + 2016);
        node->clip = &clip_rect;
    }
    if (ARRAY_AT(set->level, lod).flags & LEVEL_GEOMETRY)
        gfx_emit(&gfx, G_GEOMETRYMODE << 24 | 0xFFFFFFu, 0x20000u);
    if (node->pal != NULL)
        tex_tlut_load(&gfx, node->pal);
    if (ARRAY_AT(set->level, lod).flags & LEVEL_TEXTURE_LOAD) {
        pals = node->pal != NULL ? NULL : ARRAY_AT(palette_tabs, node->id >> 10).pal;
        if (ARRAY_AT(node->tex, lod) != NULL) {
            render_display_list(&gfx, ARRAY_AT(node->tex, lod), node->rect, node->clip, pals);
        } else if (ARRAY_AT(set->level, lod).flags & LEVEL_OWN_TEXTURE) {
            u16 own = ARRAY_AT(set->level, lod).tex;

            render_display_list(&gfx, &ARRAY_AT(texture_tabs, own >> 10).first[own & 1023], node->rect, node->clip, pals);
        }
    } else if (node->clip != NULL) {
        gfx_emit(&gfx, G_SETTILESIZE << 24 | ((u32)(node->clip->x0 >> 3) & 0xFFF) << 12 | ((u32)(node->clip->y0 >> 3) & 0xFFF),
                 ((u32)(node->clip->x1 >> 3) & 0xFFF) << 12 | ((u32)(node->clip->y1 >> 3) & 0xFFF));
    } else if (node->rect != NULL) {
        gfx_emit(&gfx, G_SETTILESIZE << 24 | ((u32)(node->rect->x0 >> 3) & 0xFFF) << 12 | ((u32)(node->rect->y0 >> 3) & 0xFFF),
                 ((u32)(node->rect->x1 >> 3) & 0xFFF) << 12 | ((u32)(node->rect->y1 >> 3) & 0xFFF));
    }
    if ((ARRAY_AT(set->level, lod).flags & LEVEL_PRIM_COLOR) || (node->flags & NODE_PRIM_COLOR)) {
        alpha = node->alpha;
        if ((node->flags & NODE_FADE_OUT) && track_render.last_distance > 24.0f) {
            if (track_render.last_distance > 8.0e1f)
                alpha = 0;
            else
                alpha = pp_f2i_u8(((f32)(s32)alpha * (8.0e1f - track_render.last_distance)) / 56.0f);
        }
        gfx_emit(&gfx, G_SETPRIMCOLOR << 24, (node->v3C & 0xFFFFFF00u) | alpha);
    }
    if (node->flags & NODE_ENV_COLOR)
        gfx_emit(&gfx, G_SETENVCOLOR << 24, node->texture1);
    emit_level_list(&gfx, &ARRAY_AT(set->level, lod));
    if (scene_ortho_state == 0) {
        gfx_emit(&gfx, G_SETOTHERMODE_H << 24 | 0x1001u, 0x8000u);
        scene_ortho_state = 1;
    }
    if (ARRAY_AT(set->level, lod).flags & LEVEL_PALETTE_RELOAD) {
        palette_cache.last_palette_table = 0;
        if (pal != NULL)
            tex_tlut_load(&gfx, pal);
    }
    drawn = 1;
    if (node->flags & NODE_FACE_CAMERA) {
        gfx_emit(&gfx, G_RDPPIPESYNC << 24, 0);
        gfx_emit(&gfx, G_SETOTHERMODE_H << 24 | 0xA01u, 0x100000u);
        gfx_emit(&gfx, G_GEOMETRYMODE << 24 | 0xFFFFFFu, 0x10000u);
        gfx_emit(&gfx, G_TEXTURE << 24 | 2, 0xFFFFFFFFu);
        gfx_emit(&gfx, G_GEOMETRYMODE << 24 | 0xFBFFFFu, 0);
        node->clip = NULL;
    }
    if (ARRAY_AT(set->level, lod).flags & LEVEL_GEOMETRY)
        gfx_emit(&gfx, G_GEOMETRYMODE << 24 | 0xFDFFFFu, 0);
    *gp = gfx;
    return drawn;
}
