/*
 * ghost_car.h -- another run's car drawn into this machine's views as a ghost (NEW, the online version's leaderboards; not original
 * behaviour; web/README.md "Leaderboards").
 *
 * The ghost's run is simulated elsewhere (a second game instance of the page replays its input log in lockstep); this machine only
 * draws it. The host hands in the ghost car's pose before each field (ghost_car_set): its body's rotation and world position, as the
 * ghost instance's own car root node holds them. render_view then draws the model of car `car` of this race a second time, at that
 * pose, translucent (alpha 128, as the game's own GHOST RACE draws its ghost cars, render/car_draw_cb.c), after the scene's root chain.
 *
 * The ghost is not in the simulation: no car, collision, sound or AI. Drawing it leaves every node it touched as it was, and the
 * render statics it moves are the view state's (race/view_state.h) or are reset after the scene walk as the root chain's walk resets
 * them, so the sim hash of a run with a ghost equals the run's without one (web/online/test/leaderboard-ghost.test.ts).
 */
#ifndef RENDER_GHOST_CAR_H
#define RENDER_GHOST_CAR_H
#include <stddef.h>
#include "native/types.h"
#include "native/gbi.h"
#include "render/ghosting_style.h"

/* the ghost's pose: the 3x3 body->world rotation (row-major as Xform.m) and the world position; active 0 removes the ghost. `car` is the
 * car of this race whose model is drawn at the pose (the local player's) */
void ghost_car_set(s32 active, s32 car, const f32 rotation[9], const f32 position[3]);
s32 ghost_car_active(void);
s32 ghost_car_models_drawn(void);   /* the models its walks drew so far */
/* the ghost's record: view state (race/view_state.c lists it) */
void ghost_car_region(const void **p, size_t *n);
/* render_view: the ghost into view `view`'s display list, after the scene's root chain */
void ghost_car_draw(GfxCmd **gp, s32 view);

/*
 * Cars in their grace period after a re-placement (NEW, not original behaviour). A car the game puts back on the road (car_respawn_start, or
 * the stuck timer of race_car_reset_check: a car below 25 ft/s for 6 s) is not collidable for 5 s, and the game blinks its body meanwhile
 * (blink_resurrecting_cars sets CarData.flags bit 3 on 3 frames of 4, then 2 of 3, then 1 of 2; car_draw_cb hides the car's root node on
 * those frames). The N64 drew that at its own 20-30 frames a second; here a game frame is a 60 Hz field, so the body showed for single
 * frames, which the high-quality look's temporal filter all but erased: a car with its arrow and its shadow and no body. render_view draws
 * such a car's body in one of these styles (RUSH_GHOSTING: the host's ghosting_cars_style_set), the simulation untouched:
 *   GHOSTING_TRANSLUCENT  every frame, translucent (the GHOST RACE's alpha 128), after the scene's root chain;
 *   GHOSTING_BLINK        the game's own blink at the N64's frame rate (a step per 24th of a second of the race clock, as the game
 *                         steps it once a frame for every car, for as long as the grace period lasts);
 *   GHOSTING_ORIGINAL     as the game's blink leaves it.
 */
#define GHOSTING_CARS 16      /* the online version's race seats (race/race_seats.h RACE_SEATS) */
#define GRACE_BANDS 4         /* car_bodies_counts: the grace period's time bands, before 2 s, 2-4 s, 4-8 s, 8 s on */
#define CAR_BODIES_COUNTS (11 + 2 * GRACE_BANDS)
/*
 * Cars beyond their cull distance (NEW, not original behaviour). A car model's last level has a cull distance (600 for every car, 1200 with
 * the high-quality view's draw distance): past it the game draws no body, while the car's player arrow and its blob shadow, other nodes, stay.
 * On the N64 the fog hid that; the high-quality view draws the scenery far beyond it, so a car down the road was an arrow and a shadow with
 * no body. With the high-quality view (view_detail draw_distance_scale > 1), render_view draws such a car's nodes at their last level.
 */
/* render_view, before the scene's root chain: the racing cars' roots and subtrees set up for this view (the ghosting cars hidden from the
 * walk or, BLINK, shown or hidden for this step; a car beyond its cull distance at its last level), their flags kept */
void car_bodies_view_begin(s32 view);
/* render_view, after the scene's root chain and before car_bodies_view_end: the root node of racing car `car` when the walk drew its body in
 * view `view` (not hidden by a blink this step, in that view or everywhere; a TRANSLUCENT ghosting car is drawn after the walk), else -1.
 * The root's transform is the pose the body was drawn at (render/name_tags.h) */
s32 car_body_drawn_root(s32 car, s32 view);
/* scene_node_model_draw: a node whose model it did not draw (a racing car's root model skipped in view 0 is a missing body) */
void car_bodies_model_skipped(const ModelRec *node, s32 view);
/* render_view, after the scene's root chain: TRANSLUCENT, the ghosting cars drawn; every node's flags put back; view 0 also checks that
 * every racing car's body was drawn (a racing car whose root the walk left hidden or skipped, or whose root model is not where the car is) */
void car_bodies_view_end(GfxCmd **gp, s32 view);
/* tests: frames checked, frames with a missing body, the last frame's cars with a missing body (bit per car), its ghosting cars (bit per
 * car), its racing cars, the models the translucent walks drew so far; the ghosting cars' frames in view 0, those with the body shown, the
 * runs of shown frames that ended while the car was ghosting, and those shorter than one and a half fields of the race clock; the last
 * frame's cars drawn beyond their cull distance (bit per car); then for each of the GRACE_BANDS bands of the time into the grace period, the
 * ghosting cars' frames in view 0 and those with the body shown */
void car_bodies_counts(s32 out[CAR_BODIES_COUNTS]);

#endif
