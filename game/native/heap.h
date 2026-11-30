/*
 * heap.h -- the native heap: the game's heap functions (game/memory/heap_*.c) on native Heap and Block records over a heap arena.
 *
 * The game heap is a first-fit block allocator. Every block has a 32-byte header (magic, neighbours, size, owner, flags) in front of its payload.
 *
 * The arena. A heap's bytes [origin, end) of the original's memory are one host byte array (Heap.arena, big-endian as the original holds them) and a
 * block is named by its position, the offset of its 32-byte header from the heap's origin (Block.pos). The allocator works on positions in the
 * original's first-fit order with the original's sizes, so every block lands where the original's does. The Heap and Block records are host records;
 * their header bytes are written into the arena too (heap_sync at the end of every heap operation), so a read that runs past a payload into the
 * next header sees what the original's does. A payload is arena bytes: never cleared, so a new allocation sees the bytes the place held (the poison
 * of heap_free included), and a pointer into a freed payload keeps naming those bytes (heap_stale_place). Typed records over a payload
 * (heap_alloc_records, heap_block_record, RECORD_REUSE, heap_handle_record) are host records of the heap's record list, made from the
 * payload's bytes (or zeroed) and ended by the payload release. The original's address of a place is a value only (heap_payload_origin): origin +
 * position, + the record member's offset for a record. No production code names a heap place by an address.
 *
 * Mirrored here for the standalone tests, one for one: heap_alloc, heap_alloc_top, heap_alloc_at, heap_free, heap_block_size, heap_find,
 * heap_block_find, heap_block_alloc. The game's own units (game/memory) work on the same arena primitives.
 *
 * Handles. A handle table is {count, slots, next}: the first is the heap header's own members (tbl_count, tbl_slots, tbl_next), a later one a
 * HeapHandleTable record. Its slots are a HandleSlotArray record over the tag 1 block allocated for them; a handle is a pointer to one HandleSlot of
 * it, whose payload is the block the handle names (NULL: a free slot). A block allocated through a handle has the slot as its owner (Block.owner):
 * heap_free clears the slot, heap_compact and heap_block_relocate point it at the moved payload.
 *
 * Serializer side (n64_ser.c): every arena is registered with arena_register, the Heap header, every Block header and every record over a payload
 * with record_register (removed when it ends); records are read from and written into arena bytes with records_decode / records_encode. A heap
 * the import made (heap.default_heap's chain) joins the list lazily (heap_adopt), its handle tables with it.
 */
#ifndef NATIVE_HEAP_H
#define NATIVE_HEAP_H
#include "native/types.h"
#include "native/layout.h"

#define HEAP_MAGIC 0xFEDCBA98u
#define HEAP_HEADER_BYTES 32u              /* a block header in front of every payload */

Heap *heap_default(void);                 /* the heap the pointer holds */
/* A payload is the bytes of one allocation: `void *` is its first arena byte, or a typed record over it. A handle slot (a slot of a handle table's
 * slot array) is accepted wherever a payload is: the lookups follow it to the payload it holds. */
Heap *heap_of_payload(const void *payload);     /* heap_find: the last heap whose [first block, end) holds the payload, or NULL */
Block *heap_block_of_payload(Heap *h, const void *payload, s32 tag);   /* heap_block_find: the block of that tag that holds the payload (NULL: none) */
void *heap_block_payload(const Block *b); /* the payload of a block: the arena bytes behind its header */
/* a new record of type `sid` over the payload of block b (zeroed, as the payload's first `bytes` bytes are): what the game builds in a block it allocated */
void *heap_block_record(const Block *b, s32 sid, u32 bytes);
/* The payload of a handle as a record of type `sid`: the slot names that record from here on (made from the payload's bytes when the slot names none of
 * that type yet: what the original's code reads in place, a note image read as a profile block or a ghost block). NULL for a free slot. */
void *heap_handle_record(HandleSlot *slot, s32 sid);
/* the record of type `sid` over the place `payload` names whose first `bytes` bytes keep what the block holds (the original's allocator does not clear) */
void *heap_record_reuse(s32 sid, void *payload, u32 bytes);
/* Views. The original's code reads the bytes of a place as records of more than one type (a table laid out over a resource's bytes, the control
 * record of a level object that one caller reads as its category record and another as an AnimCtl). A view is the record of one type at a place:
 * one view of a byte is active (it holds the bytes); asking for a view of another type over them writes the active views into the arena, makes
 * them dormant (their hosts stay valid) and reads the asked one from the arena bytes. A place is an arena byte or a member of a record over a
 * payload (an active or dormant view among them); `offset` is the distance in the original's bytes from the place to the record.
 *   heap_view(sid, place, offset)       the record of type sid there (an element of an active record array of sid when one holds the place)
 *   heap_view_new(sid, place, offset)   the same, as a new zeroed record (the game lays a record out in a block it allocated)
 *   heap_place_at(place, offset)        the arena byte `offset` bytes from the place (a place with no record type: only addressed)
 *   heap_place_offset(from, to)         the distance in the original's bytes from one place of a heap to another
 *   heap_is_place(p)                    p is a heap place */
