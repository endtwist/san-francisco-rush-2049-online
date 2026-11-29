/*
 * players_race_update — car reckon snapshot for each racing car.
 *
 * For each of the six car slots that is in the game and whose pl_excluded flag is below 2, takes a car reckon snapshot (car_reckon_snapshot).
 *
 * ROM: 0x800D5050 (148 bytes)
 */
#include "native/types.h"
void car_reckon_snapshot(Car *object);
#include "race/native_bound.h"
#include "race/race_seats.h"
void car_reckon_snapshot(Car *object);

void pp_players_race_update(void);

void pp_players_race_update(void)
{
    s32 i;
    for (i = 0; i != 6; i++) {
        if (cars[nb_idx(i, RACE_SEATS)].in_game != 0 && game_car[i].pl_excluded < 2)
            car_reckon_snapshot(&cars[i]);
    }
}
