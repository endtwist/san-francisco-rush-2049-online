/*
 * car_engine_sound_update — sets volume and pitch of a car's engine sound layers from its engine speed and load.
 *
 * Does nothing while sfx_enable is clear. rpm is the absolute value of the car's engine speed (Car.rpm), floored at 890 outside a running race
 * when the car's kind is not 2; load is Car.engtorque. Each of the two engine layers of the car's sound set gets a volume (from the ratio of two
 * rpm references, clamped to 0..2) and a pitch interpolated over three rpm breakpoints and scaled by the load. Kind 2 cars scale the pitch
 * by 0.8 - 0.05 per player and send a changed value to the layer's sound handle. Other cars scale it by 0.75 and update their positioned
 * voices with voice_position_set; there, during the countdown (countdown_value positive) a random extra voice (sound 98..100, one try in five)
 * starts on the extra layer while it is not playing, and in a running race that layer is released instead. Returns early if a layer has no
 * handle.
 *
 * Each layer state caches the last pitch (level) and volume (style) that was sent. Audit row B00029 (rng-coupled-to-audio-state): the draws
 * stay on the game RNG through rand_float_max, in the original's order and under the same voice_is_playing condition; the call sequence is
 * part of the behaviour.
 *
 * ROM: 0x800E0050 (1440 bytes)
 *
 * NEW (the online version): whether the extra voice still plays is the sound side's (it follows the listener), which the simulation must not
 * read. In an online match (view_pass_isolation) the draws are made every countdown frame whatever the voice does, and a voice that still
 * plays is left alone; every local game keeps the original's condition. Only the car this machine watches has a human's two-dimensional
 * layers (race_seats.h race_car_sounds_own); another player's car updates its positioned voices as a drone's, without the countdown's revs
 * (their draws stay the drones' own), and the pitch of the watched car counts this machine's views, not every human of the match.
 */
#include "pp_rt.h"
#include "native/types.h"
#include "native/mutexes.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "audio/snd_layer.h"
#include <string.h>
#include "native/view_pass.h"
#include "race/race_seats.h"
void snd_params_set(s32 h, f32 x, f32 y, f32 z, f32 w);
void snd_volume_set(s32 h, f32 opacity);
void pp_player_conditional_check(SndLayerRef layer, s32 arg1);
s32 voice_play_3d(const f32 *pos, u32 a1, f32 volume, f32 a3, f32 x, f32 y, u32 index, u32 other, u32 value, u8 mode);
void voice_position_set(s32 h, const f32 *p, s32 unused, f32 a, f32 b);
f32 pp_rand_float_max(f32 max);
s32 voice_is_playing(s32 h);

/* the extra layer may start a voice: always in a local game (its condition was checked before the draw); online, when the voice is not playing */
static s32 extra_voice_free(const CarSoundSet *set)
{
    return !view_pass_isolation || set->extra_handle == -1 || voice_is_playing(set->extra_handle) == 0;
}

#define GSTATE_RACE_RUNNING 0x400000u

/* the human players whose engines share this machine's speakers: the humans of the race (the original's split screen), or online the views
 * of this machine (NEW: every peer simulates every human, and the pitch would fall with each one; race_seats.h) */
static s32 engine_pitch_humans(void)
{
    return race_view_is_set() ? race_local_views(num_humans) : num_humans;
}

/* Sets the volume of a sound handle under the sound command lock. */
static void eng_volume(s32 handle, f32 value)
{
    mutex_take(MUTEX_SOUND);
    snd_params_set(handle, -2.0f, -2.0f, -2.0f, value);
    mutex_give(MUTEX_SOUND);
}

