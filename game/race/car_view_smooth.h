/*
 * car_view_smooth.h -- the other cars eased onto their corrected path after a rollback (NEW, the online version; not original behaviour).
 *
 * An online match predicts the other players' inputs. When their real inputs arrive the machine rolls back and simulates again, and a
 * car whose prediction was wrong is now somewhere else: drawn as simulated, it jumps there in one frame. This module draws each car this
 * machine's views do not follow (the remote humans and the drones) at its simulated pose plus an error offset: the difference between
 * where the car was drawn last tick and where the corrected simulation now says it was then. The offset fades out with a time constant
 * of SMOOTH_TAU_MS, removing at most SMOOTH_MAX_STEP_FT a tick; past SMOOTH_SNAP_FT (a respawn, a teleport) the car is drawn where it is.
 * The offset is a translation and a rotation about the car's origin; the car's wheels are its body's children and follow, and its ground
 * shadow is mapped through the same offset (car_view_smooth_point).
 *
 * View only. The poses it changes are the car models' transforms (xform_pool, a view root: race/view_state.c), its own state is a view
 * region (car_view_smooth_region: snapshots and the sim hash leave it out, a rollback keeps it), and nothing the simulation reads changes:
 * the sim hash, replays, ghosts and the verifier are the same with it on or off. The cars of this machine's own views are never eased.
 * It runs only in a match the host enabled (gcb_match.c: every match, RUSH_SMOOTH=0 turns it off); every local game draws as the original.
 */
#ifndef RACE_CAR_VIEW_SMOOTH_H
#define RACE_CAR_VIEW_SMOOTH_H

#include <stddef.h>

/* no game types: the hosts' bridge includes it (gcb_match.c) */

/* on or off for the match about to begin; forgets every car's offset */
void car_view_smooth_enable(int on);
/* the match tick whose fields run next, and whether it is a re-simulation (a tick this machine simulated before: rollback) */
void car_view_smooth_tick(long tick, int resimulating);
/* CheckCameraView, after every car model is placed at its simulated pose: the eased pose of each car this machine's views do not follow */
void car_view_smooth_apply(void);
/* a world point that moves with car slot `car` (a tyre position, a shadow corner) as the car is drawn now: `in` mapped through the car's
 * offset into `out` (`in` itself when the car is drawn where it is simulated); `out` may be `in` */
void car_view_smooth_point(int car, const float in[3], float out[3]);
/* where car slot `car` is drawn now (its model's position less the 0.25 the placement adds); 0 when the car is not eased this tick */
int car_view_smooth_drawn_pos(int car, float out[3]);
/* what the easing did in this match: ticks a car was drawn off its simulated pose, snaps past SMOOTH_SNAP_FT, the largest offset (ft) */
typedef struct CarViewSmoothStats { long eased_car_ticks, snaps; float max_offset_ft; } CarViewSmoothStats;
void car_view_smooth_stats(CarViewSmoothStats *out);
/* the module's state: a view region (gcb_view_regions) */
void car_view_smooth_region(const void **p, size_t *n);

#endif
