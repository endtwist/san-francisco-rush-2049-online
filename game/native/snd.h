/*
 * snd.h -- the sound node table and the command pool (game/audio/snd_*.c, voice_*.c): 68-byte nodes in a heap block, reached
 * through snd_sources.table (a typed pointer to the first node). The table is the record array of its heap block
 * (heap_alloc_records). Converted units reach a node only
 * through snd_node_slot (the lookup and the command allocator stay static copies in each file, as in the originals).
 */
#ifndef NATIVE_SND_H
#define NATIVE_SND_H
#include "native/types.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/bits.h"
#include "native/heap.h"


#define SND_NODE_N64_SIZE 68u
#define SND_NODE_TAG_OFFSET 12u      /* SndNode.tag */
#define SND_NO_SOUND 0xFFFFFFFFu     /* the handle of no sound: what a sound call on a handle passes over (snd_handle_lookup) */
/* NEW (online, race_seats.h race_car_sounds_own): nonzero while the game runs the sounds of a car that is not this machine's own; snd_play and
 * snd_start_cmd then start nothing and give SND_NO_SOUND. Set and cleared around those calls, zero between them (car_sound_update.c). */
extern s32 snd_quiet;
/* Development (RUSH_SOUND_TRACE, gcb_match.c): called for every sound the game starts, before it starts: the sound, its owner (the car slot the
 * game passes) and how it starts (SND_TRACE_*). NULL: no trace. A view region (race/view_state.c), so a peer that traces hashes as one that
 * does not. */
enum { SND_TRACE_PLAY = 0, SND_TRACE_QUIET = 1, SND_TRACE_VOICE = 2 };
extern void (*snd_start_trace)(u32 index, u32 owner, s32 how);

/* The tag word of slot `index` of the table as the original reads it: the node's tag for a slot of the table, else the word at that place past the
 * table (the handle mask can name a slot past the capacity: the original reads the bytes of the heap that follow the table there, heap_read). */
static inline u32 snd_node_slot_tag(u32 index)
{
    u8 b[4];

    if (index < (u32)snd_sources.capacity)
        return snd_sources.table[index].tag;
    heap_read(heap_arena_place(snd_sources.table) + index * SND_NODE_N64_SIZE + SND_NODE_TAG_OFFSET, b, 4);
    return (u32)b[0] << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3];
}

/* The node at slot `index` of the table. A slot past the capacity is no node: the original goes on with the bytes there only when their tag word
 * equals the handle, which the model does not follow (a fault). */
static inline SndNode *snd_node_slot(u32 index)
{
    if (index >= (u32)snd_sources.capacity)
        pp_fault("snd_node_slot: a handle names the bytes past the node table", index);
    return &snd_sources.table[index];
}

#endif
