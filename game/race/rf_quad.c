/*
 * rf_quad — per-car ground quad draw task.
 *
 * rf_car_quad draws one car's ground quad. The physics object list calls it once
 * per view. It is hidden unless the player-arrows flag is set and bit 22 of the
 * game state is set, and in battle mode only under the car's record
 * test. NEW (online): a human player's car has none (its name tag marks it). The colour comes from the car kind and the player colour table. In battle
 * the corners come from the view's band table; otherwise they scale with the
 * distance to the car.
 *
 * ROM: 0x8008C884 (2048 bytes)
 * Native: the task is the CarSlot the car's slot table holds (index: the car, state: the view, handle: the polygon record); the car, its record, the view
 * and the split-screen layout are cars[], game_car[], views[], view_projections[] (the viewport records) and split_layout. The colour word and the four
 * corners are locals; the corner table is corner[]. The battle band constants are the marker_* roots of the spec.
 *
 */
#include "native/ptr_placeholders.h"
#include "render/car_native.h"
#include "race/race_seats.h"

void poly_record_set(s32 record, s32 count, const Vec3 *positions, u16 parameter, const u32 *color, u16 flags, s32 indexed);
f32 pp_atan2f(f32 y, f32 x);
f32 pp_vec3_length(const f32 *v);
void vec3_mul_mat3_signed(const f32 *vec, f32 *out, const f32 *mat);

_Static_assert(sizeof(QuadCorner) == sizeof(Vec3), "the corner table is an array of three-float vectors");

#define BATTLE 6            /* game mode of the battle arena */
#define PLAYER_KIND 2       /* Car.kind of a car driven from an input struct */
#define POLY_HIDDEN 0x8000  /* PolyRecord.flags: the record is not drawn */

/* the four corners go to the car's polygon record, one view's bit added to the flags */
static void quad_draw(const CarSlot *task, s32 view, const QuadCorner out[4], u32 colour, u32 flags_lo)
{
    poly_record_set(task->handle, 4, (const Vec3 *)out, 0, &colour, (u16)((1u << ((u32)view & 31u)) | flags_lo), 0);
}

/* the colour word with one of its four bytes (0 is the most significant) replaced */
static u32 colour_byte_set(u32 colour, s32 byte, u32 value)
{
    u32 shift = 24u - 8u * (u32)byte;

    return (colour & ~(0xFFu << shift)) | ((value & 0xFFu) << shift);
}

static u32 colour_byte_get(u32 colour, s32 byte)
{
    return (colour >> (24u - 8u * (u32)byte)) & 0xFFu;
}

