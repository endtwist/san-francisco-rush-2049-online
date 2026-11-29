/*
 * car_model_build -- builds the model instances of one car.
 *
 * Creates the car's scene nodes through scene_node_create_owned: a root (model_nodes[0]), a companion part and the body (resource ids from texframes,
 * three per car), then four detail parts and, when mode is non-zero, five more. Sets the body and detail textures and the model's two texture words.
 * In mode 0 the extra five detail handles are set to -1. In a non-zero mode it also sets the player record's colour (255) and texture words, and
 * builds the paint palette from the car's tune, variant and style. Finishes with car_parts_color_set using the default car colour (word 0 of venue_palettes).
 *
 * The car's instances are a CarPartSlot (model_nodes[0] the root, companion_node_a the companion part, node the body, details[9]); a handle
 * word's low halfword is the scene node id the texture calls take. The per-track texture word table (venue_ptr_table) names a word of the loaded
 * data by address.
 *
 * ROM: 0x800B15B4
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/loaders/nl_objs.h"
void car_parts_color_set(s16 idx, const u32 *color);
s32 scene_node_create_owned(s32 id, s16 layer, s16 parent, s32 flags, s16 row, s16 col, s32 dynamic);
void pp_scene_node_tex_set(s16 node_index, NlTexture *tex, s32 word);   /* render/scene_node_tex_set.c */
void car_paint_palette_build(s16 index, s16 palette, u8 first, u8 second, u8 third);

void pp_car_model_build(s16 index, s16 palette, s32 mode);

void pp_car_model_build(s16 index, s16 palette, s32 mode)
{
    s32 offset;
    u32 base;
    s16 resource_index;
    CarPartSlot *slot;
    u16 texture;
    ModelRec *model;
    u32 flags;
    s32 variant;
    s32 paint;
    s32 car;
    s32 k;
    offset = num_humans == 1 || mode == 0 ? 0 : 5;
    base = (u32)((!mode ? 262148 : 0) | 8192);
    resource_index = (s16)(index * 3);
    slot = &ARRAY_AT(car_part_slots, index);
    slot->model_nodes[0] = scene_node_create_owned(ARRAY_AT(texframes, resource_index + 0).res_id, palette, (s16)-1, base | 24, index, 0, mode);
    slot->companion_node_a = scene_node_create_owned(ARRAY_AT(texframes, resource_index + 1).res_id, palette, (s16)slot->model_nodes[0], base | 128, index, (s16)-1, mode);
    slot->node = scene_node_create_owned(ARRAY_AT(texframes, resource_index + 2).res_id, palette, (s16)slot->model_nodes[0], base | 2637952, index, (s16)-1, mode);
    texture = ARRAY_AT(effect_texture_ids, 9);   /* the texture index word of the model file, the tenth halfword of the table */
    pp_scene_node_tex_set((s16)slot->node, &ARRAY_AT(texture_tabs, texture >> 10).first[texture & 1023], -1);
    model = &ARRAY_AT(models, (s16)slot->node);
    if (!mode) {
        model->v3C = venue_palettes[0];
        model->texture1 = venue_palettes[0];
    } else {
        model->v3C = ARRAY_AT(track_car_body_colors, track_index).first;
        model->texture1 = ARRAY_AT(track_car_body_colors, track_index).second;
    }
    if (!mode) {
        flags = (u32)(offset | 262144 | 8196 | 8192);
    } else {
        variant = num_humans == 1 ? 0 : 5;
        flags = (u32)(variant | offset | 8192);
    }
    for (k = 0; k < 4; k++)
        slot->details[k] = scene_node_create_owned(ARRAY_AT(texframes, 156).res_id, palette, (s16)slot->model_nodes[0], flags, index, 3 + k, mode);
    if (expansion_pak || track_index >= 6) {
        car = index % 13;
        variant = ARRAY_AT(slots, car).kind == 6 ? car + 1 : 0;
        if (variant != 0 && race_seat_setup(car) != NULL)   /* a remote seat's own paint (race_seats.h) */
            paint = race_seat_setup(car)->paint;
        else if (car >= ORIGINAL_PORTS && race_car_limit() > ORIGINAL_RACE_CARS)
            paint = ARRAY_AT(car_tex_index, car);   /* a human past the four local rows without a setup: the car's default row */
        else
            paint = ARRAY_AT(car_tex_index, variant * 13 + car);
        pp_scene_node_tex_set((s16)slot->details[0], (NlTexture *)ARRAY_AT(texdef_ref, 3 + paint).def, -1);
    } else {
        pp_scene_node_tex_set((s16)slot->details[0], (NlTexture *)ARRAY_AT(texdef_ref, 16).def, -1);
    }
    if (mode) {
        for (k = 4; k < 9; k++)
            slot->details[k] = scene_node_create_owned(ARRAY_AT(texframes, 194).res_id, palette, (s16)slot->model_nodes[0], 3840, index, 3 + k, mode);
    } else {
        for (k = 4; k < 9; k++)
            slot->details[k] = -1;
    }
    if (mode) {
        CarData *state = &ARRAY_AT(game_car, index);
        const u32 *values;
        Car *vehicle = &ARRAY_AT(cars, index);
        state->color = 255;
        values = (const u32 *)ARRAY_AT(venue_ptr_table, track_index);
        state->texture0 = values[0];
        state->texture1 = values[0];
        car_paint_palette_build(index, ARRAY_AT(slots, index).model, (u8)vehicle->tune, (u8)vehicle->variant, (u8)vehicle->style);
    }
    car_parts_color_set(index, &venue_palettes[0]);
}
