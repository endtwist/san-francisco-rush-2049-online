/*
 * race_clock_preset — presets the race tick counter and clock to -t.
 *
 * Sets the global time offset to -t and, for each of the six cars (stride 0x808
 * from cars; every seat in a match of more cars, race_seats.h), its tick offset and scale. In link mode (game_mode == 2) the
 * remote records keep their own scale and get round(t * k / scale).
 *
 * ROM: 0x800E762C (228 bytes)
 */
#include "native/types.h"
#include "race/native_bound.h"
#include "race/race_seats.h"

void pp_race_clock_preset(s32 t);

void pp_race_clock_preset(s32 t)
{
    s32 neg = -t;
    framecount = neg;
    f32 k = tick_len;
    f32 clock = (f32)neg * k;
    race_clock = clock;
    s32 mode = game_mode;
    for (int i = 0; i < race_car_slots(); i++) {   /* cars 6 .. 15 too: else their first step spans the whole countdown */
        Car *car = &cars[nb_idx(i, RACE_SEATS)];
        f32 scale = car->fastin_modeltime;
        if (mode != 2 || i == 0 || scale == 0.0f) {
            car->fastin_lasttime = neg;
            car->clock = clock;
            car->fastin_modeltime = k;
            continue;
        }
        f32 q = clock / scale;
        car->fastin_lasttime = q < 0.0f ? pp_cv_s32(q - 0.5f) : pp_cv_s32(q + 0.5f);
        car->clock = clock;
    }
}
