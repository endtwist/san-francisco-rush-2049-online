/*
 * path_nearest_point_set — snaps a car's route marker to the nearest path point of its section.
 *
 * The reference point is entry "point" of the point list of road descriptor `selector`, or of the route
 * points route_pts when selector is negative. It searches the points of the car's path (the range from the
 * waypoint indices of the state's next and previous waypoints) for the one nearest to it, then steps that
 * point forward once per player index with path_point_next and calls car_route_marker_init with the result.
 *
 * ROM: 0x800C4CF8 (624 bytes)
 */
#include "native/types.h"
#include "native/track_b6.h"
#include "race/race_seats.h"
s16 path_point_next(s16 point, s16 path);
void car_route_marker_init(const Car *car, s16 point);


void path_nearest_point_set(Car *state, s16 selector, s16 point);

/* the path (route set) of the car's slot: the halfword at the start of its route word */
static s16 car_path(const Car *state)
{
    return (s16)(game_car[array_idx(state->slot, RACE_SEATS)].route >> 16);
}

/* the point indices [start, stop) of the car's path that are searched: from the first point of the checkpoint last_cp up to the
 * path's point count, or up to the first point of next_cp when that checkpoint is not behind it */
static void scan_range(const Car *state, s16 path, s32 *start, s32 *stop)
{
    if (state->next_cp < state->last_cp)
        *stop = route_count(path);
    else
        *stop = cp_first_point(&checkpoints[array_idx(state->next_cp, 10)], path);
    *start = cp_first_point(&checkpoints[array_idx(state->last_cp, 10)], path);
}

/* the reference point: point `point` of the run of road descriptor `selector`, or of the point table when selector is negative */
static const RoadPoint *reference_point(s16 selector, s16 point)
{
    RoadView road;

    if (selector < 0)
        return road_point(point);
    road = road_view();
    return branch_point(road_branch(&road, selector), point);
}

void path_nearest_point_set(Car *state, s16 selector, s16 point)
{
    s16 path = car_path(state);
    f32 best = nearest_dist_init;
    const RoadPoint *ref = reference_point(selector, point);
    f32 x = (f32)ref->x;
    f32 y = (f32)ref->y;
    f32 z = (f32)ref->z;
    s32 start, stop, i;

    scan_range(state, path, &start, &stop);
    point = 0;
    for (i = start; i < stop; i++) {
        const NlRoutePt8 *p = route_list_point(path, i);
        f32 dx = (f32)p->x - x;
        f32 dy = (f32)p->y - y;
        f32 dz = (f32)p->z - z;
        f32 distance = (dx * dx + dy * dy) + dz * dz;

        if (distance < best) {
            best = distance;
            point = (s16)i;
        }
    }
    for (i = 0; i < state->slot; i++)
        point = path_point_next(point, path);
    car_route_marker_init(state, point);
}
