/*
 * set_catchup -- rubber-band catch-up: scales each drone car by how far it is behind the leader.
 *
 * With a single human player below difficulty 5, or with catchup_mode clear, every slot whose kind is 0 or 6 gets scale 1.0. Otherwise the leading active
 * car is the one with the largest distance (game_car[].distance) among cars that are in the game, are not excluded (pl_excluded below 2) and are kind 2
 * (or difficulty 5). Each of those cars then gets s = 1 + 0.1 * gap / 1500 (1.1 when the gap to the leader exceeds 1500), turned into 1 + (1 - s) / 2
 * when catchup_mode is 1, and its scale moves 3% toward s each call (scale * 0.97 + s * 0.03).
 *
 * ROM: 0x800DE860
 */
#include "native/types.h"
#include "race/race_seats.h"

void set_catchup(void);

/* a car takes part in the catch-up: in the game, not out of the race, and a drone (or difficulty 5) */
static int catchup_car(s16 i)
{
    return cars[i].in_game != 0 && game_car[i].pl_excluded < 2 && (cars[i].kind == 2 || diff == 5);
}

void set_catchup(void)
{
    s16 i;
    s16 best;
    s32 j;
    f32 s;
    f32 d;
    f32 bd;
    f32 k1;
    f32 k2;
    s8 mode = catchup_mode;

    if ((num_humans == 1 && diff < 5) || mode == 0) {
        for (j = 0; j < race_car_slots(); j++) {
            if (slots[j].kind == 0 || slots[j].kind == 6)
                cars[j].scale = 1.0f;
        }
    } else {
        best = -1;
        for (i = 0; i < race_car_slots(); i++) {
            if (catchup_car(i)) {
                if (best == -1)
                    best = i;
                else if (game_car[best].distance < game_car[i].distance)
                    best = i;
            }
        }
        k1 = 0.1f;
        k2 = 1.5e3f;
        /* with no candidate the loop below does not run */
        bd = best >= 0 ? game_car[best].distance : 0.0f;
        for (i = 0; i < race_car_slots(); i++) {
            if (catchup_car(i)) {
                d = bd - game_car[i].distance;
                if (d > k2)
                    s = k1 + 1.0f;
                else
                    s = (d * k1) / k2 + (f32)1;
                if (mode == 1)
                    s = ((f32)1 - s) * 0.5f + (f32)1;
                cars[i].scale = cars[i].scale * 0.97f + 0.03f * s;
            }
        }
    }
}
