/*
 * snd_listeners_update — places the sound listener of each human player.
 *
 * For each of the num_humans player records whose listener is set, calls snd_listener_vectors_set with the listener node and the vectors of the
 * player's car (its position) and view (the default view position and two rows of the view orientation). The record counts of players[] and views[]
 * bound the loop.
 *
 * ROM: 0x800DEC8C (236 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/layout.h"
#include "native/none.h"
#include "audio/snd_listener.h"
#include "native/array_bounds.h"

void pp_snd_listener_vectors_set(f32 (*node_vectors)[3], const f32 *a, const f32 *b, const f32 *c, const f32 *d);   /* snd_listener_vectors_set.c */

void pp_snd_listeners_update(void)
{
    s32 i;
    for (i = 0; i < race_local_humans(); i++) {   /* the listeners of the views on this machine (race_seats.h) */
        if (!snd_listener_is_none(ARRAY_AT(players, i).listener)) {
            ListenerNode *node = ARRAY_AT(players, i).listener;
            u8 model = (u8)race_view_car(i);   /* view i's listener hears from the car the view watches (race_seats.h view seat) */
            pp_snd_listener_vectors_set((f32 (*)[3])&node->a_x, ARRAY_AT(cars, model).RWR, &c_identity[0].pos_x, &ARRAY_AT(views, i).orientation[6],
                                        &ARRAY_AT(views, i).orientation[3]);
        }
    }
}
