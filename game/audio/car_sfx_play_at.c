/*
 * car_sfx_play_at — plays a sound at a world position relative to a local car and returns its handle.
 *
 * Returns -1 when sfx_enable is clear or the slot's kind is not 6 (NEW, online: or the car is another player's, race_seats.h
 * race_car_sounds_own). Otherwise the offset from the car to the position is rotated into the car's
 * frame with mat3_mul_vec3. If the offset is longer than 1, it counts as ahead (1), behind (2), right (4) or left (8) only when within
 * 22.5 degrees of that axis; otherwise direction stays 0. The sound starts through snd_start_cmd; sound 6 gets no pan values, any other gets
 * the pan values snd_dir_pan_y[direction] and snd_dir_pan_z[direction].
 *
 * ROM: 0x800FEA00 (608 bytes)
 *
 */
#include "pp_rt.h"
#include "native/types.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include <string.h>
#include "race/race_seats.h"
u32 snd_start_cmd(u32 index, u32 other, u32 value, u8 mode, f32 x, f32 y, f32 z);

void mat3_mul_vec3(const f32 *vec, f32 *out, const f32 *mat);
/* `position` is a world position (three floats), `slot` the car (game_car[slot]) */
s32 car_sfx_play_at(s32 sound, s32 slot, const f32 *position, u8 mode)
{
    CarData *car;
    f32 offset[3];
    f32 local[3];
    f32 threshold;
    f32 magnitude_squared;
    f32 side_squared;
    f32 forward_squared;
    s32 direction;
    if (sfx_enable.enabled == 0)
        return -1;
    if (ARRAY_AT(slots, slot).kind != 6)
        return -1;
    if (!race_car_sounds_own(slot))   /* NEW (online): another player's pickup or hit is not this machine's to hear (race_seats.h) */
        return -1;
    car = &ARRAY_AT(game_car, slot);
    offset[0] = position[0] - car->pos[0];
    offset[1] = position[1] - car->pos[1];
    offset[2] = position[2] - car->pos[2];
    mat3_mul_vec3(offset, local, car->matrix);
    forward_squared = local[2] * local[2];
    side_squared = local[0] * local[0];
    direction = 0;
    magnitude_squared = forward_squared + side_squared;
    if (magnitude_squared > 1.0f) {
        forward_squared = forward_squared * (f32)(local[2] >= 0.0f ? 1 : -1);
        side_squared = side_squared * (f32)(local[0] >= 0.0f ? 1 : -1);
        threshold = (0.924f * 0.924f) * magnitude_squared;
        if (threshold < side_squared)
            direction = 4;
        else if (side_squared < -threshold)
            direction = 8;
        if (threshold < forward_squared)
            direction = direction | 1;
        else if (forward_squared < -threshold)
            direction = direction | 2;
    }
    if (sound == 6)
        return snd_start_cmd(sound, slot, 1, mode, 1.0f, 0.0f, 0.0f);
    return snd_start_cmd(sound, slot, 1, mode, 1.0f, (f32)ARRAY_AT(snd_dir_pan_y, direction), (f32)ARRAY_AT(snd_dir_pan_z, direction));
}
