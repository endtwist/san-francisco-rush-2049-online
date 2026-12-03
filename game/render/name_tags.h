/*
 * name_tags.h -- the other human players' names over their cars in an online match (NEW, the online version; not original behaviour).
 *
 * In an online match (a view seat is set: race/race_seats.h) each view of this machine shows, over the car of every other human player
 * whose body the view draws, that player's racer name: the HUD's small font (the remaster's glyph cells draw it crisp), upper case,
 * white with a thin dark outline, centred a little above the roof. Not over the AI's cars, not over the view's own car.
 *
 * The tag is placed from the transform the car's body was drawn with (its root node after the scene walk of the view: render_view), through
 * that view's own camera (render_view's projection and look-at), so it follows whatever pose the view drew. It is left out when the point
 * above the roof is behind the camera or the name would leave the view, when the car is not racing (a player's car the view does not draw,
 * past the draw distance or in a grace period's blink step, keeps its tag at the car's position), and once the view's own car has finished (the finish camera circles it). Its alpha falls with the distance from the camera to a
 * faint floor, never to nothing, and it keeps the font's size, so it never grows near the camera: the online match draws no player arrows
 * (race/rf_quad.c), and the tag is what finds a player far ahead. With the high-quality view a near tag is drawn at the depth of the point
 * above the roof (the game's own text depth: primitive depth, compared and written), so scenery nearer than the car hides it; the hosts'
 * look keeps the scene's depth for that comparison. A far tag shows through the scenery, as the arrow did.
 *
 * View only: it reads the simulation and writes none of it. Its records are this machine's (name_tags_region, race/view_state.c), and the
 * text state it changes is the view's or is put back.
 */
#ifndef RENDER_NAME_TAGS_H
#define RENDER_NAME_TAGS_H
#include <stddef.h>   /* no game types: the hosts' bridge includes it (gcb.c) */

#define NAME_TAG_VIEWS 4
#define NAME_TAG_FIELDS 6   /* name_tags_state: per tag, the player, x, y, alpha, depth (0: none) and distance */

/* the page's "Show player names" (on by default) */
void name_tags_set(int on);
int name_tags_enabled(void);
/* tests on a local game (RUSH_NAME_TAGS=all): every other racing car gets a tag, the AI's too, without a view seat */
void name_tags_every_car_set(int on);
/* render_view, after the scene's root chain: the tags of view `view` from the bodies it drew */
void name_tags_view_collect(int view);
/* ui_frame_draw, after the views and before the HUD's sprites (the HUD's panels are drawn over the tags): every view's tags as text */
void name_tags_draw(void);
/* tests: the tags of view `view` drawn last frame: out[0] their count, then NAME_TAG_FIELDS values per tag (at most `max` tags) */
int name_tags_state(int view, int *out, int max);
/* this machine's records: a view region (race/view_state.c) */
void name_tags_region(const void **p, size_t *n);

#endif
