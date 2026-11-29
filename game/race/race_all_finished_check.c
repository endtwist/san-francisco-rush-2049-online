/*
 * race_all_finished_check — end-of-race test.
 *
 * Returns whether the race is over. In team mode it waits for the team, and each
 * car gets a grace period after its finish time before the race counts as over.
 *
 * ROM: 0x800E7DD0 (464 bytes)
 */
#include "native/types.h"
#include "race/native_bound.h"
#include "race/race_seats.h"

s32 pp_race_all_finished_check(void);

s32 pp_race_all_finished_check(void)
{
    s16 i;
    s32 n;
    s32 result;
    s16 idx;
    if (elimination_rule != 0 && num_humans >= 2 && race_state.local_finished_all_laps != 0) {
        if (elimination_timer.elapsed > 0.0f) {
            elimination_timer.elapsed = elimination_timer.elapsed + tick_dt;
            if (elimination_timer.elapsed > 4.0f)
                return 1;
        } else {
            for (i = 0; i < num_humans; i++) {
                if (total_laps == cars[nb_idx(i, RACE_SEATS)].laps)
                    elimination_timer.elapsed = tick_dt;
            }
        }
        return 0;
    }
    result = 1;
    if (game_mode == 2)
        n = 1;
    else
        n = num_cars;
    for (i = 0; i < n; i++) {
        idx = cars[nb_idx(i, RACE_SEATS)].slot;
        if (cars[nb_idx(idx, RACE_SEATS)].kind == 2) {
            if (elimination_rule == 0 || total_laps == cars[idx].laps) {
                if (cars[idx].magvel > 5.0f) {
                    result = 0;
                    break;
                }
            }
        }
    }
    if (result != 0 && game_mode == 4)
        return (s16)roundover;
    return result;
}
