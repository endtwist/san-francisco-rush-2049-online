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

/* the ghost's pose: the 3x3 body->world rotation (row-major as Xform.m) and the world position; active 0 removes the ghost. `car` is the
 * car of this race whose model is drawn at the pose (the local player's) */
void ghost_car_set(s32 active, s32 car, const f32 rotation[9], const f32 position[3]);
s32 ghost_car_active(void);
s32 ghost_car_models_drawn(void);   /* the models its walks drew so far */
/* the ghost's record: view state (race/view_state.c lists it) */
void ghost_car_region(const void **p, size_t *n);
/* render_view: the ghost into view `view`'s display list, after the scene's root chain */
void ghost_car_draw(GfxCmd **gp, s32 view);

#endif
