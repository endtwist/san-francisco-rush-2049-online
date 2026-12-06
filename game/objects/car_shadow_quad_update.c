/*
 * car_shadow_quad_update — per-frame update of the car's ground quad.
 *
 * Visual record callback (v = the car's slot record, op = 0 frees it: the polygon record of its handle is released). Otherwise the quad
 * is hidden (flag 0x8000 set) when the wheel air distances differ by more than 20, when the car's hidden byte is set, or in related
 * states. If it is shown, the four corners start at the car's tire positions lowered by the air distance (clamped at 0) plus a margin up
 * to 2, are stretched by a per-body-type scale table (car_shadow_stretch, 16 bytes per body type, type 13 when car flag 16 is set), and are
 * passed to poly_record_set. The shadow alpha is 255 minus the mean air distance times 8 (clamped to 20..255), at most 192. The car's
 * player bit in the record flags is cleared or set according to the car state bytes view_slot and render_state.
 *
 * Native: the record is the CarSlot of the car (its handle is the polygon record, its index the car), the car and its model are
 * game_car[] and cars[]; the corners are a local array and the colour word is assembled from the bytes of the model and car_shadow_alpha.
 *
 * ROM: 0x8008D120 (1424 bytes)
 */
#include "native/track_b5.h"
#include "native/ptr_placeholders.h"
#include "native/array_bounds.h"
#include "race/car_view_smooth.h"
void poly_record_free(s32 record);
void poly_record_set(s32 record, s32 count, const Vec3 *positions, u16 parameter, const u32 *color, u16 flags, s32 indexed);

void car_shadow_quad_update(CarSlot *v, s16 op);

void car_shadow_quad_update(CarSlot *v, s16 op)
{
    u32 colour;                         /* the colour word of the shadow polygon: RGB bytes of the model, alpha in the last byte (car_shadow_alpha) */
    f32 wd[4];                          /* the wheel air distances, clamped at 0 */
    f32 quad[4][3];
    f32 d1;
    f32 offset;
    f32 fscale;
    f32 bscale;
    f32 len;
    s16 i;
    s16 whl;
    s32 body;
    s32 car;
    Car *m;
    CarData *gc;
    PolyRecord *poly;
    const car_shadow_stretch_t *scale;

    if (op == 0) {
        if (v->handle >= 0)
            poly_record_free((s32)v->handle);
        v->cb = 0;
        v->handle = -1;
        return;
    }
    car = (s32)(v->index);
    gc = &ARRAY_AT(game_car, car);
    m = &ARRAY_AT(cars, car);
    poly = &ARRAY_AT(poly_records, v->handle);
    d1 = m->airdist[3] - m->airdist[1];
    offset = m->airdist[2] - m->airdist[0];
    fscale = m->airdist[1] - m->airdist[0];
    bscale = m->airdist[3] - m->airdist[2];
    if (fabsf(d1) > (f32)20 || fabsf(offset) > (f32)20 || fabsf(fscale) > (f32)20 || fabsf(bscale) > (f32)20 || gc->hidden != 0
        || m->respawn > -1 || (gc->flags & 8) || cheat_invisible_car != 0 || m->hide_car) {
        poly->flags = (u16)(poly->flags | 32768);
        return;
    }
    for (d1 = (f32)(i = 0); i < 4; i++) {
        wd[i] = m->airdist[i];
        d1 = d1 + wd[i];
        if (wd[i] < 0.0f)
            wd[i] = 0.0f;
    }
    d1 = d1 * 0.25f;
    for (i = 0; i < 4; i++) {
        f32 *tp[3];

        whl = (s16)(i < 2 ? (s32)i : 5 - i);
        car_tirepos(gc, whl, tp);
        offset = wd[whl] > 1.0e1f ? 2.0f : wd[whl] * 0.1f + 1.0f;
        quad[i][0] = *tp[0];
        quad[i][1] = (*tp[1] - wd[whl]) + offset;
        quad[i][2] = *tp[2];
        car_view_smooth_point(car, quad[i], quad[i]);   /* NEW (online): under the car where it is drawn (race/car_view_smooth.h) */
    }
    if (gc->flags & 16)
        body = 13;
    else
        body = m->car_type;
    scale = &ARRAY_AT(car_shadow_stretch, body);
    fscale = scale->front_width_scale;
    bscale = scale->rear_width_scale;
    for (i = 0; i < 3; i++) {
        len = quad[0][i] - quad[1][i];
        quad[0][i] = quad[0][i] + len * fscale;
        quad[1][i] = quad[1][i] - len * fscale;
        len = quad[3][i] - quad[2][i];
        quad[3][i] = quad[3][i] + len * bscale;
        quad[2][i] = quad[2][i] - len * bscale;
    }
    fscale = scale->front_length_scale;
    bscale = scale->rear_length_scale;
    for (i = 0; i < 3; i++) {
        len = quad[0][i] - quad[3][i];
        quad[0][i] = quad[0][i] + len * fscale;
        quad[3][i] = quad[3][i] - len * bscale;
        len = quad[1][i] - quad[2][i];
        quad[1][i] = quad[1][i] + len * fscale;
        quad[2][i] = quad[2][i] - len * bscale;
    }
    poly->flags = (u16)(poly->flags & 32767);
    car_shadow_alpha = pp_f2i_u8(255.0f - (d1 * 8.0f < 2.0e1f ? 2.0e1f : (d1 * 8.0f > 255.0f ? 255.0f : d1 * 8.0f)));
    if (car_shadow_alpha > 192)
        car_shadow_alpha = 192;
    i = gc->view_slot;
    if (i >= 0 && (gc->render_state == 0 || gc->render_state == 1)) {
        i = (s16)~(1 << i);
        poly->flags = (u16)(i & poly->flags);
    } else {
        poly->flags = (u16)(poly->flags | 15);
    }
    colour = ((u32)shadow_color_and_boxes.shadow_color_rg << 16) | ((u32)shadow_color_and_boxes.shadow_color_b << 8) | car_shadow_alpha;
    poly_record_set((s32)v->handle, 4, (const Vec3 *)quad, 0, &colour, 0, 0);
}
