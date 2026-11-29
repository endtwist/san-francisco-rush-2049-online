/*
 * init_view — initialises a view's camera.
 *
 * Per view: runs init_view3, sets the view mode to 7 and calls init_steady_move_cam; clears cam_hold[view] and the finished table's controller
 * fields. The hold time of view i is cam_hold[i] (three words); the fourth view's word is also the first entry of the car squash table
 * cheat_frame_scale_table (the table is read from index 1 on), which is where the model keeps it. A view's car is game_car[views[i].player]; the
 * CarData holds the view slot and the camera mode.
 *
 * ROM: 0x800FADE0 (260 bytes)
 *
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "race/race_seats.h"

void init_view3(CarData *gc);
void init_steady_move_cam(CarData *car);
void init_view(void)
{
    s32 i;

    for (i = 0; i < nplayers; i++) {
        CarData *car = &ARRAY_AT(game_car, (u8)ARRAY_AT(views, i).player);

        car->view_slot = (s8)i;
        init_view3(car);
        car->render_state = 7;
        init_steady_move_cam(car);
        if (i < 3)
            ARRAY_AT(cam_hold, i).time = 0.0f;
        else
            ARRAY_AT(cheat_frame_scale_table, i - 3) = 0.0f;       /* the fourth hold time is the word that starts the car squash table (see above) */
    }
    for (i = 0; i < race_car_slots(); i++)
        ARRAY_AT(finished, i).controller = 0;
}
