/*
 * race_go_start — the start of play.
 *
 * Starts every car's sounds (car_sounds_start), sets rumble, and sets the sim run
 * flag (running, running).
 *
 * ROM: 0x800D60AC (180 bytes)
 */
#include "native/types.h"
#include "race/native_bound.h"
#include "race/race_seats.h"
void car_sounds_start(Car *vehicle);

void pp_race_go_start(void);

void pp_race_go_start(void)
{
    s32 i;
    if ((gstate & 8) || (gstate & 8126464)) {
        for (i = 0; i < num_cars; i++)
            car_sounds_start(&cars[nb_idx(i, RACE_SEATS)]);
    }
    if (!(gstate & 8))
        rumble.enabled = 1;
    running = 1;
}
