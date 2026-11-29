/*
 * car_slots_shuffle_load -- chooses and loads the car models for the 13 race slots.
 *
 * With force non-zero, only calls fe_car_slots_reset and returns. Otherwise walks the 13 slots (slots[], the model ids loaded for them in
 * car_model_slot[]). For a slot below 6 with debug_flags bit 3 set or vehicle mode 1, it picks a random car model (LCG on the game seed) that no
 * earlier slot has, copies the type, tune and variant from the model tables (car_tex_index row 136, car_tune_idx, car_variant_idx), and loads the model
 * resource (88 + model; res_size_table gives its archive size) if enough memory is free (heap_free_bytes against the archive size + 512), trying
 * following models otherwise and, if none fits, reusing one already chosen. For slots below 6 in vehicle mode 2 it loads the slot's own model in the
 * same way. Each loaded slot is set up with car_model_slot_init; every other slot copies the first slot's model and handle.
 *
 * ROM: 0x800BB140
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "race/race_seats.h"
s32 bsp_resource_request(u32 id, u32 reload, u32 async, u32 kind, void *arena);   /* boot/boot_spine.c: res_request */
void car_model_slot_init(s32 index, s32 kind, CarModelBuf *data);
s32 pp_res_slot_find(s32 arg0, s8 arg1);
u32 heap_free_bytes(Heap *heap);

extern void fe_car_slots_reset(void);   /* frontend/fe_car_slots_reset.c */

void pp_car_slots_shuffle_load(s32 force);

#define CAR_MODEL_TYPE_ROW 136      /* the car model type of a car is car_tex_index[136 + model] */

/* the next value of the game's random generator (bits 16 to 30) */
static s32 next_rand(void)
{
    seed.state = (s32)((u32)seed.state * 1103515245u + 12345u);
    return (seed.state >> 16) & 32767;
}

/* the bytes the model's archive needs, with the margin that stays free */
static u32 model_need(u32 model)
{
    return (u32)ARRAY_AT(res_size_table, 88 + (s32)model).size + 512u;
}

#define MODEL_COUNT 13

static void load_model(s32 slot, SlotStatus *sel, s32 *loaded)
{
    car_model_slot[slot] = (s16)bsp_resource_request((u32)(sel->model + 88), 1, 0, 0, 0);
    (*loaded)++;
}

/* gives the slot a random model that no earlier slot has. With more cars than the 13 models (the online version's seats) the models repeat: a
 * slot past the 13th takes one that no earlier slot of its own run of 13 has. */
static void pick_unused_model(s32 slot, SlotStatus *sel)
{
    s32 scan;
    s32 first = slot - slot % MODEL_COUNT;

    do {
        sel->model = (u8)(u32)(((f32)next_rand() * 13.0f) / 32768.0f);
        for (scan = first; scan < slot; scan++)
            if (sel->model == slots[scan].model)
                break;
    } while (scan != slot);
}

/* moves on from the slot's model to the first one whose resource is not loaded and fits in memory; 0 when there is none */
static int next_unloaded_model_that_fits(SlotStatus *sel)
{
    s32 scan;

    for (scan = 0; scan < MODEL_COUNT; scan++) {
        if (pp_res_slot_find(sel->model + 88, -1) < 0 && heap_free_bytes(NULL) >= model_need(sel->model))
            return 1;
        sel->model = (u8)(((s32)sel->model + 1) % MODEL_COUNT);
    }
    return 0;
}

/* moves on from the slot's model to the first one that fits in memory, loaded or not; 0 when there is none */
static int next_model_that_fits(SlotStatus *sel)
{
    s32 scan;

    for (scan = 0; scan < MODEL_COUNT; scan++) {
        if (heap_free_bytes(NULL) >= model_need(sel->model))
            return 1;
        sel->model = (u8)(((s32)sel->model + 1) % MODEL_COUNT);
    }
    return 0;
}

/* nothing fits: the slot takes the model of an earlier slot */
static void reuse_earlier_model(s32 slot, SlotStatus *sel, s32 loaded)
{
    f32 range = (f32)loaded;
    s32 choice;

    do {
        choice = (s32)(((f32)next_rand() * range) / 32768.0f);
    } while (num_humans < loaded && ARRAY_AT(slots, choice).model >= MODEL_COUNT);
    sel->model = ARRAY_AT(slots, choice).model;
    car_model_slot[slot] = ARRAY_AT(car_model_slot, choice);
    car_model_slot_init(slot, (s32)sel->model, 0);
}

void pp_car_slots_shuffle_load(s32 force)
{
    s32 i;
    s32 loaded;
    SlotStatus *sel;

    if (force) {
        fe_car_slots_reset();
        return;
    }
    loaded = 0;
    for (i = 0; i < (race_car_slots() > 13 ? race_car_slots() : 13); i++) {   /* 13 slots; every seat of a larger match (race_seats.h) */
        sel = &ARRAY_AT(slots, i);
        if (i < race_car_slots() && ((gstate & 8) || ARRAY_AT(cars, i).kind == 1)) {
            pick_unused_model(i, sel);
            sel->car_type = (u8)ARRAY_AT(car_tex_index, CAR_MODEL_TYPE_ROW + sel->model);
            sel->tune_3_ = (u8)ARRAY_AT(car_tune_idx, sel->model);
            sel->variant_4_ = (u8)ARRAY_AT(car_variant_idx, sel->model);
            if (heap_free_bytes(NULL) < model_need(sel->model) && !next_unloaded_model_that_fits(sel) && !next_model_that_fits(sel)) {
                reuse_earlier_model(i, sel, loaded);
                continue;
            }
            load_model(i, sel, &loaded);
            car_model_slot_init(i, (s32)sel->model, 0);
        } else if (i < race_car_slots() && ARRAY_AT(cars, i).kind == 2) {
            if (heap_free_bytes(NULL) < model_need(sel->model)) {
                for (sel->model = 0; sel->model < MODEL_COUNT; sel->model = (u8)(sel->model + 1)) {
                    if (heap_free_bytes(NULL) >= model_need(sel->model))
                        break;
                }
                if (sel->model >= MODEL_COUNT) {
                    sel->model = slots[0].model;
                    ARRAY_AT(car_model_slot, i) = car_model_slot[0];
                    car_model_slot_init(i, (s32)sel->model, 0);
                    continue;
                }
            }
            load_model(i, sel, &loaded);
            car_model_slot_init(i, (s32)sel->model, 0);
        } else {
            sel->model = slots[0].model;
            ARRAY_AT(car_model_slot, i) = car_model_slot[0];
        }
    }
}