void *heap_view(s32 sid, const void *place, s32 offset);
void *heap_view_new(s32 sid, const void *place, s32 offset);
void *heap_place_at(const void *place, s32 offset);
s32 heap_place_offset(const void *from, const void *to);
int heap_is_place(const void *p);
/* the slot a payload pointer names when it is a handle (a slot of one of the heap's handle tables), else NULL */
HandleSlot *heap_handle_of(const Heap *h, const void *payload);
void heap_payload_move(void *dst, const void *src, u32 size);   /* memmove of one payload over another in the arena (compaction) */
u32 heap_alloc_addr(Heap *h, u32 size);        /* heap_alloc: the original's address of the payload (h NULL: the default heap); the loaders' base value */
u32 heap_alloc_top_addr(Heap *h, u32 size);    /* heap_alloc_top: the same */
void *heap_alloc_at_place(void *at, u32 size);  /* heap_alloc_at: the payload that starts at `at` (the place the block is claimed at) */
void heap_free_payload(void *payload, s32 tag);   /* heap_free */
u32 heap_block_size_of(const void *payload); /* heap_block_size */
/* called with the arena place and size of the payload bytes a release ends (heap_free, the source and target of a payload move, the part a resize
 * gives up), before the records over them end: objects made from the bytes of a block, such as the font metrics, are dropped */
void heap_free_hook_add(void (*fn)(void *payload, u32 size));   /* every hook added stays (added once per function) */
/* The payload bytes [place, place + size) of a heap leave their block: the records over them end and the free hooks run. The original only reuses
 * the bytes; the records made over them end here. */
void heap_payload_release(const void *place, u32 size);
void heap_block_release(const Block *b);   /* heap_payload_release of the whole payload of block b */
/* n bytes of the game heap from the original's address `at` on, as the game's memory holds them now: the arena's bytes, the records over them written
 * in first. For a read the original makes past the end of a payload into what follows it (the rest of the block, the next block's header and
 * payload): road_data_load.c, a route point past the last route list. */
void heap_bytes(u32 at, u8 *dst, u32 n);
/* the bytes a load puts at the original's addresses [at, at + n) (load_data_section, clear_code_section: an overlay's sections in the
 * overlay region): the part a heap holds goes into its arena (a later read of those payload bytes sees them, as the original's memory does) */
void heap_arena_fill(u32 at, const u8 *bytes, u32 n);
void heap_arena_clear(u32 at, u32 n);                                 /* [at, at + n) cleared (an overlay's bss): the arena bytes a heap holds there zeroed */

/* byte access by place (an arena byte, or a member of a record over a payload): the arena byte; n bytes read (the records over them written in
 * first); n bytes written (the records over them written in first, then read again from the bytes) */
u8 *heap_arena_place(const void *p);
void heap_read(const void *place, u8 *dst, u32 n);
/* the bytes heap_read gives, without writing the active records back into the arena: a view pass (the renderer's page source) reads the
 * state and never changes it, so the simulation's bytes never depend on whether this machine drew a frame (plans/online.md sim and view) */
void heap_read_view(const void *place, u8 *dst, u32 n);
/* between these, the reads of a state that does not change (a frame build's pages: gfx_page_index_begin) find the active records over their
 * bytes by a search instead of a walk of the list; the bytes they read are the same */
void heap_flushed_reads_begin(void);
void heap_flushed_reads_end(void);
void heap_write(void *place, const u8 *src, u32 n);

/* Typed allocation: the payload as host memory the caller indexes directly (no address). */
void *heap_alloc_bytes(Heap *h, u32 size);                                /* heap_alloc: the payload as `size` bytes */
void *heap_alloc_top_bytes(Heap *h, u32 size);                            /* heap_alloc_top: the same, at the top of the heap */
/* heap_alloc of count * n64_stride bytes, the payload as `count` contiguous records of struct `sid` (zeroed): element k is ((T *)p)[k] */
void *heap_alloc_records(Heap *h, s32 sid, u32 count, u32 n64_stride);
/* the same records over a payload the caller allocated (count * n64_stride bytes of it) */
void *heap_records_over_range(void *payload, s32 sid, u32 count, u32 n64_stride);
/* the same records made from what the bytes hold (the original's allocator does not clear: a record the game writes only in part keeps the rest) */
void *heap_records_reuse(void *payload, s32 sid, u32 count, u32 n64_stride);
/* heap_alloc of `size` bytes, the payload as the records of struct `sid` at its original stride that fill it (zeroed; at least one): a table whose
 * first record the caller types */
