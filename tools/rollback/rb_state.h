/* tools/rollback/rb_state.h -- the race state by name, for comparing two match starts (rb_state.c) */
#ifndef ROLLBACK_STATE_H
#define ROLLBACK_STATE_H
#include <stdio.h>
void race_state_write(FILE *f, long tick, int with_setup);   /* with_setup: the race's set-up lines too */
#endif
