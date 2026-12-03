/*
 * car_sounds_start — starts a car's engine sounds and resets its other sound layers.
 *
 * Does nothing while sfx_enable is clear or the car is disabled. The car's sound set (car_sound_sets[slot]) takes the definition for the car's
 * category (car_snd_defs). For each of its two engine layers the layer state is reset and, when the definition has a sound object for it, the
 * sound starts: a kind 2 car uses snd_start_cmd, any other car a positioned voice from voice_play_3d. The extra layer, the wheel layer and, for
 * slots below 4, the three impact layers, the impact, horn and bog handles (set to -1) and the impact state (impact_state_reset) are cleared.
 * Finally the slot's sfx_ready flag is set.
 *
 * NEW (the online version): which kind of sound a human's car gets is latched here (race_seats.h race_car_sounds_latch): the car this machine
 * watches keeps the two-dimensional layers, another player's car gets a drone's positioned voices. Every local game: the original's choice.
 *
 * ROM: 0x800D5E64 (584 bytes)
 */
#include "pp_rt.h"
#include "native/types.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "audio/snd_layer.h"
#include "race/race_seats.h"

void pp_impact_state_reset(s16 slot);
u32 snd_start_cmd(u32 index, u32 other, u32 value, u8 mode, f32 x, f32 y, f32 z);
s32 voice_play_3d(const f32 *pos, u32 a1, f32 volume, f32 a3, f32 x, f32 y, u32 index, u32 other, u32 value, u8 mode);

void car_sounds_start(Car *vehicle)
{
    s16 player = vehicle->slot;
    CarSoundSet *set;
    s32 i;
    if (!sfx_enable.enabled || vehicle->enabled)
        return;
    race_car_sounds_latch(player);
    set = &ARRAY_AT(car_sound_sets, player);
    set->definition = &ARRAY_AT(car_snd_defs, vehicle->category);
    for (i = 0; i < 2; i++) {
        s32 object;
        snd_layer_reset(snd_layer_engine(set, i));
        object = set->definition->object[i];
        if (object != -1) {
            if (vehicle->kind == 2 && race_car_sounds_own(player))
                set->handle[i] = (s32)snd_start_cmd(object, player, 0, 0, 0.0f, 0.0f, 0.0f);
            else
                set->handle[i] = (s32)voice_play_3d(&c_identity[0].pos_x, 0, 4.0e2f, 0.0f, 1.0f, 0.0f, object,
                                                    player, 0, 128);
        }
    }
    snd_layer_reset(snd_layer_extra(set));
    snd_layer_reset(snd_layer_wheel(&ARRAY_AT(car_wheel_layers, player)));
    if (player < 4) {
        for (i = 0; i < 3; i++)
            snd_layer_reset(snd_layer_impact(&ARRAY_AT(layers, player), i));
        ARRAY_AT(impact_snd_handle, player) = -1;
        pp_impact_state_reset(player);
        ARRAY_AT(horn_handle, player) = -1;
        ARRAY_AT(bog_sound_handle, player) = -1;
    }
    ARRAY_AT(sfx_ready, player) = 1;
}
