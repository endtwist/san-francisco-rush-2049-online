/*
 * view_state.h -- the state each machine of an online match holds for its own views (NEW, the online version; plans/online.md "Sim and view").
 *
 * Every peer simulates the same match, but each one watches its own seat (race_seats.h view seat). What its view passes leave behind -- the
 * cameras, the frame's display list and the matrices and vertices that build it, the HUD's animations, and the sound driver's voices, which mix
 * what the listener of its view hears -- differs from peer to peer. That state is still the machine's own past: a snapshot keeps it and a
 * rollback puts it back with the rest, so a re-simulation on one machine ends where its straight run would have. It is left out of the sim hash
 * that peers compare. view_state_regions lists it:
 *   the statics of the render, camera, HUD and sound driver state (by root name, plus the file statics the layout does not hold);
 *   the camera members of every car's CarData (view_slot, render_state, saved_render_state);
 *   the sound driver's heap records (voices, voice requests, sound nodes, listener nodes, command blocks): their host records and arena bytes.
 * Nothing the simulation reads may be listed: a peer that reads a listed byte would act on its own view (the byte diffs of two peers on
 * different view seats, tools/rollback/rollback_test --view-seat --dump-dir, find both kinds).
 */
#ifndef RACE_VIEW_STATE_H
#define RACE_VIEW_STATE_H

#include <stddef.h>

void view_state_regions(void (*add)(void *user, const void *p, size_t n), void *user);
/* of those, the sound handles the simulation keeps (the sound driver's node tags, voice handles): the riskiest exclusion, a handle the game might
 * test; rollback_test --scramble-handles puts other values in them before every field to show that no simulation decision reads one */
void view_sound_handle_regions(void (*add)(void *user, const void *p, size_t n), void *user);
/* of those, the handles voice_play_3d gives (-1 when every voice entity is taken, which the sound side decides: a reachable value that differs
 * between peers); rollback_test --scramble-handles unvoiced puts -1 in them */
void view_voice_handle_regions(void (*add)(void *user, const void *p, size_t n), void *user);

#endif
