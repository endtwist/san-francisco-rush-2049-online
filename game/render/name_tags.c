/*
 * name_tags — the other human players' names over their cars in an online match (NEW, the online version; render/name_tags.h).
 *
 * name_tags_view_collect runs in render_view right after the scene walk, while the cars' root nodes hold the pose their bodies were just
 * drawn at: it projects the point above each tagged car's roof through the view's camera exactly as render_view sets it up (the eye-relative
 * world position times 16, the identity with x negated unless mirrored, guLookAtF of the camera's forward and up, guPerspectiveF of the view,
 * the viewport) and keeps the screen position, depth and alpha. name_tags_draw emits the kept tags into the 2D list before the HUD's sprites,
 * through the game's own text path: the font, the colour (its alpha is the fade), the text depth for the high-quality view.
 */
#include "render/name_tags.h"
#include "render/ghost_car.h"
#include "render/scene_native.h"
#include "render/view_detail.h"
#include "race/race_seats.h"
#include "native/lib.h"
#include "native/array_bounds.h"
#include "frontend/text_native.h"
#include "native/gfx2d.h"
#include <math.h>
#include <string.h>

s32 pp_text_font_set(s32 selection);
void pp_text_lock_acquire(void);
void pp_text_lock_release(void);
void pp_text_depth_set(f32 value);
void pp_text_mode_set(u32 first, u32 second);
void pp_set_text_rgba(u8 a, u8 b, u8 c, u8 d);
void pp_text_draw(s16 x, s16 y, const u8 *object);
void pp_ui_draw_flags_clear(u32 mask);
s32 pp_text_width(const u8 *str, s16 maxlen);
s16 pp_text_line_height(void);

#define NAME_TAG_FONT 0xC             /* the HUD's small font (the stunt HUD's, the online stunt board's) */
#define NAME_TAG_LIFT 3.0f            /* the anchor above the car's root position, world units: a little above the roof */
#define NAME_TAG_GAP_PX 2             /* screen pixels between the anchor and the text's bottom */
#define NAME_TAG_FULL_DISTANCE 90.0f  /* fully opaque up to this distance from the camera, world units */
#define NAME_TAG_GONE_DISTANCE 330.0f /* faded to NAME_TAG_FAR_ALPHA from here on */
#define NAME_TAG_FAR_ALPHA 110        /* a far player's tag stays, faint: the online match has no player arrows (race/rf_quad.c) */
#define NAME_TAG_DEPTH_TOWARD 10.0f   /* the depth compared is this much nearer the camera than the anchor: the car's own body never hides it */
#define NAME_TAG_DEPTH_MAX 32767.0f   /* primitive depth: window depth (0 near .. 1 far) in 15 bits, as the renderers compare it */
#define NAME_TAG_OUTLINE_ALPHA 0.75f  /* the outline's alpha relative to the text's */
/* The mark of a tag's draws for the hosts' renderers (Rush2049-Win/src/hle_widescreen.c, RHLEWidescreen.swift): other mode H bits 4 to 7, the
 * colour and alpha dither, which the renderers do not model and the game never sets, as G_CD_NOISE | G_AD_NOTPATTERN. A texture rectangle so
 * marked belongs to a point of the 3D view (the widescreen layout moves it with its view, not with the HUD); 0 again after the tags. */
#define NAME_TAG_MARK_CMD 0xE3001803u   /* G_SETOTHERMODE_H, shift 4, length 4 */
#define NAME_TAG_MARK 0x90u

typedef struct NameTag {
    s16 player;      /* the human player (race_seat_name), -1 for an AI car (RUSH_NAME_TAGS=all) */
    s16 car;
    s16 x, y;        /* the anchor on the framebuffer, pixels */
    u16 depth;       /* the text depth (0: not depth tested) */
    u8 alpha;
    f32 distance;
} NameTag;

/* this machine's tags: a view region (race/view_state.c) */
static struct {
    s32 disabled;      /* the page's "Show player names" turned off (on by default) */
    s32 every_car;     /* RUSH_NAME_TAGS=all: every other racing car, without a view seat (tests on a local game) */
    s32 count[NAME_TAG_VIEWS];
    NameTag tags[NAME_TAG_VIEWS][RACE_SEATS];
    s32 drawn_count[NAME_TAG_VIEWS];   /* the tags name_tags_draw drew last frame (name_tags_state) */
} name_tags;

void name_tags_region(const void **p, size_t *n)
{
    *p = &name_tags;
    *n = sizeof name_tags;
}

void name_tags_set(int on) { name_tags.disabled = !on; }
int name_tags_enabled(void) { return !name_tags.disabled; }
void name_tags_every_car_set(int on) { name_tags.every_car = on != 0; }

