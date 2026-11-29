/*
 * car_models_quads_create — creates the per-car overlay primitives for the six car slots.
 *
 * For every active car (cars[i].in_game) it calls car_model_build(i, 15, 1) and car_scene_slots_init(i). Then, for each active car, it fills the
 * car's main slot record (the shadow quad callback, owner i, scale from race_clock) and allocates a primitive for it with prim_alloc (alpha 192,
 * group flags 1 or 15 depending on bit 256 of gstate), storing the primitive's index in the record. With two or more humans and a slot kind
 * of 6, it then takes a colour (from slot_quad_colors by slot or, when game_mode is 6, by team_table) and gives the car one peer record per
 * other slot j (the quad callback, target j) with its own primitive; leftover peer records are cleared.
 *
 * The three records of a car are entries 10 to 12 of the car's CarSlot table (callback cb, owner index, target state, scale time, primitive
 * handle). prim_alloc takes the corner table (`corner`, four QuadCorners) and the colour word as pointers and returns the index of the polygon
 * record (-1: all in use).
 *
 * ROM: 0x800B1B48 (992 bytes)
 *
 * NEW (the online version): in an online match (view_pass_isolation) a view watches whichever seat its machine plays, which the simulation never
 * reads, so every car gets the peer record of every view, its own included; rf_quad hides the record of the car the view watches.
 */
#include "pp_rt.h"
#include "native/types.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/ptr_placeholders.h"
#include "render/car_native.h"
#include "race/race_seats.h"
#include "native/view_pass.h"

/* the handle a failed allocation leaves in the record (the original stored the wrapped index of a null polygon record) */
#define FAILED_PRIMITIVE_HANDLE 7673

void pp_car_model_build(s16 index, s16 palette, s32 mode);
void car_scene_slots_init(s16 slot);
s32 prim_alloc(s32 active, const Vec3 *vertices, u16 parameter, const u32 *color, u16 flags, s32 indexed);

/* the polygon record's index as the record stores it */
static s16 record_handle(s32 index)
{
    if (index < 0)
        return FAILED_PRIMITIVE_HANDLE;
    return (s16)index;
}

/* allocates a primitive over the corner table and returns the polygon record's index (-1: none free) */
static s32 primitive_make(u16 parameter, u32 colour_word, u16 flags)
{
    return prim_alloc(4, (const Vec3 *)corner, parameter, &colour_word, flags, 1);
}

void car_models_quads_create(void)
{
    s16 i;
    s32 j;
    s32 flags;
    s32 created;
    s32 peer;
    CarSlot *car_slots;
    CarSlot *main_slot;

    _Static_assert(sizeof(QuadCorner) == sizeof(Vec3), "the corner table is an array of Vec3");
    for (i = 0; i < race_car_slots(); i++) {
        if (ARRAY_AT(cars, i).in_game) {
            pp_car_model_build(i, 15, 1);
            car_scene_slots_init(i);
        }
    }
    for (i = 0; i < race_car_slots(); i++) {
        u32 colour_word;

        if (!ARRAY_AT(cars, i).in_game)
            continue;
        car_slots = car_slot_table(i);
        main_slot = &car_slots[10];
        main_slot->cb = car_shadow_quad_update;   /* the car's shadow quad update */
        main_slot->index = i;
        main_slot->time = race_clock;
        car_shadow_alpha = 192;
        if (gstate & 256)
            flags = 1;
        else
            flags = 15;
        colour_word = ((u32)shadow_color_and_boxes.shadow_color_rg << 16) | ((u32)shadow_color_and_boxes.shadow_color_b << 8) | car_shadow_alpha;
        created = primitive_make(effect_texture_ids[6], colour_word, (u16)(flags | 33280));
        main_slot->handle = record_handle(created);
        if (num_humans < 2 || ARRAY_AT(slots, i).kind != 6)
            continue;
        {
            const SlotQuadColor *row = race_seat_marker_colour(game_mode == 6 ? (s32)ARRAY_AT(team_table, i) : (s32)i);   /* past four: race_seats.h */
            u8 colour_bytes[4];

            colour_bytes[0] = row->r;
            colour_bytes[1] = row->g;
            colour_bytes[2] = row->b;
            colour_bytes[3] = row->a;
            colour_word = ((u32)colour_bytes[0] << 24) | ((u32)colour_bytes[1] << 16) | ((u32)colour_bytes[2] << 8) | colour_bytes[3];
        }
        peer = 0;
        for (j = 0; j < nplayers; j++) {
            CarSlot *slot;

            if (i == j && !view_pass_isolation)   /* NEW (online): every car gets one per view; the view's own car hides it (race/rf_quad.c) */
                continue;
            slot = &car_slots[11 + peer];
            slot->cb = rf_car_quad_cb;                /* the car quad update of a peer record */
            slot->index = i;
            slot->state = (s16)j;
            if (game_mode == 6)
                created = primitive_make(effect_texture_ids[7], colour_word, (u16)((1 << j) | 12800));
            else
                created = primitive_make(effect_texture_ids[7], colour_word, (u16)((1 << j) | 4608));
            ARRAY_AT(poly_records, created).z = 1;
            slot->handle = record_handle(created);
            peer++;
        }
        while (peer < 2) {
            car_slots[11 + peer].cb = NULL;
            car_slots[11 + peer].handle = -1;
            peer++;
        }
    }
}
