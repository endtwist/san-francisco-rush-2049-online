/*
 * program_heap.h -- the program's own allocator for rollback builds: malloc, calloc, realloc and free over two zones that the program
 * owns, so a snapshot of the machine can hold every byte the game allocated and a restore can put it back at the same addresses.
 *
 *   sim zone   every allocation of the game (records over heap payloads, resources, the heap arenas, the fiber stacks): simulation
 *              state. Snapshots save [base, top) of it; a restore puts it back, the allocator's own lists included (they live in it).
 *   view zone  what a view pass allocates between program_heap_view_enter and program_heap_view_leave (the renderer's frame
 *              recording, the audio output): per-machine state. Snapshots leave it out and a restore leaves it alone, so the view's
 *              pointers stay good across a rollback, and the sim zone's layout never depends on whether a view pass ran.
 *
 * Above a zone's top every byte is zero (fresh pages, and a block that brings the top down is cleared), so a block cut from the top
 * reads the same on every run: a restore that puts back a lower top clears what lay between (rb_snapshot.c, the web host's restore).
 *
 * The allocator is deterministic: the same sequence of calls gives the same addresses relative to the zone base, on every run and host.
 * Small blocks (up to SMALL_MAX bytes) come from per-size free lists, larger ones from an address-ordered first-fit list that merges
 * neighbours; both reuse freed blocks LIFO / lowest-address first. Single-threaded: fiber mode runs the whole machine on one thread.
 *
 * Built with PROGRAM_HEAP_OVERRIDE=1 the file defines malloc / calloc / realloc / free themselves (the native rollback tests, the Wasm
 * build with -sMALLOC=none). On macOS a pointer that libSystem allocated itself (strdup, getline) is handed back to libSystem's free.
 */
#ifndef NATIVE_PROGRAM_HEAP_H
#define NATIVE_PROGRAM_HEAP_H

#include <stddef.h>
#include <stdint.h>

typedef enum { PROGRAM_ZONE_SIM = 0, PROGRAM_ZONE_VIEW = 1, PROGRAM_ZONES = 2 } ProgramZone;

void *program_heap_alloc(ProgramZone zone, size_t size);
void *program_heap_aligned(ProgramZone zone, size_t align, size_t size);   /* align: a power of two; free / realloc take the pointer */
void program_heap_free(void *p);
void *program_heap_realloc(void *p, size_t size);
int program_heap_owns(const void *p);           /* 1: p lies in one of the zones */

/* view passes nest; while the depth is above zero, malloc allocates in the view zone */
void program_heap_view_enter(void);
void program_heap_view_leave(void);
/* a run of the machine from inside a view pass (the web host is a view pass from start to end and runs the game from there,
 * gcb_set_machine_scope): its allocations go to the sim zone. suspend returns the depth that resume puts back. */
int program_heap_view_suspend(void);
void program_heap_view_resume(int depth);

typedef struct ProgramZoneInfo {
    uint8_t *base;              /* the zone's first byte (its allocator record lies there) */
    uint8_t *top;               /* the end of what was ever handed out: a snapshot saves [base, top) */
    uint8_t *limit;             /* the end of the reservation */
    uint64_t allocs, frees;     /* calls since start */
    uint64_t live_bytes, peak_bytes;
} ProgramZoneInfo;
void program_heap_zone_info(ProgramZone zone, ProgramZoneInfo *out);

#endif
