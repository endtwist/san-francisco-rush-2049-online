/*
 * rb_snapshot.h -- the native stand-in for the web build's snapshot of the game's linear memory (tools/rollback, test programs only).
 *
 * The program runs the machine in fiber mode (PLATFORM_FIBERS=1) and allocates through the program heap (PROGRAM_HEAP_OVERRIDE=1,
 * game/native/program_heap.h). Between two fields, with every game fiber suspended, the simulation state is then exactly:
 *   statics   the program's writable data sections (__DATA / __DATA_DIRTY: the generated layout globals, heap.c's and records.c's
 *             tables, every file-scope static of the game, the kernel's thread records and pool, the bridge's boot state), less the
 *             view regions (gcb_view_regions: the renderer feed and the audio output) and this module's own record;
 *   sim zone  [base, top) of the program heap's sim zone (records over heap payloads, resources, heap arenas, the allocator's lists),
 *             less the dead part of every fiber stack (below its saved stack pointer; a stopped thread's whole stack);
 * and that is what a snapshot saves and a restore writes back at the same addresses. The view zone and the view regions are never
 * touched. The sim hash covers the same bytes without the fiber stacks (their dead slots differ with the view passes that ran on them) and
 * without the state of this machine's views (gcb_view_state_regions: snapshotted and restored, but it differs between peers on different
 * view seats).
 */
#ifndef ROLLBACK_SNAPSHOT_H
#define ROLLBACK_SNAPSHOT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct MachineSnapshot MachineSnapshot;

void machine_snapshot_setup(void);                 /* once, after gcb_boot_start: the sections and the view regions */
MachineSnapshot *machine_snapshot_new(void);       /* an empty snapshot (its buffer grows as needed, outside the zones) */
void machine_snapshot_free(MachineSnapshot *s);
void machine_snapshot_save(MachineSnapshot *s);    /* between fields: the machine suspended */
void machine_snapshot_restore(const MachineSnapshot *s);
size_t machine_snapshot_bytes(const MachineSnapshot *s);    /* the bytes it holds */
long machine_snapshot_field(const MachineSnapshot *s);      /* the field it was taken at (the host sets it: machine_snapshot_set_field) */
void machine_snapshot_set_field(MachineSnapshot *s, long field);

typedef struct MachineSimSizes {
    size_t statics;            /* snapshotted static bytes */
    size_t view_statics;       /* static bytes left out as view regions */
    size_t zone;               /* sim zone bytes [base, top) */
    size_t stacks_used;        /* used fiber stack bytes */
    size_t stacks_dead;        /* dead fiber stack bytes (left out) */
    size_t view_zone;          /* view zone bytes [base, top) (left out) */
} MachineSimSizes;
void machine_sim_sizes(MachineSimSizes *out);

uint64_t machine_sim_hash(void);                   /* the live sim bytes without the fiber stacks */
int machine_sim_dump(const char *path);   /* debugging: the hashed bytes to a file (rb_snapshot.c) */
void machine_sim_page_hashes(FILE *f, long tick);   /* debugging: per-page hashes of those bytes, written to f */
size_t machine_snapshot_diff(const MachineSnapshot *a, const MachineSnapshot *b, int max);   /* debugging: the differing bytes, the first runs on stderr */

/* the bridge's snapshot callbacks (gcb_match_begin) over a ring of `depth` snapshots (the deepest rollback is depth - 1 ticks) */
#include "gcb.h"
void machine_snapshot_ring_ops(GcbSnapshotOps *ops, int depth);

#endif
