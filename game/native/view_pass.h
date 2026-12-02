/*
 * view_pass.h -- the view passes of a frame (NEW, the online version; plans/online.md "Sim and view").
 *
 * A view pass is game code that draws what one machine shows: the cameras (CheckCameraView's per-view part), the view records and the frame's
 * display list with its HUD (ui_frame_draw). In an online match every peer simulates the same match but watches its own seat, so a view pass
 * runs over different cars on different peers; whatever it changes must stay out of the simulation's state.
 *
 * The heap's typed records (heap.c) are made on first use. A view pass that reads a heap object the simulation has no active record of would
 * make one, and the record list (its order, the host memory, the active and dormant records over the bytes) would then differ between peers.
 * With view_pass_isolation on, a view pass reads such an object through the view's own record cache instead: a copy decoded from the arena,
 * held outside the simulation's state (heap_view_cache_region), which the record list never sees. Writes a view pass makes through such a copy
 * stay in the copy (view_pass_leave reports them under VIEW_PASS_CHECK=1).
 *
 * view_pass_isolation is off in every local game (the original's records, byte for byte); the online match's start turns it on (gcb_match.c).
 */
#ifndef NATIVE_VIEW_PASS_H
#define NATIVE_VIEW_PASS_H

#include <stddef.h>

extern int view_pass_isolation;
/* HOST: where a view pass's host allocations go (the rollback builds' program heap view zone: gcb_set_view_scope); NULL: no change */
extern void (*view_pass_alloc_enter)(void);
extern void (*view_pass_alloc_leave)(void);
void view_pass_enter(void);
void view_pass_leave(void);
int view_pass_active(void);   /* inside a view pass with the isolation on */
/* view-side work that runs outside a view pass (the sound driver's sample reads on the audio and DMA threads: what the listener hears decides
 * which samples are read): between these, with the isolation on, its host allocations go to the view zone (view_pass_alloc_enter) */
void view_alloc_enter(void);
void view_alloc_leave(void);
/* NEW: inside a view pass, the simulation's own allocations between these (a resource slot's load the view asked for: memory/res_load.c) go
 * to the simulation's side, as the records a view pass makes do; outside a view pass they do nothing */
void view_pass_sim_scope_enter(void);
void view_pass_sim_scope_leave(void);
/* a word of the simulation's state that the view pass changes for its own drawing (the scenery nodes' hidden flag, from the camera): its
 * bytes (at most 8) as they are now go back when the pass ends, so the simulation never holds what one machine's camera decided. Outside
 * a view pass with the isolation on (every local game) it does nothing. */
void view_pass_keep(void *p, size_t n);
void view_pass_kept_region(const void **p, size_t *n);
/* the heap's record index (heap_record_containing's cache): a view region in an online match, dropped after every restore */
void heap_record_index_region(const void **p, size_t *n);
void heap_record_index_drop(void);   /* the kept bytes (empty between passes): a view region */

/* the loaders' address maps' host index (loaders/nl_map.c nl_map_find_host's cache): a view region in an online match, dropped after every restore */
void nl_map_host_index_region(const void **p, size_t *n);
void nl_map_host_index_drop(void);
/* the polygon test's zeroed vertex array (physics/coll_native.c), a host cache: left out of snapshots and hashes (gcb_view_regions) */
void coll_poly_scratch_region(const void **p, size_t *n);
/* the view cache's state, left out of snapshots and hashes (gcb_view_regions) */
void heap_view_cache_regions(void (*add)(void *user, const void *p, size_t n), void *user);

#endif
