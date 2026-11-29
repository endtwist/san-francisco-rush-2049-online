/*
 * game_reckon_all -- dead-reckons every car in the game to the given time.
 *
 * For each of the six car slots in the game (in_game set, not excluded: game_car[i].pl_excluded) it forms deltime = (time - lasttime) * time_fudge,
 * sets the reckoned position to position + velocity * deltime, copies the orientation to the reckoned one and rotates that by the angular velocity *
 * deltime (rotateuv).
 *
 * ROM: 0x800D4EF4
 */
#include "native/types.h"
#include "race/race_seats.h"

_Static_assert(offsetof(Car, UV_22) - offsetof(Car, UV_00) == 8 * sizeof(f32), "Car.UV is one 3x3 matrix");
_Static_assert(offsetof(Car, reckon_UV_22) - offsetof(Car, reckon_UV_00) == 8 * sizeof(f32), "Car.reckon_UV is one 3x3 matrix");
_Static_assert(offsetof(Car, RWV_z) - offsetof(Car, RWV_x) == 2 * sizeof(f32), "Car.RWV is three consecutive floats");

void game_reckon_all(f32 time);
void mat3_copy(const f32 *src, f32 *dst);
void pp_rotateuv(const f32 *angles, f32 *mat);

void game_reckon_all(f32 time)
{
    s32 i;
    f32 deltime;
    f32 vec[3];

    for (i = 0; i < race_car_slots(); i++) {
        Car *m = &cars[i];

        if (m->in_game && game_car[i].pl_excluded < 2) {
            const f32 *rwv = &m->RWV_x;

            deltime = (time - m->clock) * m->time_fudge;
            vec[0] = rwv[0] * deltime;
            vec[1] = rwv[1] * deltime;
            vec[2] = rwv[2] * deltime;
            m->reckonRWR[0] = m->RWR[0] + vec[0];
            m->reckonRWR[1] = m->RWR[1] + vec[1];
            m->reckonRWR[2] = m->RWR[2] + vec[2];
            mat3_copy(&m->UV_00, &m->reckon_UV_00);
            vec[0] = m->W_x * deltime;
            vec[1] = m->W_y * deltime;
            vec[2] = m->W_z * deltime;
            pp_rotateuv(vec, &m->reckon_UV_00);
        }
    }
}
