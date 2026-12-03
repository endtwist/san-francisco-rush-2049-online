/*
 * car_sound_update — per-car sound update called once per car per frame.
 *
 * Runs only while sfx_enable is set and the car's slot is marked ready (sfx_ready, set by car_sounds_start), and only on every second call per
 * slot (car_sound_skip_next toggles). It always calls car_engine_sound_update; the rest is for kind 2 cars.
 *
 * Wheel layer: the four wheels whose contact value (sviscode) is 0 contribute their power value weighted by wheel_sound_weights, giving a
 * level (0.6 x the largest weighted value) and a style (at least 0.5). Sound 36 starts when the level rises above 0 and stops when it falls
 * back to 0; level and style are posted to the handle only when they change. Then it runs rf_car_surface_layers and car_impact_feedback, and
 * starts the horn one-shot (a sound from car_tex_index, id 26 and up) at most every 0.1 s while the player's edge and horn buttons overlap and
 * flag 16 of the car is clear. Car.bog_state drives looped sound 25: 1 starts it (becomes 2), 3 frees it (becomes 0).
 *
 * NEW (the online version): the kind 2 part runs for every human's car, as every peer simulates them all (the impacts draw the game's random
 * numbers, the bog state is the car's), but only the car this machine watches plays its sounds there (race_seats.h race_car_sounds_own):
 * another player's wheel, surface, impact, horn and bog sounds start nothing (snd_quiet, native/snd.h).
 *
 * ROM: 0x800E05F0 (1328 bytes)
 */
#include "pp_rt.h"
#include "native/types.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "audio/snd_layer.h"
#include <string.h>
#include "input/input.h"
#include "native/snd.h"
#include "race/race_seats.h"
void snd_free(s32 h);
void voice_release(s32 h);
void snd_volume_set(s32 h, f32 opacity);
void pp_entity_hierarchy_update(s32 h, f32 value);
s32 voice_play_3d(const f32 *pos, u32 a1, f32 volume, f32 a3, f32 x, f32 y, u32 index, u32 other, u32 value, u8 mode);
void voice_position_set(s32 h, const f32 *p, s32 unused, f32 a, f32 b);
void car_engine_sound_update(Car *vehicle);
void rf_car_surface_layers(Car *car);
u32 snd_play(u32 index, u32 other, u32 value, u8 mode);

static u16 contact_of(const Car *model, s32 i)
{
    return i < 3 ? model->sviscode[i] : model->sviscode_3;
}

static f32 power_of(const Car *model, s32 i)
{
    switch (i) {
    case 0: return model->level_vj_level;
    case 1: return model->wheel_b;
    case 2: return model->wheel_c;
    default: return model->wheel_d;
    }
}

static void layer_set(CarWheelLayer *state, f32 level, f32 style)
{
    if (level != state->level) {
        state->level = level;
        snd_volume_set(state->handle, level);
    }
    if (style != state->style) {
        state->style = style;
        pp_entity_hierarchy_update(state->handle, style);
    }
}

static void layer_stop(CarWheelLayer *e, s32 mode)
{
    if (mode == 2)
        snd_free(e->handle);
    else
        voice_release(e->handle);
    snd_layer_reset(snd_layer_wheel(e));
}

void car_sound_update(Car *model)
{
    s32 original_slot = model->slot;
    s32 slot;
    CarWheelLayer *entry;
    f32 style;
    f32 level;
    f32 weighted;
    f32 value;
    s32 i;
    if (!sfx_enable.enabled)
        return;
    if (ARRAY_AT(car_sound_skip_next, original_slot)) {
        ARRAY_AT(car_sound_skip_next, original_slot) = 0;
        return;
    }
    ARRAY_AT(car_sound_skip_next, original_slot) = 1;
    if (!ARRAY_AT(sfx_ready, original_slot))
        return;
    car_engine_sound_update(model);
    slot = model->slot;
    snd_quiet = model->kind == 2 && !race_car_sounds_own(original_slot);   /* NEW (online): another player's car (native/snd.h) */
    if (model->kind == 2) {
        style = 0.5f;
        level = value = 0.0f;
        for (i = 0; i < 4; i++) {
            if (contact_of(model, i) == 0) {
                weighted = power_of(model, i) * ARRAY_AT(wheel_sound_weights, i);
                value = (weighted - ARRAY_AT(wheel_sound_weights, i) / 2.0f) + (f32)1;
                style = style < value ? value : style;
                value = weighted * 0.6f;
                level = level < value ? value : level;
            }
        }
        entry = &ARRAY_AT(car_wheel_layers, slot);
        if (entry->handle == -1 && level > 0.0f) {
            if (model->kind == 2)
                entry->handle = (s32)snd_play(36, (s32)model->slot, 2, 2);
            else
                entry->handle = (s32)voice_play_3d(model->RWR, 0, 4.0e2f, 0.0f, 1.0f, 0.0f, 36, slot, 0, 130);
        }
        if (entry->handle != -1) {
            if (level <= 0.0f) {
                layer_stop(entry, model->kind);
            } else if (model->kind == 2) {
                layer_set(entry, level, style);
            } else {
                if (style != entry->style)
                    entry->style = style;
                else
                    style = -2.0f;
                voice_position_set(entry->handle, model->RWR, 0, level, style);
            }
        }
    }
    if (model->kind != 2) {
        snd_quiet = 0;
        return;
    }
    rf_car_surface_layers(model);
    car_impact_feedback(model);
    if (timer_sec < ARRAY_AT(horn_last_time, original_slot))
        ARRAY_AT(horn_last_time, original_slot) = 0.0f;
    if (!(model->flags & 16) && (ARRAY_AT(players, original_slot).edge & (u32)ARRAY_AT(players, original_slot).horn) &&
        timer_sec - ARRAY_AT(horn_last_time, original_slot) > 0.1f) {
        ARRAY_AT(horn_last_time, original_slot) = timer_sec;
        ARRAY_AT(horn_handle, original_slot) =
            (s32)snd_play(ARRAY_AT(car_tex_index, 81 + original_slot * 13 + model->car_type) + 26, original_slot, 1, 4);
    }
    if (model->bog_state == 1) {
        ARRAY_AT(bog_sound_handle, original_slot) = (s32)snd_play(25, original_slot, 2, 1);
        model->bog_state = 2;
    } else if (model->bog_state == 3) {
        snd_free(ARRAY_AT(bog_sound_handle, original_slot));
        ARRAY_AT(bog_sound_handle, original_slot) = -1;
        model->bog_state = 0;
    }
    snd_quiet = 0;
}
