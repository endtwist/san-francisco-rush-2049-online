/*
 * players_race_update — car reckon snapshot for each racing car.
 *
 * For each of the six car slots that is in the game and whose pl_excluded flag is below 2, takes a car reckon snapshot (car_reckon_snapshot).
 * In a match of more than six cars every seat's car (race_seats.h race_car_slots): the car-to-car contact (phys_phase_a_tail,
 * setFBCollisionForce) reads the snapshot's velocity, and a seat past six without it kept a zero velocity, so every touch of it was a hit
 * at the full speed of the pair.
 *
 * ROM: 0x800D5050 (148 bytes)
 */
#include "native/types.h"
#include "race/native_bound.h"
#include "race/race_seats.h"
void car_reckon_snapshot(Car *object);

void pp_players_race_update(void);

void pp_players_race_update(void)
{
    s32 i;
    for (i = 0; i != race_car_slots(); i++) {
        if (cars[nb_idx(i, RACE_SEATS)].in_game != 0 && game_car[nb_idx(i, RACE_SEATS)].pl_excluded < 2)
            car_reckon_snapshot(&cars[i]);
    }
}
