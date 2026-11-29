/*
 * AnimateTraffic — blit callback of the other-car markers.
 *
 * AnimID gives the viewing player (bits 8..11) and the tracked slot (bits 0..3). Hidden when the viewer is beyond the player count, in the debug
 * state, with fewer than two players, with the option scene_misc_state.radar_on off, when the viewer's car is finished, when the slot has no car in
 * the game, or when a non-viewer car is not tracked (race_car_tracked). Otherwise it scales the marker from the blit width and places it for that
 * viewer. The blit is a Blit record, the cars are cars[] / game_car[], the viewer anchor is radar_anchor[players - 1] and the radar size radar_w /
 * radar_h; the relative position and its image in the viewer's frame are locals.
 *
 * ROM: 0x80108F40 (1320 bytes)
 */
#include "native/types.h"
#include <string.h>
#include "native/array_bounds.h"
#include "native/array_idx.h"
#include <string.h>
#include "hud/blit_native.h"
#include "race/race_seats.h"

void mat3_mul_vec3(const f32 *vec, f32 *out, const f32 *mat);   /* math/mat3_mul_vec3.c */
s32 race_car_tracked(s32 slot);                                 /* race/race_car_tracked.c */

/* the high halfword of a 32-bit value (the halfword the original reads at an aligned word) */
static s16 high_half(u32 w) { return (s16)(w >> 16); }
static u32 f32_bits(f32 v) { u32 w; memcpy(&w, &v, 4); return w; }

/* Is the slot's car in the game? The marker table names slots 0..15 (the radar draws one marker per descriptor), past the end of cars[]: the original
 * reads the halfword at the in-game offset (0x7C8) of the 2056-byte car record `slot` from cars[0], which for slots 6..15 lies in the state that follows
 * the array. That state is read here as the typed member at the same place: slots 6..12 fall in level_objects[], 13 in rank_weights[], 14 in
 * name_table_ages[], 15 in zlib_dist_code[] (each read is the halfword at the start of that member). */
static s16 in_game_word(s16 slot)
{
    switch (slot) {
    case 6: return level_objects[17].texture;
    case 7: return level_objects[36].model;
    case 8: return high_half(f32_bits(level_objects[54].pos[0]));
    case 9: return high_half((u32)level_objects[72].handle);
    case 10: return high_half(f32_bits(level_objects[91].uv[1]));
    case 11: return high_half(f32_bits(level_objects[109].pos[2]));
    case 12: return high_half(f32_bits(level_objects[127].age));
    case 13: return high_half(rank_weights[7].distance);
    case 14: return (s16)name_table_ages[8];
    case 15: return (s16)(((u32)zlib_dist_code[48].code << 8) | zlib_dist_code[49].code);
    default: return 0;                  /* (no other slot: the descriptor keeps 4 bits) */
    }
}

static s32 slot_in_game(s16 slot)
{
    if (slot >= 0 && slot < race_car_slots())   /* a match of more than six cars: cars 6 .. 15 are seats (race_seats.h) */
        return ARRAY_AT(cars, slot).in_game != 0;
    return in_game_word(slot) != 0;
}

static s32 pp_Hidden(Blit *blt, s32 hide)
{
    if (hide != blt->hide) {
        blt->hide = (s8)hide;
        pp_UpdateBlit(blt);
    }
    return blt->hide;
}

s32 pp_AnimateTraffic(Blit *blt)
{
    s32 view;
    s16 slot;
    s32 width;
    s32 height;
    f32 scale;
    f32 rel[3];
    f32 out[3];
    const CarData *gc;
    const CarData *view_car;
    const Car *m;
    const HudAnchorRow *anchor;

    view = (s32)((blt->anim_id >> 8) & 15);
    width = pp_f2i_s32((f32)(s32)blt->width * 0.125f);
    height = blt->height;
    if (view >= nplayers || (gstate & 8) || track_state_block.nslots < 2) {
        blt->anim_func = NULL;
        return pp_Hidden(blt, 1);
    }
    slot = (s16)(blt->anim_id & 15);
    if (pp_Hidden(blt, !scene_misc_state.radar_on || ARRAY_AT(game_car, race_view_car(view)).place_locked == 1))
        return 1;
    if (!slot_in_game(slot)) {
        blt->anim_func = NULL;
        return pp_Hidden(blt, 1);
    }
    if (pp_Hidden(blt, slot != race_view_car(view) && !race_car_tracked(slot)))
        return 1;
    m = &ARRAY_AT(cars, slot);
    gc = &ARRAY_AT(game_car, slot);
    view_car = &ARRAY_AT(game_car, race_view_car(view));   /* the view's car is the radar's centre (race_seats.h view seat) */
    rel[0] = gc->pos[0] - view_car->pos[0];
    rel[1] = gc->pos[1] - view_car->pos[1];
    rel[2] = gc->pos[2] - view_car->pos[2];
    mat3_mul_vec3(rel, out, view_car->matrix);
    blt->x = pp_f2i_s16((f32)radar_w * 0.5f);
    blt->y = 16;
    if (mirror_b.mirrored) {
        scale = 1.0f / 4.8e2f;
        blt->x = pp_cv_s16((f32)blt->x + (-out[0] * scale) * (f32)radar_w);
    } else {
        scale = 1.0f / 4.8e2f;
        blt->x = pp_cv_s16((f32)blt->x + (out[0] * scale) * (f32)radar_w);
    }
    blt->y = pp_cv_s16((f32)blt->y + (out[2] * -scale) * (f32)radar_h);
    if (pp_Hidden(blt, blt->x < width || blt->x > radar_w - width || blt->y < height || blt->y > radar_h - height))
        return 1;
    anchor = &ARRAY_AT(radar_anchor, nplayers - 1);
    blt->x = (s16)(blt->x + anchor->x[array_idx(view, 4)]);
    blt->y = (s16)(blt->y + anchor->y[view]);
    if (m->kind == 2)
        stat_race_update(blt, (s32)m->slot, pp_f2i_s32((f32)(s32)blt->width * 0.125f), (s32)blt->height);
    else if (m->kind == 1)
        stat_race_update(blt, 5, pp_f2i_s32((f32)(s32)blt->width * 0.125f), (s32)blt->height);
    blt->x = (s16)(blt->x - pp_div_s32(width, 2));
    blt->y = (s16)(blt->y - pp_div_s32(height, 2));
    pp_UpdateBlit(blt);
    return 1;
}
