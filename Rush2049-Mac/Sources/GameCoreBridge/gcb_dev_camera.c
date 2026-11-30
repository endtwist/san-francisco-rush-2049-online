/* GameCoreBridge/gcb_dev_camera.c -- HOST, development only: the camera view of review runs (gcb.h gcb_dev_camera_view).
 * The Mac app's RUSH_DEV_CAMERA=<field>:<view> sets the first local player's camera view, CarData.render_state, as the pad's camera
 * button would (5: the orbit of the finish camera, once around the car every 6 s of race clock; references/race-rules.md). It writes
 * game state, so it is for review runs with RUSH_SHOT only, never play. */
/* game_car. The app's C target sees the system headers through its modules, where clock is a function; the game's clock (a float)
 * is not used here, so its declaration takes another name. */
#define clock gcb_dev_camera_game_clock
#include "native/types.h"
#undef clock
#include "native/app.h"

void gcb_dev_camera_view(int view);

void gcb_dev_camera_view(int view)
{
    int car = app_player_car();
    if (car < 0 || car >= 16) return;
    game_car[car].render_state = (s8)view;
    game_car[car].saved_render_state = (s8)view;
}
