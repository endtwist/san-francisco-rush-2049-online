/*
 * load_frame — race-frame ports that the first seconds after a race load reach.
 *
 * In battle mode (game mode 6, with the player-arrows flag set), for each pair of human players it casts a world ray between their eye points (5.0
 * above each record's position) and sets the pair's matrix entries to 1 when the test returns nonzero. The ROM starts the inner loop at 1 for every
 * i, so i == j is tested and a pair can be tested twice; the C keeps that.
 *
 * ROM: 0x800AEB54 (452 bytes)  race_frame_human_visibility
 * Native: the matrix is los[4 * row + column] (a larger match: every human car against the local views, 16 x 4, race_seats.h), the positions game_car[i].pos, the eye points, the ray's end point and the scratch matrix locals.
 * world_raycast_at gathers the road's collision tables and takes the locals.
 *
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "race/race_seats.h"
#include <string.h>

u32 world_raycast_at(const f32 start[3], f32 end[3], f32 mat[9], f32 radius, s32 snap, s32 skipType);   /* track/world_raycast.c */


/* a match of more than six cars (race_seats.h): every human car against each local view's car, once (NEW) */
static void seat_human_visibility(void)
{
    f32 eye_a[3];
    f32 eye_b[3];
    f32 scratch[9];
    s32 views = race_local_humans();
    s32 v;
    s32 c;

    if (views > LOS_VIEWS)
        views = LOS_VIEWS;
    memset(scratch, 0, sizeof scratch);
    for (v = 0; v < views; v++) {
        const CarData *viewer = &ARRAY_AT(game_car, ARRAY_AT(players, v).car_slot);

        eye_a[0] = viewer->pos[0];
        eye_a[1] = viewer->pos[1] + 5.0f;
        eye_a[2] = viewer->pos[2];
        for (c = 0; c < num_humans; c++) {
            const CarData *car = &ARRAY_AT(game_car, c);

            if (c == v)
                continue;
            eye_b[0] = car->pos[0];
            eye_b[1] = car->pos[1] + 5.0f;
            eye_b[2] = car->pos[2];
            if (world_raycast_at(eye_a, eye_b, scratch, 0.5f, 0, 0xFFFF) != 0)
                ARRAY_AT(los, LOS_VIEWS * c + v) = 1;
        }
    }
}

void race_frame_human_visibility(void)
{
    f32 eye_a[3];
    f32 eye_b[3];
    f32 scratch[9];
    s32 n;
    s32 last;
    s32 i;
    s32 j;

    memset(los, 0, sizeof los);
    if (player_arrows == 0)
        return;
    if (game_mode != 6)
        return;
    if (race_car_limit() > ORIGINAL_RACE_CARS) {
        seat_human_visibility();
        return;
    }
    n = num_humans;
    last = n - 1;
    if (last <= 0)
        return;

    memset(eye_a, 0, sizeof eye_a);
    memset(eye_b, 0, sizeof eye_b);
    memset(scratch, 0, sizeof scratch);
    i = 0;
    do {
        eye_a[0] = ARRAY_AT(game_car, i).pos[0];
        eye_a[1] = ARRAY_AT(game_car, i).pos[1] + 5.0f;
        eye_a[2] = ARRAY_AT(game_car, i).pos[2];
        if (n >= 2) {
            j = 1;
            do {
                eye_b[0] = ARRAY_AT(game_car, j).pos[0];
                eye_b[1] = ARRAY_AT(game_car, j).pos[1] + 5.0f;
                eye_b[2] = ARRAY_AT(game_car, j).pos[2];
                if (world_raycast_at(eye_a, eye_b, scratch, 0.5f, 0, 0xFFFF) != 0) {
                    ARRAY_AT(los, LOS_VIEWS * i + j) = 1;
                    ARRAY_AT(los, LOS_VIEWS * j + i) = 1;
                }
                n = num_humans;
                j++;
            } while (j < n);
            last = n - 1;
        }
        i++;
    } while (i < last);
}
