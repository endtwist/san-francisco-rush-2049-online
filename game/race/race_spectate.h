/*
 * race_spectate.h -- a spectator's view of an online race (NEW, the online version; not original behaviour).
 *
 * A player who joins a room while its race runs can watch it: that machine simulates the same race from the canonical inputs (web/online
 * spectator) and its one view watches any car of the race, a human's or a drone's, switched with left / right. The camera moves to the car
 * the way the game's own viewed-car cycle moves view 0 (player_update.c viewed_car_cycle: the old car's view slot off, the new car's on), with
 * the chase camera started afresh (init_view3, init_steady_move_cam); the HUD follows the car through the view seat (race/race_seats.h
 * race_view_car_set). Over the HUD: SPECTATING, the car's racer name, its place and its lap, in the HUD's small font.
 *
 * View only: the watched car is a view region (race_view_seat_region), the camera members it changes are view state (race/view_state.h), and
 * the switch runs as a view pass. The simulation never reads any of it, so the spectator's sim hash is every racer's.
 */
#ifndef RACE_RACE_SPECTATE_H
#define RACE_RACE_SPECTATE_H

/* no game types: the hosts' bridge includes it (gcb_match.c) */

/* view 0 watches car slot `car` from now on (-1: the view seat's own car again); a car out of the race changes nothing. Returns the car watched. */
int race_spectate_watch(int car);
/* the next car of the race in `direction` (+1 / -1) from the watched one, wrapping, then watched (race_spectate_watch); returns the car watched */
int race_spectate_step(int direction);
/* the car watched (-1: not spectating) */
int race_spectate_car(void);
/* the cars of the race a spectator can watch: car slots 0 .. race_spectate_cars() - 1 */
int race_spectate_cars(void);
/* the watched car's racer name (upper case; "AI DRIVER" for a drone's car), place (1 = first), lap (1 = the first) and the race's laps (0: a
 * mode without laps); returns 0 when not spectating */
int race_spectate_info(unsigned char *name, int name_max, int *place, int *lap, int *laps);
/* ui_frame_draw, after the name tags and before the HUD's sprites: SPECTATING, the watched car's name, place and lap (nothing when not
 * spectating) */
void race_spectate_banner_draw(void);

#endif