/* the clip position of a world point through view `view`'s camera as render_view sets it up; 0 when the point is at or behind the eye */
static s32 view_project(s32 view, const f32 point[3], f32 clip[4])
{
    const ViewDesc *cam = &ARRAY_AT(view_projections, view);
    const View *camera = &ARRAY_AT(views, view);
    const f32 *o = camera->orientation;
    f32 sign = mirror_b.mirrored ? 1.0f : -1.0f;   /* the identity's x (render_view: -1 unless mirrored) and the look-at's x */
    f32 look[4][4], proj[4][4], rel[4], eye_space[4];
    s32 i, j;

    lib_guLookAtF(look, 0.0f, 0.0f, 0.0f, sign * o[6], o[7], o[8], sign * o[3], o[4], o[5]);
    lib_guPerspectiveF(proj, NULL, cam->fovy * 57.295776f, cam->aspect, cam->near * 16.0f, cam->fog * 16.0f, 1.0f);
    rel[0] = sign * (point[0] - camera->eye[0]) * 16.0f;
    rel[1] = (point[1] - camera->eye[1]) * 16.0f;
    rel[2] = (point[2] - camera->eye[2]) * 16.0f;
    rel[3] = 1.0f;
    for (j = 0; j < 4; j++) {   /* row vectors, as the N64's matrices: v * M */
        eye_space[j] = 0.0f;
        for (i = 0; i < 4; i++)
            eye_space[j] += rel[i] * look[i][j];
    }
    for (j = 0; j < 4; j++) {
        clip[j] = 0.0f;
        for (i = 0; i < 4; i++)
            clip[j] += eye_space[i] * proj[i][j];
    }
    return clip[3] > cam->near * 16.0f;
}

/* the alpha of a tag at `distance` from the camera: 255 near, NAME_TAG_FAR_ALPHA from NAME_TAG_GONE_DISTANCE on */
static u8 distance_alpha(f32 distance)
{
    f32 a;

    if (distance <= NAME_TAG_FULL_DISTANCE)
        return 255;
    if (distance >= NAME_TAG_GONE_DISTANCE)
        return NAME_TAG_FAR_ALPHA;
    a = 1.0f - (distance - NAME_TAG_FULL_DISTANCE) / (NAME_TAG_GONE_DISTANCE - NAME_TAG_FULL_DISTANCE);
    return (u8)(NAME_TAG_FAR_ALPHA + a * a * (255.0f - NAME_TAG_FAR_ALPHA));   /* eased: it stays readable longer, then settles */
}

void name_tags_view_collect(int view)
{
    const ViewDesc *cam;
    const View *camera;
    s32 viewer, car, car_count;

    if (view < 0 || view >= NAME_TAG_VIEWS)
        return;
    name_tags.count[view] = 0;
    if (name_tags.disabled || (race_view_seat() < 0 && !name_tags.every_car) || mirror_a)
        return;
    cam = &ARRAY_AT(view_projections, view);
    camera = &ARRAY_AT(views, view);
    if (cam->ortho || cam->bounds == NULL)
        return;
    viewer = race_view_car(view);
    if (viewer >= 0 && viewer < RACE_SEATS && ARRAY_AT(finished, viewer).controller != 0)
        return;   /* the view's car finished: the finish camera circles it */
    car_count = race_car_slots();
    for (car = 0; car < car_count && car < RACE_SEATS; car++) {
        s32 player = race_player_of_car(car);
        s32 root;
        const Xform *pose;
        f32 anchor[3], toward[3], clip[4], dx, dy, dz, distance, sx, sy;
        u8 alpha;
        NameTag *tag;

        if (car == viewer || (player < 0 && !name_tags.every_car))
            continue;
        root = car_body_drawn_root(car, view);
        pose = root >= 0 ? SCENE_NODE(root).obj : NULL;
        if (pose != NULL) {
            anchor[0] = pose->pos_x;
            anchor[1] = pose->pos_y + NAME_TAG_LIFT;
            anchor[2] = pose->pos_z;
        } else if (player >= 0 && ARRAY_AT(game_car, car).clear == 0 && ARRAY_AT(cars, car).respawn < 0) {
            /* a racing player's car this view does not draw (past the draw distance, a grace period's blink step): the tag stays where
             * the car is, as the player arrow it replaces online did (race/rf_quad.c) */
            anchor[0] = ARRAY_AT(game_car, car).pos[0];
            anchor[1] = ARRAY_AT(game_car, car).pos[1] + NAME_TAG_LIFT;
            anchor[2] = ARRAY_AT(game_car, car).pos[2];
        } else
            continue;
        dx = anchor[0] - camera->eye[0];
        dy = anchor[1] - camera->eye[1];
        dz = anchor[2] - camera->eye[2];
        distance = sqrtf(dx * dx + dy * dy + dz * dz);
        alpha = distance_alpha(distance);
        if (alpha == 0 || !view_project(view, anchor, clip))
            continue;
        sx = cam->nearz + clip[0] / clip[3] * cam->w * 0.5f;   /* render_view's viewport: scale w/2 and h/2, centre (nearz, farz) */
        sy = cam->farz - clip[1] / clip[3] * cam->h * 0.5f;
        if (sx < (f32)cam->bounds->left || sx > (f32)cam->bounds->right || sy < (f32)cam->bounds->top || sy > (f32)cam->bounds->bottom)
            continue;
        tag = &name_tags.tags[view][name_tags.count[view]++];
        tag->player = (s16)player;
        tag->car = (s16)car;
        tag->x = (s16)lrintf(sx);
        tag->y = (s16)lrintf(sy);
        tag->alpha = alpha;
        tag->distance = distance;
        tag->depth = 0;
        /* the high-quality view: a near tag is depth tested; past NAME_TAG_FULL_DISTANCE it shows through the scenery, as the player arrow
         * it replaces online did (race/rf_quad.c), so a player out of sight is still found */
        if (view_detail()->draw_distance_scale > 1.0f && distance > NAME_TAG_DEPTH_TOWARD && distance <= NAME_TAG_FULL_DISTANCE) {
            f32 k = NAME_TAG_DEPTH_TOWARD / distance, z;

            toward[0] = anchor[0] - dx * k;
            toward[1] = anchor[1] - dy * k;
            toward[2] = anchor[2] - dz * k;
            if (view_project(view, toward, clip)) {
                z = (clip[2] / clip[3] * 0.5f + 0.5f) * NAME_TAG_DEPTH_MAX;
                tag->depth = (u16)(z < 1.0f ? 1.0f : z > NAME_TAG_DEPTH_MAX ? NAME_TAG_DEPTH_MAX : z);
            }
        }
    }
}

