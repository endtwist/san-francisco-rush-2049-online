/*
 * race_countdown — the race countdown and deadline helpers.
 *
 * race_countdown runs every pre-GO frame. The countdown digit (s16 countdown_value)
 * is the time left to the deadline that the first pre-GO frame set, rounded
 * towards zero. When it reaches zero the GO state (0x100000) is requested in
 * gstate_next. race_go_reset runs at GO: it clears lead_time and the
 * byte at lead_flag, and for each car clears its odometer (odo) and copies its
 * position to prev_pos + 12 * i. race_time_limit gives the race deadline in
 * seconds: 600 unless game_mode is 2 and track_index is 0 to 5, when it is the
 * table entry for that track (track_time_limit).
 *
 * ROM: 0x800FBF2C (92 bytes)  race_countdown
 * ROM: 0x800FBE60 (120 bytes)  race_go_reset
 * ROM: 0x800FBED8 (84 bytes)  race_time_limit
 *
 */
#include "native/types.h"
#include "race/native_bound.h"
#include "race/race_seats.h"

f32 viGetTimeToDeadline(void);   /* boot/boot_vi.c: (deadline - tick) * seconds per tick */

void race_countdown(void)
{
    f32 t = viGetTimeToDeadline() + countdown_ceil_bias;
    countdown_value = (s16)pp_f2i_s32(t);
    if (!(countdown_value > 0))
        gstate_next = 0x100000;
}

void race_go_reset(void)
{
    s32 n = num_cars;
    s32 i;
    lead_time = 0.0f;
    lead_flag = 0;
    for (i = 0; i < n; i++) {
        f32 x = game_car[nb_idx(i, RACE_SEATS)].pos[0];
        f32 y = game_car[i].pos[1];
        f32 z = game_car[i].pos[2];
        game_car[i].odo = 0.0f;
        prev_pos[i].x = x;
        prev_pos[i].y = y;
        prev_pos[i].z = z;
    }
}

f32 race_time_limit(void)
{
    if (game_mode == 2) {
        s32 k = track_index;
        if (k >= 0 && k < 6)
            return track_time_limit[k];
    }
    return 600.0f;
}