void car_engine_sound_update(Car *vehicle)
{
    f32 rpm;
    f32 load;
    s32 player = vehicle->slot;
    CarSoundSet *set;
    s32 i;

    if (sfx_enable.enabled == 0)
        return;
    if (vehicle->rpm < 0)
        rpm = (f32)-vehicle->rpm;
    else
        rpm = (f32)vehicle->rpm;
    load = vehicle->engtorque;
    if (!(gstate & GSTATE_RACE_RUNNING) && vehicle->kind != 2 && !(rpm < 8.9e2f))
        rpm = 8.9e2f;
    set = &ARRAY_AT(car_sound_sets, player);
    for (i = 0; i < 2; i++) {
        const CarSndDef *def;
        f32 vol;
        f32 pitch;

        if (set->handle[i] == -1)
            return;
        def = set->definition;
        vol = ((f32)def->rpm_ref0[i] / (f32)def->rpm_ref1[i]) * (rpm / (f32)(s32)def->rpm_ref0[i] - 1.0f) + 1.0f;
        vol = vol < 0.0f ? 0.0f : (vol > 2.0f ? 2.0f : vol);
        if (rpm < (f32)(s32)def->bp0[i]) {
            pitch = def->pitch0[i];
        } else if (rpm < (f32)(s32)def->bp1[i]) {
            pitch = (rpm - (f32)(s32)def->bp0[i]) / (f32)(def->bp1[i] - def->bp0[i]);
            pitch = (def->pitch1[i] - def->pitch0[i]) * pitch + def->pitch0[i];
        } else if (rpm < (f32)(s32)def->bp2[i]) {
            pitch = (rpm - (f32)(s32)def->bp1[i]) / (f32)(def->bp2[i] - def->bp1[i]);
            pitch = (def->pitch2[i] - def->pitch1[i]) * pitch + def->pitch1[i];
        } else {
            pitch = def->pitch2[i];
        }
        pitch = pitch * (0.85f + ((load + 2.0e2f) / 9.0e2f) * 0.15f);
        if (vehicle->kind == 2 && race_car_sounds_own(player)) {
            pitch = pitch * (0.8f - 0.05f * (f32)(game_mode == 2 ? 1 : (s32)engine_pitch_humans()));
            if (vol != set->style[i]) {
                set->style[i] = vol;
                eng_volume(set->handle[i], vol);
            }
            if (pitch != set->level[i]) {
                set->level[i] = pitch;
                snd_volume_set(set->handle[i], pitch);
            }
        } else if (vehicle->kind == 2) {
            /* NEW (online): another player's car sounds as a drone's, from its positioned voices (car_sounds_start); the drone's revs at the
             * countdown are left out: their draws are the game's random numbers, which the simulation must make the same on every peer */
            pitch = pitch * 0.75f;
            if (vol != set->style[i])
                set->style[i] = vol;
            else
                vol = -2.0f;
            voice_position_set(set->handle[i], vehicle->RWR, 0, pitch, vol);
        } else {
            pitch = pitch * 0.75f;
            if (gstate & GSTATE_RACE_RUNNING) {
                if (set->extra_handle != -1)
                    pp_player_conditional_check(snd_layer_extra(set), 1);
            } else if (0.75f < (f32)(s32)countdown_value) {
                if (view_pass_isolation || set->extra_handle == -1 || voice_is_playing(set->extra_handle) == 0) {
                    if (pp_f2i_s32(pp_rand_float_max(5.0f)) == 0) {
                        u32 sound = (u32)pp_f2i_s32(pp_rand_float_max(3.0f) + 98.0f);   /* drawn before the voice starts, as the call's argument */

                        if (extra_voice_free(set)) {
                            set->extra_handle = (s32)voice_play_3d(&c_identity[0].pos_x, 0, 4.0e2f, 0.0f, 1.0f, 0.0f, sound, player, 0, 128);
                            voice_position_set(set->extra_handle, vehicle->RWR, 0, 0.8f, -2.0f);
                        }
                    }
                }
            }
            if (vol != set->style[i])
                set->style[i] = vol;
            else
                vol = -2.0f;
            voice_position_set(set->handle[i], vehicle->RWR, 0, pitch, vol);
        }
    }
}