static void car_quad(const CarSlot *task)
{
    s32 index = task->index;
    const CarData *rec = &ARRAY_AT(game_car, index);
    const Car *car = &ARRAY_AT(cars, index);
    s32 view_index = task->state;
    const View *view;
    u32 colour = quad_base_colour;
    s32 hide;
    s32 mode;
    f32 delta[3];
    QuadCorner out[4];
    s32 c;

    if (player_arrows == 0 || (s32)(gstate << 9) >= 0)
        hide = 1;
    else if (race_view_seat() >= 0 && index == race_view_car(view_index))
        hide = 1;   /* NEW (online): the car the view watches carries no marker (car_models_quads_create gives it one per view) */
    else if (race_view_is_set() && car->kind == PLAYER_KIND)
        hide = 1;   /* NEW (online): another player's car shows its name tag (render/name_tags.h) instead of the player arrow */
    else if (rec->clear == 0 && car->respawn < 0)
        hide = 0;
    else
        hide = game_mode == BATTLE;
    if (hide) {
        PolyRecord *poly = &ARRAY_AT(poly_records, task->handle);

        poly->flags = (u16)(poly->flags | POLY_HIDDEN);
        return;
    }
    mode = game_mode;
    if (mode == BATTLE && (rec->pl_flags & 1)) {
        s8 phase = (s8)rec->pl_armour_state;
        u8 alpha;

        if (phase == 1 || phase == 2)
            alpha = rec->pl_armour_alpha;
        else
            alpha = ARRAY_AT(quad_battle_alpha, (s32)(s8)rec->pl_fire_flash);
        colour = colour_byte_set(colour, 3, alpha);
        if (colour_byte_get(colour, 3) < 0x20)
            colour = colour_byte_set(colour, 3, 0x20);
    }
    if (car->kind == PLAYER_KIND) {
        s32 team = car->slot;
        const SlotQuadColor *row;

        if (mode == BATTLE)
            team = ARRAY_AT(team_table, team);
        row = race_seat_marker_colour(team);   /* players past four: new colours (race_seats.h) */
        colour = colour_byte_set(colour, 0, row->r);
        colour = colour_byte_set(colour, 1, row->g);
        colour = colour_byte_set(colour, 2, row->b);
        if (ARRAY_AT(los, car->slot * LOS_VIEWS + view_index) != 0 && !(colour_byte_get(colour, 3) < 0x71))
            colour = colour_byte_set(colour, 3, 0x70);
        if (mode == 2 && task->index > 0)
            colour = colour_byte_set(colour, 3, 0x80);
    } else {
        colour = colour_byte_set(colour, 0, quad_neutral_rgb[0]);
        colour = colour_byte_set(colour, 1, quad_neutral_rgb[1]);
        colour = colour_byte_set(colour, 2, quad_neutral_rgb[2]);
    }
    view = &ARRAY_AT(views, view_index);
    delta[0] = rec->pos[0] - view->eye[0];
    delta[1] = rec->pos[1] - view->eye[1];
    delta[2] = rec->pos[2] - view->eye[2];
    if (mode == BATTLE) {
        const ViewDesc *viewport = &ARRAY_AT(view_projections, view_index);
        f32 angle;
        f32 fovx = viewport->fovx;
        f32 fovy = viewport->fovy;
        f32 depth;
        f32 height_scale;
        f32 height_ref;
        f32 side = marker_side_fraction;
        f32 wide = 0.0f;
        f32 sweep = 0.0f;
        f32 shift = 0.0f;
        f32 lift;
        s32 first = 0;
        s32 band;           /* 0: the strip along the middle, 1: a side strip, 2: no strip */

        vec3_mul_mat3_signed(delta, &out[0].x, view->orientation);
        angle = pp_atan2f(-out[0].x, out[0].z);
        depth = marker_depth / fovx;
        if (!(split_layout < 2)) {
            height_scale = 16.5f;
            height_ref = fovy * 0.75f;
        } else {
            height_scale = 14.5f;
            height_ref = fovy * marker_height_ratio;
        }
        if (angle < -fovx * side && marker_left_far < angle) {
            wide = marker_side_width;
            sweep = -angle;
            first = 3;
            shift = (fovx * wide) * 19.0f;
            band = 1;
        } else if (angle < marker_left_limit) {
            sweep = angle + marker_left_wrap;
            band = 0;
        } else if (marker_right_limit < angle) {
            sweep = angle - marker_right_wrap;
            band = 0;
        } else if (fovx * side < angle && angle < marker_right_far) {
            wide = marker_right_width;
            first = 1;
            shift = (fovx * wide) * -19.0f;
            sweep = angle;
            band = 1;
        } else {
            band = 2;
        }
        if (band != 2) {
            if (band == 0) {
                wide = marker_centre_width;
                first = 0;
                shift = ((fovx * wide) * 19.0f * sweep) * wide;
                lift = (fovy * wide) * height_scale;
            } else {
                f32 numerator = ((fovy * wide) * height_scale) * (sweep - height_ref);
                f32 denominator = 1.0f / (marker_edge_ref - height_ref);

                lift = numerator * denominator;
            }
            for (c = 0; c < 4; c++) {
                QuadCorner *dst = &out[first];

                dst->x = corner[c].x + shift;
                dst->z = depth;
                dst->y = corner[c].y - lift;
                first = (first + 1) & 3;
            }
            quad_draw(task, view_index, out, colour, 0x3610u);
            return;
        }
    }
    /* non-battle (also the battle angles outside the three bands) */
    {
        f32 distance = pp_vec3_length(delta);
        f32 scale = distance / 25.0f;

        for (c = 0; c < 4; c++) {
            vec3_mul_mat3_signed(&corner[c].x, &out[c].x, view->mirror_rot);
            out[c].x = rec->pos[0] + out[c].x * scale;
            out[c].y = ((rec->pos[1] + out[c].y * scale) + scale) + 5.0f;
            out[c].z = rec->pos[2] + out[c].z * scale;
        }
        quad_draw(task, view_index, out, colour, game_mode == BATTLE ? 0x3600u : 0x1600u);
    }
}

void rf_car_quad(CarSlot *task, s32 a1)
{
    (void)a1;
    car_quad(task);
}
