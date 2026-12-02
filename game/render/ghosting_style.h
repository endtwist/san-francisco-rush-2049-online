/*
 * ghosting_style.h -- how a car in its grace period after a re-placement is drawn (NEW, not original behaviour; render/ghost_car.h
 * "Cars in their grace period"). Apart from ghost_car.h so that a host sets it without the game's types (Rush2049-Mac gcb.c: RUSH_GHOSTING).
 */
#ifndef RENDER_GHOSTING_STYLE_H
#define RENDER_GHOSTING_STYLE_H

enum { GHOSTING_TRANSLUCENT = 0, GHOSTING_BLINK = 1, GHOSTING_ORIGINAL = 2 };
void ghosting_cars_style_set(int style);

#endif