void *heap_alloc_table(Heap *h, s32 sid, u32 size);
/* the records of struct `sid` at its original stride that fill the `size` bytes of a heap_alloc payload (zeroed; at least one): the table of
 * heap_alloc_table over a payload the caller allocated */
void *heap_table_at(void *payload, s32 sid, u32 size);
/* the place in the same payload that the original's (address + add) & ~mask names (an aligned buffer inside a block) */
void *heap_payload_align(void *payload, u32 add, u32 mask);
/* the original's address of the byte p points at inside a heap (an arena byte, a member of a record over a payload, a handle slot): the value the
 * original stores in its data (relocated resource words, record keys); a fault for a pointer that is in no heap */
u32 heap_payload_origin(const void *p);
/* the payload of the overlay region block (0x30F80 bytes at OVERLAY_REGION_ORIGIN in the original) for heap_alloc_at / heap_free */
void *overlay_region(void);

/* ---- the heap arena */
Heap *heap_create(u32 origin, u32 end_origin);                       /* the arena of a heap whose header the original keeps at `origin` (heap_system_init's constants): header record + arena; heap_init fills the members */
u32 heap_block_pos(const Block *b);                                  /* the block's position: its header offset from the heap's origin */
Heap *heap_of_block(const Block *b);                                 /* the heap the block belongs to */
/* a block header at position pos of heap h with those members (heap_block_new, the header heap_compact / heap_block_relocate / heap_alloc_at write) */
Block *heap_block_create(Heap *h, u32 pos, Block *next, Block *prev, u32 size, int used, void *owner, s32 tag);
void heap_block_drop(Block *b);                                      /* a header that a merge or a header written over it ends (its bytes become payload bytes) */
void heap_block_sync(Block *b);                                      /* write the header members into the arena bytes (after a member store) */
void heap_sync(Heap *h);                                             /* the heap header and every block header of the chain into the arena */
u8 *heap_place(Heap *h, u32 pos);                                    /* the arena byte at position pos */
u32 heap_pos_of(const Heap *h, const void *p);                       /* the position of an arena byte or of a record member over a payload */
Block *heap_block_holding(Heap *h, const void *p);                   /* the block whose header or payload holds the arena byte p (NULL: none) */
u32 heap_end_pos(const Heap *h);                                     /* the arena's size: end - origin */
/* the place a pointer into a payload names after the payload is freed: the same arena bytes (records over the block end, their bytes stay) */
void *heap_stale_place(const void *p);

/* ---- serializer side (export / import of arenas: the importer lane) */
Heap *heap_nth(unsigned i);                                          /* the i-th arena made by heap_create (NULL past the last) */
typedef struct HeapRecordEntry {
    Heap *heap;
    u32 pos;                /* position of the record's first byte (element 0) */
    u32 bytes;              /* the original's bytes the record holds (count * stride for an array) */
    s32 sid;
    u32 count, stride;      /* elements and their original stride (1, the struct's size for a single record) */
    void *host;             /* count native records */
    int owned;              /* 1: made here (registered with record_register, freed by the release); 0: the importer's (heap_adopt_record) */
    int active;             /* 1: the view that holds the bytes (registered, flushed, reloaded); 0: a dormant view of them (heap_view) */
} HeapRecordEntry;
const HeapRecordEntry *heap_record_nth(unsigned i);
/* the first record (in heap_record_nth order) whose native bytes hold p, NULL: none (an index by host address, rebuilt as the list changes) */
const HeapRecordEntry *heap_record_containing(const void *p);
/* the harness import: a Heap the importer made (origin, arena, Block.pos / Block.heap set) joins the list heap_nth gives (it replaces the heap of the
 * same origin); a record the importer made over a payload joins the record list (the serializer keeps owning it: the release only drops the entry).
 * heap.c calls both itself for heap.default_heap's chain and its handle tables at the first lookup after an import. */
void heap_adopt(Heap *h);
void heap_adopt_record(Heap *h, u32 pos, s32 sid, u32 count, u32 stride, void *host);                    /* the i-th live record over a payload (NULL past the last) */

/* Records the caller keeps (decoded tables of a resource: the road tables, the font metrics) that stand for the original's `count` records of
 * struct sid, `stride` bytes apart, at a heap place: the record list names them by that place (heap_payload_origin, the record codec's words),
 * they are registered, flushed into and reloaded from the arena bytes as the records over a payload are, and end with the release of those bytes
 * or with heap_records_detach (the host stays the caller's). */
void heap_records_attach(s32 sid, const void *place, void *host, u32 count, u32 stride);
void heap_records_detach(const void *host);
/* a pointer into a record over a payload after it ended (its bytes released or reused, a caller's records detached): the address the record had, as
 * the original's word keeps it; 0 when p is in none (the last 1024 ended records are kept, a caller's until its host bytes are attached again) */
int n64_heap_stale_origin(const void *p, u32 *word);
#endif
