/*
 * car_model_tables_init — initialises the car model tables.
 *
 * The function:
 *   - builds the 32-entry RGBA5551 colour table paint_colors_rgba5551 from the RGB bytes of paint_colors (alpha bit set) and stores 11, 5, 26, 16
 *     in rgb_four;
 *   - with for_game == 0 stops there; otherwise clears car_part_slots (4 cars x 13 parts);
 *   - if gstate has bit 0x100 set, calls fe_car_models_reset and zeroes the 156 texframes ids; otherwise calls car_model_ids_lookup for each of
 *     the 13 slots (car taken from slots[i].model) and clears car_model_slot_ready;
 *   - looks up the 24 texture definitions named by texdef_names in the resource banks and stores them in texdef_ref (NULL if not found), and
 *     resolves the wheel record name into texframes[156] and the ten effect texture names into effect_texture_ids.
 *
 * ROM: 0x800B2928 (692 bytes)
 */
#include "native/types.h"
#include <assert.h>
#include "race/race_seats.h"

void car_model_ids_lookup(s16 slot, s16 car, s8 model);
void *pp_MBOX_FindTexture_Err(const char *name, s16 *out, s8 lo, s8 hi, s32 err);   /* hud/MBOX_FindTexture_Err.c */
s32 pp_res_record_find_by_name(const u8 *name, s8 first, s8 last, s8 complain);     /* frontend/res_record_find_by_name.c */
void fe_car_models_reset(void);                                                      /* frontend/fe10_carfns1.c */

/* the names of the texture definitions looked up in the resource banks (the rim textures, then the wheel record) and of the ten effect textures */
static const char *const texdef_names[25] = {
    "RIMB1", "RIMB2", "RIMB3", "RIM01", "RIM02", "RIM03", "RIM04", "RIM05", "RIM06", "RIM07", "RIM08", "RIM09", "RIM10",
    "RIM11", "RIM12", "RIM13", "RIM14", "RIM15", "RIM16", "RIM17", "RIM18", "RIM19", "RIM20", "RIM21", "WHEELWHEEL1_LOD",
};
static const char *const effect_texture_names[10] = {
    "SPARK01", "SPARK02", "SPARK03", "SPARK04", "SPARK05", "SPARK06", "SHADBLUR", "ARROW", "SKID04", "SHEEN0",
};

/* The texture lookups take the name as a string and answer the texture definition they found, and its id through an out parameter. */
void car_model_tables_init(s32 for_game)
{
    s32 i;
    s32 k;
    s8 last_bank = (s8)(lang.language - 1);
    assert(sizeof car_part_slots / sizeof car_part_slots[0] >= 52);
    for (i = 0; i < 32; i++) {
        paint_colors_rgba5551[i] = (u32)((u16)(((paint_colors[i].r << 8) & 63488) | ((paint_colors[i].g << 3) & 1984) |
                                      ((paint_colors[i].b >> 2) & 62) | (0 & 1)) | 1);
    }
    rgb_four[0] = 11;
    rgb_four[1] = 5;
    rgb_four[2] = 26;
    rgb_four[3] = 16;
    if (!for_game)
        return;
    memset(car_part_slots, 0, sizeof car_part_slots);
    if (gstate & 256) {
        fe_car_models_reset();
        for (i = 0; i < 156; i++)
            texframes[i].res_id = 0;
    } else {
        for (i = 0; i < (race_car_slots() > 13 ? race_car_slots() : 13); i++) {   /* 13 slots; every seat of a larger match (race_seats.h) */
            car_model_ids_lookup((s16)i, (s16)slots[i].model, car_model_slot[i]);
            car_model_slot_ready[i] = 0;
        }
    }
    for (k = 0; k < 24; k++) {
        s16 id;
        texdef_ref[k].def = pp_MBOX_FindTexture_Err(texdef_names[k], &id, 0, (s8)(lang.language - 1), 0);
    }
    texframes[156].res_id = (u16)(s16)pp_res_record_find_by_name((const u8 *)texdef_names[24], 0, last_bank, 1);
    for (k = 0; k < 10; k++) {
        s16 id;
        pp_MBOX_FindTexture_Err(effect_texture_names[k], &id, 0, (s8)(lang.language - 1), 0);
        effect_texture_ids[k] = (u16)id;
    }
}