/* the name a tag shows: the player's racer name in upper case (an AI car with RUSH_NAME_TAGS=all: CAR and its slot) */
static void tag_name(u8 *out, const NameTag *tag)
{
    const u8 *name = tag->player >= 0 ? race_seat_name(tag->player) : NULL;
    s32 i = 0;

    if (name != NULL)
        for (; i < SEAT_NAME_LEN && name[i] != 0; i++)
            out[i] = (u8)(name[i] >= 'a' && name[i] <= 'z' ? name[i] - 'a' + 'A' : name[i]);
    else {
        memcpy(out, "CAR ", 4);
        i = 4;
        if (tag->car >= 10)
            out[i++] = (u8)('0' + tag->car / 10);
        out[i++] = (u8)('0' + tag->car % 10);
    }
    out[i] = 0;
}

void name_tags_draw(void)
{
    static const s8 outline[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
    s32 view, i, k, old_font, line, any = 0;
    u32 old_justify = justify, old_justify_v = justify_v;
    f32 old_depth = text_depth.depth;
    u32 old_color = text.color;
    u32 old_draw_flags = ui_draw_flags;
    u8 name[SEAT_NAME_LEN + 1];

    for (view = 0; view < NAME_TAG_VIEWS; view++) {
        name_tags.drawn_count[view] = 0;
        any |= name_tags.count[view];
    }
    if (!any)
        return;
    pp_text_lock_acquire();
    old_font = pp_text_font_set(NAME_TAG_FONT);
    pp_text_lock_release();
    line = pp_text_line_height();
    pp_text_mode_set(1, 0);   /* centred on x; y is the text's top */
    gfx2d_emit(NAME_TAG_MARK_CMD, NAME_TAG_MARK);
    for (view = 0; view < NAME_TAG_VIEWS; view++) {
        for (i = 0; i < name_tags.count[view]; i++) {
            const NameTag *tag = &name_tags.tags[view][i];
            s32 y = tag->y - NAME_TAG_GAP_PX - line;

            tag_name(name, tag);
            /* depth > 0 emits at once with the primitive depth compared; 0 emits at once with none */
            pp_text_depth_set(tag->depth > 0 ? (f32)tag->depth : 0.0f);
            pp_set_text_rgba(0, 0, 0, (u8)((f32)tag->alpha * NAME_TAG_OUTLINE_ALPHA));
            for (k = 0; k < 4; k++)
                pp_text_draw((s16)(tag->x + outline[k][0]), (s16)(y + outline[k][1]), name);
            pp_set_text_rgba(255, 255, 255, tag->alpha);
            pp_text_draw((s16)tag->x, (s16)y, name);
            name_tags.drawn_count[view]++;
        }
    }
    gfx2d_emit(NAME_TAG_MARK_CMD, 0);
    pp_set_text_rgba((u8)(old_color >> 24), (u8)(old_color >> 16), (u8)(old_color >> 8), (u8)old_color);
    pp_text_depth_set(old_depth);
    if (!(old_draw_flags & 16))
        pp_ui_draw_flags_clear(16);   /* the primitive depth off again for the HUD's sprites */
    justify = old_justify;
    justify_v = old_justify_v;
    pp_text_lock_acquire();
    pp_text_font_set(old_font);
    pp_text_lock_release();
}

int name_tags_state(int view, int *out, int max)
{
    int i, n;

    if (view < 0 || view >= NAME_TAG_VIEWS) {
        out[0] = 0;
        return 0;
    }
    n = name_tags.drawn_count[view] < max ? name_tags.drawn_count[view] : max;
    out[0] = n;
    for (i = 0; i < n; i++) {
        const NameTag *tag = &name_tags.tags[view][i];
        int *o = &out[1 + i * NAME_TAG_FIELDS];

        o[0] = tag->player;
        o[1] = tag->x;
        o[2] = tag->y;
        o[3] = tag->alpha;
        o[4] = tag->depth;
        o[5] = (s32)tag->distance;
    }
    return n;
}
