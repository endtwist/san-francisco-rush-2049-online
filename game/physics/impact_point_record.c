/*
 * impact_point_record -- tracks the strongest impact at one contact point.
 *
 * Each player has five impact points (impact_points[player * 5 + point], an ImpactPoint: force, vector, timestamp, flag), updated from a force vector
 * and a threshold. A flagged point is left alone. A point holding a timestamp but no force just follows the input: a non-zero vector refreshes the
 * timestamp, a zero one for over half a second clears it. Otherwise a vector whose length exceeds both the threshold and the stored force replaces the
 * force, vector and timestamp; a point whose timestamp is older than k_impact.point_age_limit gets its flag set and the timestamp refreshed. Times
 * come from timer_sec. The force vector is three consecutive floats of a car (BODYFORCE_n_* or lastforce_*), passed as a pointer to the first.
 *
 * ROM: 0x800DED78
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "race/race_seats.h"

void impact_point_record(s32 player, s16 index, const f32 *vec, f32 threshold);

void impact_point_record(s32 player, s16 index, const f32 *vec, f32 threshold)
{
    ImpactPoint *pt = &impact_points[ARRAY_IDX(player, RACE_SEATS) * 5 + ARRAY_IDX(index, 5)];
    f32 force;

    if (pt->flag != 0)
        return;
    if (pt->timestamp != 0.0f && pt->force == 0.0f) {
        if (vec[0] == 0.0f && vec[1] == 0.0f && vec[2] == 0.0f) {
            if (timer_sec - pt->timestamp > 0.5f)
                pt->timestamp = 0.0f;
        } else {
            pt->timestamp = timer_sec;
        }
    } else {
        if (vec[0] != 0.0f || vec[1] != 0.0f || vec[2] != 0.0f) {
            force = sqrtf((vec[0] * vec[0] + vec[1] * vec[1]) + vec[2] * vec[2]);
            if (threshold < force) {
                if (force > pt->force) {
                    pt->force = force;
                    pt->vector[0] = vec[0];
                    pt->vector[1] = vec[1];
                    pt->vector[2] = vec[2];
                    pt->timestamp = timer_sec;
                }
            }
        }
        if (pt->timestamp != 0.0f && timer_sec - pt->timestamp > k_impact.point_age_limit) {
            pt->flag = 1;
            pt->timestamp = timer_sec;
        }
    }
}
