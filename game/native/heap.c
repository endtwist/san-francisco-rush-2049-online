/*
 * heap.c -- the native heap (heap.h): heap arenas, block headers by position, records over payloads, and the mirror of game/memory/heap_*.c.
 */
#include "native/heap.h"
#include "native/view_pass.h"
#include "native/address_sort.h"
#include <stddef.h>
#include <stdio.h>

static void view_pass_sim_alloc_begin(s32 sid, u32 pos);
static void view_pass_sim_alloc_end(void);
#include <stdlib.h>
#include <string.h>

#define HEAP_POISON_WORD 0x7FFF0BADu
#define OVERLAY_REGION_ORIGIN 0x8038A400u   /* the overlay region block's payload in the original */

/* the Heap header's bytes: magic, next heap, first block, last block, end, handle limit (u16), handle table {count, slot array, next table} */
enum { HH_MAGIC = 0, HH_NEXT = 4, HH_FIRST = 8, HH_LAST = 12, HH_END = 16, HH_MAX_HANDLES = 20, HH_TBL_COUNT = 24, HH_TBL_SLOTS = 28, HH_TBL_NEXT = 32 };
/* a Block header's bytes: magic, next, prev, payload size, owner (the handle slot), used, tag, lock */
enum { BH_MAGIC = 0, BH_NEXT = 4, BH_PREV = 8, BH_SIZE = 12, BH_OWNER = 16, BH_USED = 20, BH_TAG = 21, BH_LOCK = 22 };

/* ---------------------------------------------------------------------------------------------- arenas */
#define HEAPS_MAX 8
static Heap *heaps[HEAPS_MAX];
static unsigned nheaps;


static void records_end(Heap *h, u32 pos, u32 len);

Heap *heap_nth(unsigned i) { return i < nheaps ? heaps[i] : NULL; }

Heap *heap_create(u32 origin, u32 end_origin)
{
    Heap *h;

    if (end_origin <= origin) pp_fault("heap_create: empty heap", origin);
    for (unsigned i = 0; i < nheaps; i++) {
        h = heaps[i];
        if (h->origin != origin) continue;
        /* the same heap made again (heap_system_init called once more): its records end, its bytes stay what the memory holds */
        records_end(h, 0, heap_end_pos(h));
        if (end_origin != h->end) {
            u32 old = heap_end_pos(h);
            arena_unregister(h->arena);
            h->arena = realloc(h->arena, end_origin - origin);
            if (h->arena == NULL) pp_fault("heap_create: out of host memory for the arena", end_origin - origin);
            if (end_origin - origin > old) memset(h->arena + old, 0, end_origin - origin - old);
            h->end = end_origin;
            arena_register(origin, end_origin - origin, h->arena, h);
        }
        h->first = h->last = NULL;
        return h;
    }
    if (nheaps == HEAPS_MAX) pp_fault("heap_create: too many heaps", origin);
    h = calloc(1, sizeof *h);
    if (h == NULL) pp_fault("heap_create: out of host memory", origin);
    h->origin = origin;
    h->end = end_origin;
    h->arena = calloc(1, end_origin - origin);
    if (h->arena == NULL) pp_fault("heap_create: out of host memory for the arena", end_origin - origin);
    heaps[nheaps++] = h;
    arena_register(origin, end_origin - origin, h->arena, h);        /* the address map and the export know the arena's bytes */
    record_register(SID_Heap, origin, h, 1, layout_structs[SID_Heap].n64_size);   /* and the header record over its first bytes */
    return h;
}

u32 heap_end_pos(const Heap *h) { return h->end - h->origin; }
u8 *heap_place(Heap *h, u32 pos)
{
    if (pos > heap_end_pos(h)) pp_fault("heap_place: past the arena", pos);
    return h->arena + pos;
}
u32 heap_block_pos(const Block *b) { return b->pos; }
Heap *heap_of_block(const Block *b) { return b->heap; }

static void put32(u8 *d, u32 v) { d[0] = (u8)(v >> 24); d[1] = (u8)(v >> 16); d[2] = (u8)(v >> 8); d[3] = (u8)v; }
static void put16(u8 *d, u16 v) { d[0] = (u8)(v >> 8); d[1] = (u8)v; }

static int in_arena(const Heap *h, const void *p) { return (const u8 *)p >= h->arena && (const u8 *)p < h->arena + heap_end_pos(h); }

/* ---------------------------------------------------------------------------------------------- records over payloads
 * The record list holds every typed record over a payload, and every view: a place of a payload may be read as records of several types (the
 * original's code reads the same bytes as one record type here and another there). One view of a byte is active at a time: it holds the bytes
 * (registered with the serializer, written by a flush, read again by a reload). Asking for a view of another type at overlapping bytes writes the
 * active views there into the arena and makes them dormant (their hosts stay valid, a pointer to them still names their place), then reads the
 * asked view from the arena bytes. A dormant view asked for again is read again in place. Lookups go through two hash tables: by heap position
 * and by host. */
typedef struct Rec {
    HeapRecordEntry r;
    struct Rec *pos_next;    /* chain of the position hash */
    struct Rec *host_next;   /* chain of the host hash */
    unsigned slot;           /* index in recs */
    int registered;          /* registered with the serializer (record_register) */
    int caller;              /* the host is the caller's (heap_records_attach): registered here, not freed */
} Rec;

static Rec **recs;
static unsigned nrecords, records_cap;
#define REC_HASH 16384u
static Rec *by_pos[REC_HASH];
static Rec *by_host[REC_HASH];
static const Rec *last_holding;   /* the record the last host lookup found */

static unsigned records_generation;   /* changes whenever a record joins or leaves the list (the host index below is rebuilt) */
static void flushed_reads_stale(void);

const HeapRecordEntry *heap_record_nth(unsigned i) { return i < nrecords ? &recs[i]->r : NULL; }

static u32 native_size_of(s32 sid) { return layout_structs[sid].native_size; }
static size_t host_bytes(const HeapRecordEntry *r) { return (size_t)(r->count ? r->count : 1) * native_size_of(r->sid); }

/* The records by host address: the list sorted by the start of each record's native bytes, with the largest end so far, rebuilt when the list
 * changed. heap_record_containing answers what a scan of heap_record_nth in order would (the first record whose bytes hold p) without the scan:
 * a native image of a long session (thousands of road polygon views) asked it for every pointer it wrote. */
typedef struct HostSpan { const u8 *lo, *hi; const u8 *max_hi; unsigned slot; const Rec *rec; } HostSpan;
/* NEW (the online version): the index is a cache. Who asks first in a field (a view pass's lookup may) decides when it is rebuilt, so in an
 * online match its memory is the view zone's and its statics a view region (heap_record_index_region): they stay out of snapshots and the sim
 * hash, and a restore drops the index (heap_record_index_drop). A dropped index (or one whose generation differs) is still used when the list
 * is the one it was built from, entry by entry (`listed`: each slot's record and host bytes at the build), which a rollback to a state of the
 * same records finds without the sort. */
typedef struct ListedRec { const Rec *rec; const u8 *lo, *hi; } ListedRec;
static struct {
    HostSpan *spans;
    HostSpan *sort_scratch;
    ListedRec *listed;   /* the record list the spans were built from, in list order */
    unsigned nspans, spans_cap, spans_generation;
    int dropped;
} record_index = { NULL, NULL, NULL, 0, 0, ~0u, 1 };
#define spans record_index.spans
#define nspans record_index.nspans
#define spans_cap record_index.spans_cap
#define spans_generation record_index.spans_generation

void heap_record_index_region(const void **p, size_t *n)
{
    *p = &record_index;
    *n = sizeof record_index;
}

void heap_record_index_drop(void)
{
    record_index.dropped = 1;
}

/* the index holds the list as it is now: the same records in the same slots over the same host bytes */
static int spans_match_list(void)
{
    if (record_index.listed == NULL || nspans != nrecords) return 0;
    for (unsigned i = 0; i < nrecords; i++) {
        const ListedRec *l = &record_index.listed[i];
        if (l->rec != recs[i] || l->lo != (const u8 *)recs[i]->r.host || l->hi != l->lo + host_bytes(&recs[i]->r)) return 0;
    }
    return 1;
}

static void spans_rebuild(void)
{
    if (spans_cap < nrecords) {
        spans_cap = nrecords + 256;
        view_alloc_enter();
        spans = realloc(spans, spans_cap * sizeof *spans);
        record_index.sort_scratch = realloc(record_index.sort_scratch, spans_cap * sizeof *record_index.sort_scratch);
        record_index.listed = realloc(record_index.listed, spans_cap * sizeof *record_index.listed);
        view_alloc_leave();
        if (spans == NULL || record_index.sort_scratch == NULL || record_index.listed == NULL)
            pp_fault("heap: out of host memory for the record index", spans_cap);
    }
    nspans = nrecords;
    for (unsigned i = 0; i < nrecords; i++) {
        spans[i].lo = recs[i]->r.host;
        spans[i].hi = spans[i].lo + host_bytes(&recs[i]->r);
        spans[i].rec = recs[i];
        record_index.listed[i] = (ListedRec){ recs[i], spans[i].lo, spans[i].hi };
    }
    address_sort(spans, nspans, sizeof *spans, offsetof(HostSpan, lo), record_index.sort_scratch);
    for (unsigned i = 0; i < nspans; i++)
        spans[i].max_hi = i > 0 && spans[i - 1].max_hi > spans[i].hi ? spans[i - 1].max_hi : spans[i].hi;
}

static void spans_ready(void)
{
    if (spans_generation == records_generation && !record_index.dropped) return;
    if (!spans_match_list()) spans_rebuild();
    spans_generation = records_generation;
    record_index.dropped = 0;
}

const HeapRecordEntry *heap_record_containing(const void *p)
{
    const u8 *q = p;
    const Rec *best = NULL;
    unsigned lo = 0, hi;

    spans_ready();
    hi = nspans;
    while (lo < hi) {   /* the first span starting past q */
        unsigned mid = (lo + hi) / 2;
        if (spans[mid].lo <= q) lo = mid + 1;
        else hi = mid;
    }
    while (lo > 0 && spans[lo - 1].max_hi > q) {   /* every span that may hold q: the first one in list order wins */
        const HostSpan *s = &spans[--lo];
        if (q >= s->lo && q < s->hi && (best == NULL || s->rec->slot < best->slot)) best = s->rec;
    }
    return best != NULL ? &best->r : NULL;
}

static unsigned pos_hash(const Heap *h, u32 pos) { return (unsigned)((((uintptr_t)h >> 4) * 2654435761u) ^ (pos * 40503u)) & (REC_HASH - 1); }
static unsigned host_hash(const void *host) { return (unsigned)(((uintptr_t)host >> 3) * 2654435761u) & (REC_HASH - 1); }

static void rec_register(Rec *e)
{
    if (!e->registered) {
        /* a single record over fewer bytes than its type (a table the caller allocated short: PickSlots of count * 8 bytes) holds only those bytes: the
         * bytes past them are the next block's (its header) */
        u32 held = e->r.count <= 1 && e->r.bytes != 0 && e->r.bytes < e->r.stride ? e->r.bytes : e->r.stride;
        record_register(e->r.sid, e->r.heap->origin + e->r.pos, e->r.host, e->r.count, held);
        e->registered = 1;
    }
}
static void rec_unregister(Rec *e)
{
    if (e->registered) {
        record_unregister(e->r.host);
        e->registered = 0;
    }
}

static int overlaps(const HeapRecordEntry *r, const Heap *h, u32 pos, u32 len)
{
    return r->heap == h && r->pos < pos + len && pos < r->pos + (r->bytes ? r->bytes : 1);
}

/* the active records of h that overlap [pos, pos + len) go dormant: their members into the arena first */
static void views_deactivate(Heap *h, u32 pos, u32 len, const Rec *keep)
{
    for (unsigned i = 0; i < nrecords; i++) {
        Rec *e = recs[i];
        HeapRecordEntry *r = &e->r;
        if (e == keep || !r->active || !overlaps(r, h, pos, len)) continue;
        records_encode(r->sid, r->host, r->count, r->stride, h->origin + r->pos, h->arena + r->pos);
        rec_unregister(e);
        r->active = 0;
        flushed_reads_stale();
    }
}

/* a new entry of the record list, active: `host` the importer's record (not registered or freed here), or NULL: a new zeroed record made and
 * registered here. The active records over its bytes go dormant first. */
static Rec *record_entry(Heap *h, u32 pos, s32 sid, u32 count, u32 stride, u32 bytes, void *imported)
{
    int in_view = view_pass_active();
    void *host;
    Rec *e;

    if (in_view) view_pass_sim_alloc_begin(sid, pos);   /* a record a view pass makes (an allocation it draws with) is the simulation's */
    host = imported != NULL ? imported : calloc(count ? count : 1, native_size_of(sid));
    e = calloc(1, sizeof *e);
    if (host == NULL || e == NULL) pp_fault("heap: out of host memory for a record", pos);
    if (imported == NULL) views_deactivate(h, pos, bytes ? bytes : 1, NULL);
    if (nrecords == records_cap) {
        records_cap = records_cap ? records_cap * 2 : 64;
        recs = realloc(recs, records_cap * sizeof *recs);
        if (recs == NULL) pp_fault("heap: out of host memory for the record list", records_cap);
    }
    e->r.heap = h;
    e->r.pos = pos;
    e->r.bytes = bytes;
    e->r.sid = sid;
    e->r.count = count;
    e->r.stride = stride;
    e->r.host = host;
    e->r.owned = imported == NULL;
    e->r.active = 1;
    e->slot = nrecords;
    recs[nrecords++] = e;
    records_generation++;
    flushed_reads_stale();
    e->pos_next = by_pos[pos_hash(h, pos)];
    by_pos[pos_hash(h, pos)] = e;
    e->host_next = by_host[host_hash(host)];
    by_host[host_hash(host)] = e;
    if (imported == NULL) rec_register(e);
    else e->registered = 1;   /* the importer registered it */
    if (in_view) view_pass_sim_alloc_end();
    return e;
}

static void *record_add(Heap *h, u32 pos, s32 sid, u32 count, u32 stride, u32 bytes) { return record_entry(h, pos, sid, count, stride, bytes, NULL)->r.host; }

static void stale_keep(const HeapRecordEntry *r);

/* entry e leaves the list; its host keeps the address it had for a while (stale_keep, which frees a host made here when its entry goes) */
static void record_drop(Rec *e)
{
    Rec **p;
    unsigned slot = e->slot;

    if (e->caller || e->r.owned)
        stale_keep(&e->r);   /* the host (freed with the entry later, when made here) keeps the address it had */

    for (p = &by_pos[pos_hash(e->r.heap, e->r.pos)]; *p != e; p = &(*p)->pos_next) {}
    *p = e->pos_next;
    for (p = &by_host[host_hash(e->r.host)]; *p != e; p = &(*p)->host_next) {}
    *p = e->host_next;
    if (e->r.owned || e->caller)
        rec_unregister(e);
    recs[slot] = recs[--nrecords];
    recs[slot]->slot = slot;
    records_generation++;
    flushed_reads_stale();
    if (last_holding == e) last_holding = NULL;
    free(e);
}

void heap_adopt(Heap *h)
{
    for (unsigned i = 0; i < nheaps; i++) {
        if (heaps[i] == h) return;
        if (heaps[i]->origin == h->origin) {   /* an import replaces the heap of that origin */
            records_end(heaps[i], 0, heap_end_pos(heaps[i]));
            heaps[i] = h;
            return;
        }
    }
    if (nheaps == HEAPS_MAX) pp_fault("heap_adopt: too many heaps", h->origin);
    heaps[nheaps++] = h;
}

void heap_adopt_record(Heap *h, u32 pos, s32 sid, u32 count, u32 stride, void *host)
{
    record_entry(h, pos, sid, count, stride, count * stride, host);   /* the importer's record: registered and freed by the serializer */
}

/* the original's offset, in record r, of the member that host byte p (inside r's hosts) names */
static u32 record_member_off(const HeapRecordEntry *r, const void *p)
{
    u32 size = native_size_of(r->sid);
    size_t d = (size_t)((const u8 *)p - (const u8 *)r->host);
    u32 k = (u32)(d / size), rem = (u32)(d % size);
    const LayoutStruct *st = &layout_structs[r->sid];
    const LayoutMember *m = &layout_members[st->first];
    u32 off = ~0u;

    if (rem == 0) off = 0;
    for (u32 j = 0; j < st->nmem && off == ~0u; j++, m++) {
        u32 esz = (m->kind == KIND_PTR || m->kind == KIND_FN) ? (u32)sizeof(void *) : (m->kind == KIND_BYTES ? 1u : m->width);
        u32 span = m->kind == KIND_BYTES ? m->count : esz * m->count;
        if (rem >= m->native_off && rem < m->native_off + span) {
            u32 e = rem - m->native_off;
            if (m->kind == KIND_BYTES) off = m->n64_off + e;
            else if (e % esz == 0) off = m->n64_off + (e / esz) * m->es;
        }
    }
    if (off == ~0u) pp_fault("heap: pointer into the padding of a record over a payload", r->pos);
    return k * r->stride + off;
}

/* The records whose bytes went (released, reused for other records, or a caller's detached: heap_records_attach): a pointer the game still holds
 * into one is the address the record had, as the original's word keeps the address of the freed bytes (route_pts after the track select released
 * the track blob it decoded, a car model slot's buffer after its block went). A caller's host stays the caller's; a host made here is kept (not
 * freed) while its entry lasts, so no new record takes its memory and the pointer keeps naming the old place. An entry lasts until its host bytes
 * are attached again: the original's word keeps the freed address for as long as the game holds it, and a heap reset ends every record at once
 * (pt_race_end 16370: the models' obj words, venue_whdr and car_model_slots name records of the freed race heap; about 6000 entries by the end
 * of that session), so no count bounds the list. */
typedef struct StaleRecord { HeapRecordEntry r; u32 origin; } StaleRecord;
static StaleRecord *stale;
static unsigned nstale, stale_cap;

static void stale_remove(unsigned i)
{
    if (stale[i].r.owned) free(stale[i].r.host);
    stale[i] = stale[--nstale];
}

/* the entries whose hosts overlap [host, host + bytes) end: those host bytes stand for other records now (a caller's host attached again) */
static void stale_forget(const void *host, size_t bytes)
{
    for (unsigned i = 0; i < nstale;) {
        const u8 *lo = (const u8 *)stale[i].r.host;
        if (lo < (const u8 *)host + bytes && (const u8 *)host < lo + host_bytes(&stale[i].r)) stale_remove(i);
        else i++;
    }
}

static void stale_keep(const HeapRecordEntry *r)
{
    stale_forget(r->host, host_bytes(r));
    if (nstale == stale_cap) {
        unsigned cap = stale_cap ? 2 * stale_cap : 1024;
        StaleRecord *grown = (StaleRecord *)realloc(stale, (size_t)cap * sizeof *grown);

        if (grown == NULL) pp_fault("stale_keep: out of memory", cap);
        stale = grown;
        stale_cap = cap;
    }
    stale[nstale].r = *r;
    stale[nstale].origin = r->heap->origin + r->pos;
    nstale++;
}

int n64_heap_stale_origin(const void *p, u32 *word)
{
    for (unsigned i = 0; i < nstale; i++) {
        const HeapRecordEntry *r = &stale[i].r;
        if ((const u8 *)p < (const u8 *)r->host || (const u8 *)p >= (const u8 *)r->host + host_bytes(r)) continue;
        *word = stale[i].origin + record_member_off(r, p);
        return 1;
    }
    return 0;
}

static HeapRecordEntry *view_cache_holding(const void *p, u32 *n64_off);

/* the record list entry whose host records hold p (a view, active or dormant), and the original's offset of the member p names in it */
static HeapRecordEntry *record_holding(const void *p, u32 *n64_off)
{
    const Rec *e = by_host[host_hash(p)];

    for (; e != NULL; e = e->host_next)        /* p is the first host byte of a record: the common case */
        if (e->r.host == p) { *n64_off = 0; return (HeapRecordEntry *)&e->r; }
    if (last_holding != NULL && (const u8 *)p >= (const u8 *)last_holding->r.host && (const u8 *)p < (const u8 *)last_holding->r.host + host_bytes(&last_holding->r)) {
        *n64_off = record_member_off(&last_holding->r, p);
        return (HeapRecordEntry *)&last_holding->r;
    }
    for (unsigned i = 0; i < nrecords; i++) {
        HeapRecordEntry *r = &recs[i]->r;
        if ((const u8 *)p < (const u8 *)r->host || (const u8 *)p >= (const u8 *)r->host + host_bytes(r)) continue;
        last_holding = recs[i];
        *n64_off = record_member_off(r, p);
        return r;
    }
    return view_cache_holding(p, n64_off);
}

/* write the active records that overlap [pos, pos + len) of heap h back into the arena (a move or a byte read sees what they hold) */
static void records_flush(Heap *h, u32 pos, u32 len)
{
    for (unsigned i = 0; i < nrecords; i++) {
        HeapRecordEntry *r = &recs[i]->r;
        if (!r->active || !overlaps(r, h, pos, len)) continue;
        records_encode(r->sid, r->host, r->count, r->stride, h->origin + r->pos, h->arena + r->pos);
    }
}

/* the records and views that start in [pos, pos + len) of heap h end */
static void records_end(Heap *h, u32 pos, u32 len)
{
    for (unsigned i = 0; i < nrecords;) {
        Rec *e = recs[i];
        if (e->r.heap == h && e->r.pos >= pos && e->r.pos < pos + len) record_drop(e);
        else i++;
    }
}

static u32 arena_word(const Heap *h, u32 pos) { const u8 *s = h->arena + pos; return (u32)s[0] << 24 | (u32)s[1] << 16 | (u32)s[2] << 8 | s[3]; }

/* A heap the import of an image made (heap.default_heap's chain: Heap.origin / arena, Block.pos / heap set by the importer) joins the arena list, and
 * its handle tables the record list: their places are what the header bytes in the arena name (slot array +28, next table +32; a table's slots +4,
 * next +8). */
static void adopt_imported(void)
{
    for (Heap *h = heap.default_heap; h != NULL; h = h->next) {
        unsigned i;
        for (i = 0; i < nheaps && heaps[i] != h; i++) {}
        if (i < nheaps) continue;
        heap_adopt(h);
        if (h->tbl_slots != NULL && arena_word(h, HH_TBL_SLOTS) > h->origin)
            heap_adopt_record(h, arena_word(h, HH_TBL_SLOTS) - h->origin, SID_HandleSlotArray, 1, layout_structs[SID_HandleSlotArray].n64_size, h->tbl_slots);
        {
            u32 at = arena_word(h, HH_TBL_NEXT);
            for (HeapHandleTable *t = h->tbl_next; t != NULL && at > h->origin && at - h->origin + 12 <= heap_end_pos(h); t = t->next) {
                u32 tpos = at - h->origin, slots = arena_word(h, tpos + 4);
                heap_adopt_record(h, tpos, SID_HeapHandleTable, 1, layout_structs[SID_HeapHandleTable].n64_size, t);
                if (t->slots != NULL && slots > h->origin)
                    heap_adopt_record(h, slots - h->origin, SID_HandleSlotArray, 1, layout_structs[SID_HandleSlotArray].n64_size, t->slots);
                at = arena_word(h, tpos + 8);
            }
        }
    }
}

/* the heap and position of a place: an arena byte, or a member of a record over a payload (a handle slot among them) */
static Heap *place_of(const void *p, u32 *pos)
{
    u32 off;
    HeapRecordEntry *r;

    adopt_imported();

    for (unsigned i = 0; i < nheaps; i++) {
        if (in_arena(heaps[i], p)) {
            *pos = (u32)((const u8 *)p - heaps[i]->arena);
            return heaps[i];
        }
    }
    r = record_holding(p, &off);
    if (r != NULL) {
        *pos = r->pos + off;
        return r->heap;
    }
    return NULL;
}

u32 heap_pos_of(const Heap *h, const void *p)
{
    u32 pos;
    Heap *at = place_of(p, &pos);
    if (at != h) pp_fault("heap_pos_of: not a place of this heap", 0);
    return pos;
}

/* the arena byte a pointer into a payload names: a record over the payload ends with the block (record_drop frees its host), the bytes stay */
void *heap_stale_place(const void *p)
{
    u32 pos;
    Heap *h = place_of(p, &pos);
    return h != NULL ? h->arena + pos : (void *)p;
}

u32 heap_payload_origin(const void *p)
{
    u32 pos;
    Heap *h = place_of(p, &pos);
    if (h == NULL) pp_fault("heap_payload_origin: not a heap payload", 0);
    return h->origin + pos;
}

/* the original's word for a pointer member of a header: 0 for none */
static u32 origin_word(const void *p) { return p != NULL ? heap_payload_origin(p) : 0; }

/* ---------------------------------------------------------------------------------------------- headers */
static u32 block_word(const Block *b) { return b != NULL ? b->heap->origin + b->pos : 0; }

void heap_block_sync(Block *b)
{
    u8 *d = heap_place(b->heap, b->pos);
    put32(d + BH_MAGIC, b->magic);
    put32(d + BH_NEXT, block_word(b->next));
    put32(d + BH_PREV, block_word(b->prev));
    put32(d + BH_SIZE, b->size);
    put32(d + BH_OWNER, origin_word(b->owner));
    d[BH_USED] = (u8)b->used;
    d[BH_TAG] = (u8)b->tag;
    d[BH_LOCK] = b->lock;
}

void heap_sync(Heap *h)
{
    u8 *d = h->arena;
    put32(d + HH_MAGIC, h->magic);
    put32(d + HH_NEXT, h->next != NULL ? h->next->origin : 0);
    put32(d + HH_FIRST, block_word(h->first));
    put32(d + HH_LAST, block_word(h->last));
    put32(d + HH_END, h->end);
    put16(d + HH_MAX_HANDLES, h->max_handles);
    put32(d + HH_TBL_COUNT, (u32)h->tbl_count);
    put32(d + HH_TBL_SLOTS, origin_word(h->tbl_slots));
    put32(d + HH_TBL_NEXT, origin_word(h->tbl_next));
    for (Block *b = h->first; b != NULL; b = b->next) heap_block_sync(b);
}

Block *heap_block_create(Heap *h, u32 pos, Block *next, Block *prev, u32 size, int used, void *owner, s32 tag)
{
    /* the header's record is the simulation's even when a view pass made the block (a resource load the view asked for): its address
     * goes into the simulation's state (dropped[] below), so it must not depend on what this machine's view allocated before */
    view_pass_sim_scope_enter();
    Block *n = calloc(1, sizeof *n);
    view_pass_sim_scope_leave();

    if (n == NULL) pp_fault("heap_block_create: out of host memory", pos);
    if (pos + HEAP_HEADER_BYTES > heap_end_pos(h)) pp_fault("heap_block_create: header past the arena", pos);
    n->heap = h;
    n->pos = pos;
    n->next = next;
    n->prev = prev;
    n->size = size;
    n->owner = owner;
    n->used = (s8)used;
    n->tag = (s8)tag;
    n->lock = 0;
    n->magic = HEAP_MAGIC;
    record_register(SID_Block, h->origin + pos, n, 1, HEAP_HEADER_BYTES);   /* the header record: the address map resolves its place to it */
    return n;
}

/* A dropped header stays readable for a while (heap_compact reads the magic of a block heap_free merged away: the original reads the header's bytes,
 * which the poison overwrote): its members are what its place holds, and the record is freed after enough later drops. */
#define DROPPED_KEEP 1024
static Block *dropped[DROPPED_KEEP];
static unsigned ndropped;

void heap_block_drop(Block *b)
{
    const u8 *s = heap_place(b->heap, b->pos);
    unsigned slot = ndropped++ % DROPPED_KEEP;

    record_unregister(b);

    b->magic = (u32)s[BH_MAGIC] << 24 | (u32)s[BH_MAGIC + 1] << 16 | (u32)s[BH_MAGIC + 2] << 8 | s[BH_MAGIC + 3];
    free(dropped[slot]);
    dropped[slot] = b;
}

void *heap_block_payload(const Block *b) { return heap_place(b->heap, b->pos + HEAP_HEADER_BYTES); }

Block *heap_block_holding(Heap *h, const void *p)
{
    u32 pos = heap_pos_of(h, p);
    for (Block *b = h->first; b != NULL; b = b->next)
        if (pos >= b->pos && (b->next == NULL ? pos < heap_end_pos(h) : pos < b->next->pos)) return b;
    return NULL;
}

static void arena_poison(Heap *h, u32 pos, u32 size)
{
    u8 *d = heap_place(h, pos);
    for (u32 i = 0; i < (size >> 2); i++) put32(d + 4 * i, HEAP_POISON_WORD);
    roots_poison_words(h->origin + pos, size & ~3u, HEAP_POISON_WORD);   /* the statics of the model over the bytes (an overlay's) read the poison too */
}

/* ---------------------------------------------------------------------------------------------- release */
#define FREE_HOOKS_MAX 8
static void (*free_hooks[FREE_HOOKS_MAX])(void *payload, u32 size);
static unsigned nfree_hooks;

void heap_free_hook_add(void (*fn)(void *payload, u32 size))
{
    unsigned i;

    for (i = 0; i < nfree_hooks; i++) {
        if (free_hooks[i] == fn) {
            return;
        }
    }
    if (nfree_hooks == FREE_HOOKS_MAX) {
        pp_fault("heap_free_hook_add: table full", (u32)nfree_hooks);
    }
    free_hooks[nfree_hooks++] = fn;
}

static void release(Heap *h, u32 pos, u32 size)
{
    for (unsigned i = 0; i < nfree_hooks; i++) free_hooks[i](h->arena + pos, size);
    records_end(h, pos, size);
    records_end_range(h->origin + pos, size);     /* the records the import of an image made over the bytes end too (the serializer's hook) */
}

void heap_payload_release(const void *place, u32 size)
{
    u32 pos;
    Heap *h = place_of(place, &pos);
    if (h == NULL) pp_fault("heap_payload_release: not a heap place", size);
    release(h, pos, size);
}

void heap_block_release(const Block *b) { release(b->heap, b->pos + HEAP_HEADER_BYTES, b->size); }

/* memmove of the payload of one block over another (heap_compact, heap_block_relocate; sizes are multiples of 32): the records of the source are
 * written into its bytes first, the records of both ranges end, the bytes move */
void heap_payload_move(void *dst, const void *src, u32 size)
{
    u32 to, from = 0;
    Heap *h = place_of(dst, &to);

    if (h == NULL || place_of(src, &from) != h) pp_fault("heap_payload_move: not two places of one heap", size);
    records_flush(h, from, size);
    release(h, from, size);
    release(h, to, size);
    memmove(h->arena + to, h->arena + from, size);
}

void heap_bytes(u32 at, u8 *dst, u32 n)
{
    for (unsigned i = 0; i < nheaps; i++) {
        Heap *h = heaps[i];
        if (at >= h->origin && at - h->origin + n <= heap_end_pos(h)) {
            records_flush(h, at - h->origin, n);
            memcpy(dst, h->arena + (at - h->origin), n);
            return;
        }
    }
    pp_fault("heap_bytes: not bytes of a heap", at);
}

/* the active records that overlap [pos, pos + len) of heap h read their bytes again from the arena (a write of those bytes) */
static void records_reload(Heap *h, u32 pos, u32 len)
{
    for (unsigned i = 0; i < nrecords; i++) {
        HeapRecordEntry *r = &recs[i]->r;
        if (!r->active || !overlaps(r, h, pos, len)) continue;
        records_decode(r->sid, h->arena + r->pos, r->host, r->count, r->stride, h->origin + r->pos);
    }
}

/* bytes a load puts at the original's addresses [at, at + n) (a data section, a cleared code section of an image the boot loads): the part a heap
 * holds goes into its arena, and the records over it read it */
void heap_arena_fill(u32 at, const u8 *bytes, u32 n)
{
    for (unsigned i = 0; i < nheaps; i++) {
        Heap *h = heaps[i];
        u32 lo = at > h->origin ? at : h->origin, hi = at + n < h->end ? at + n : h->end;
        if (lo >= hi) continue;
        memcpy(h->arena + (lo - h->origin), bytes + (lo - at), hi - lo);
        records_reload(h, lo - h->origin, hi - lo);
    }
}

/* the bytes [at, at + n) a load clears (an overlay's bss, which the overlay loader zeroes with bzero): the part a heap holds is zeroed in its arena, and the
 * records over it read it */
void heap_arena_clear(u32 at, u32 n)
{
    for (unsigned i = 0; i < nheaps; i++) {
        Heap *h = heaps[i];
        u32 lo = at > h->origin ? at : h->origin, hi = at + n < h->end ? at + n : h->end;
        if (lo >= hi) continue;
        memset(h->arena + (lo - h->origin), 0, hi - lo);
        records_reload(h, lo - h->origin, hi - lo);
    }
}

static Heap *place_checked(const void *p, u32 n, u32 *pos, const char *what)
{
    Heap *h = place_of(p, pos);
    if (h == NULL || *pos + n > heap_end_pos(h)) pp_fault(what, n);
    return h;
}

u8 *heap_arena_place(const void *p)
{
    u32 pos;
    Heap *h = place_checked(p, 0, &pos, "heap_arena_place: not a heap place");
    return h->arena + pos;
}

void heap_read(const void *place, u8 *dst, u32 n)
{
    u32 pos;
    Heap *h = place_checked(place, n, &pos, "heap_read: not bytes of a heap");
    records_flush(h, pos, n);
    memcpy(dst, h->arena + pos, n);
}

/* ---- the active records by page, for the reads of a frame build (heap_flushed_reads_begin) ----
 * A frame build reads a few hundred pages of a state that does not change while it runs, and every read of arena bytes walked the whole record
 * list for the active records over them. Between begin and end each 4 KB page of the low 8 MB of the original's memory lists the active records
 * whose bytes reach it, in list order, so a read takes the ones over its bytes from the lists of its pages and applies them in list order, as the
 * walk does. A record that joins, leaves, goes dormant or active in between ends the lists (the reads walk the list again), and so does an
 * active record past the 8 MB. The lists are the view side's (heap_view_cache_regions). */
#define ACTIVE_PAGE_SHIFT 12u
#define ACTIVE_PAGES (0x800000u >> ACTIVE_PAGE_SHIFT)
#define ACTIVE_PHYS(a) ((a) & 0x1FFFFFFFu)
static struct {
    int on;
    u32 start[ACTIVE_PAGES + 1];   /* page p's records: item[start[p] .. start[p + 1]) */
    u32 fill[ACTIVE_PAGES];
    const Rec **item;
    unsigned cap;
} active_pages;

static void flushed_reads_stale(void) { active_pages.on = 0; }

/* the pages an active record's bytes (as overlaps() tests them) reach; 0: past the indexed pages */
static int active_page_span(const HeapRecordEntry *r, u32 *first, u32 *last)
{
    u32 lo = ACTIVE_PHYS(r->heap->origin + r->pos), hi = lo + (r->bytes ? r->bytes : 1);
    if (hi > 0x800000u || hi <= lo) return 0;
    *first = lo >> ACTIVE_PAGE_SHIFT;
    *last = (hi - 1) >> ACTIVE_PAGE_SHIFT;
    return 1;
}

void heap_flushed_reads_begin(void)
{
    u32 total = 0, first, last;

    active_pages.on = 0;
    memset(active_pages.start, 0, sizeof active_pages.start);
    for (unsigned i = 0; i < nrecords; i++) {
        const HeapRecordEntry *r = &recs[i]->r;
        if (!r->active) continue;
        if (!active_page_span(r, &first, &last)) return;   /* the reads walk the list */
        for (u32 p = first; p <= last; p++) active_pages.start[p]++;
        total += last - first + 1;
    }
    if (active_pages.cap < total) {
        active_pages.cap = total + 1024;
        view_alloc_enter();
        active_pages.item = realloc(active_pages.item, active_pages.cap * sizeof *active_pages.item);
        view_alloc_leave();
        if (active_pages.item == NULL) { active_pages.cap = 0; return; }
    }
    for (u32 p = 0, at = 0; p <= ACTIVE_PAGES; p++) { u32 c = active_pages.start[p]; active_pages.start[p] = at; at += c; }
    memset(active_pages.fill, 0, sizeof active_pages.fill);
    for (unsigned i = 0; i < nrecords; i++) {   /* in list order: each page's list is in list order */
        const HeapRecordEntry *r = &recs[i]->r;
        if (!r->active) continue;
        active_page_span(r, &first, &last);
        for (u32 p = first; p <= last; p++) active_pages.item[active_pages.start[p] + active_pages.fill[p]++] = recs[i];
    }
    active_pages.on = 1;
}

void heap_flushed_reads_end(void) { active_pages.on = 0; }

/* the active records of h over [pos, pos + n), in list order, into out (at most max); the count, or ~0u: not from the lists (walk the list) */
static unsigned active_over(const Heap *h, u32 pos, u32 n, const Rec **out, unsigned max)
{
    u32 lo = ACTIVE_PHYS(h->origin + pos), hi = lo + n, k = 0;
    if (!active_pages.on || n == 0 || hi > 0x800000u || hi <= lo) return ~0u;
    for (u32 p = lo >> ACTIVE_PAGE_SHIFT; p <= (hi - 1) >> ACTIVE_PAGE_SHIFT; p++)
        for (u32 j = active_pages.start[p]; j < active_pages.start[p + 1]; j++) {
            const Rec *e = active_pages.item[j];
            unsigned at;
            if (!overlaps(&e->r, h, pos, n)) continue;
            for (at = k; at > 0 && out[at - 1]->slot > e->slot; at--) {}   /* in list order */
            if (at > 0 && out[at - 1] == e) continue;                         /* a record of several pages: once */
            if (k == max) return ~0u;
            memmove(&out[at + 1], &out[at], (k - at) * sizeof *out);
            out[at] = e;
            k++;
        }
    return k;
}

/* bytes [pos, pos + n) of h as a flush of the active records would leave them, without the flush */
#define ACTIVE_OVER_MAX 64
static void arena_bytes_flushed(Heap *h, u32 pos, u8 *dst, u32 n)
{
    u8 *tmp = NULL;
    u32 tmp_size = 0;
    const Rec *over[ACTIVE_OVER_MAX];
    unsigned nover = active_over(h, pos, n, over, ACTIVE_OVER_MAX);
    int indexed = nover != ~0u;
    memcpy(dst, h->arena + pos, n);
    for (unsigned i = 0; i < (indexed ? nover : nrecords); i++) {   /* each active record over the range: its arena bytes as a flush would leave them */
        HeapRecordEntry *r = indexed ? (HeapRecordEntry *)&over[i]->r : &recs[i]->r;
        if (!r->active || !overlaps(r, h, pos, n)) continue;
        u32 rn = r->bytes ? r->bytes : 1;
        u32 encoded = r->count > 1 ? r->count * r->stride : layout_structs[r->sid].n64_size;   /* what records_encode writes */
        if (encoded > rn) rn = encoded;                                                       /* a flush writes all of it */
        if (r->pos + rn > heap_end_pos(h)) rn = heap_end_pos(h) - r->pos;
        u32 need = (encoded > rn ? encoded : rn) + 8;
        if (tmp_size < need) { tmp_size = need; tmp = realloc(tmp, tmp_size); if (!tmp) pp_fault("heap_read_view: out of host memory", need); }
        memset(tmp, 0, need);
        memcpy(tmp, h->arena + r->pos, rn);
        records_encode(r->sid, r->host, r->count, r->stride, h->origin + r->pos, tmp);
        u32 lo = r->pos > pos ? r->pos : pos, hi = r->pos + rn < pos + n ? r->pos + rn : pos + n;
        if (lo < hi) memcpy(dst + (lo - pos), tmp + (lo - r->pos), hi - lo);
    }
    free(tmp);
}

void heap_read_view(const void *place, u8 *dst, u32 n)
{
    u32 pos;
    Heap *h = place_checked(place, n, &pos, "heap_read_view: not bytes of a heap");
    arena_bytes_flushed(h, pos, dst, n);
}

void heap_write(void *place, const u8 *src, u32 n)
{
    u32 pos;
    Heap *h = place_checked(place, n, &pos, "heap_write: not bytes of a heap");
    records_flush(h, pos, n);
    memcpy(h->arena + pos, src, n);
    records_reload(h, pos, n);
}

/* ---------------------------------------------------------------------------------------------- lookups */
Heap *heap_default(void) { return heap.default_heap; }

/* The heap place an address the original's heap lookups take names: an arena byte or a record over a payload (place_of), or a block header
 * (the Block record over the header's bytes: the header's own address, which heap_find and heap_block_find take like any other address of the
 * block's range). */
static Heap *address_place_of(const void *p, u32 *pos)
{
    Heap *h = place_of(p, pos);

    if (h != NULL || p == NULL)
        return h;
    for (unsigned i = 0; i < nheaps; i++)
        for (const Block *b = heaps[i]->first; b != NULL; b = b->next)
            if ((const void *)b == p) {
                *pos = b->pos;
                return heaps[i];
            }
    return NULL;
}

/* heap_find @ 0x80095F8C: the last heap on the chain whose [first block, end) holds the payload */
Heap *heap_of_payload(const void *payload)
{
    u32 pos;
    Heap *at = address_place_of(payload, &pos);
    Heap *found = NULL;
    for (Heap *h = heap_default(); h != NULL; h = h->next)
        if (h == at && h->first != NULL && pos >= h->first->pos && pos < heap_end_pos(h)) found = h;
    return found;
}

/* A payload pointer that points into the slot array of one of the heap's handle tables is a handle: that slot. */
HandleSlot *heap_handle_of(const Heap *h, const void *payload)
{
    const HandleSlot *p = (const HandleSlot *)payload;
    u32 count = (u32)h->tbl_count;
    HandleSlotArray *slots = h->tbl_slots;
    const HeapHandleTable *next = h->tbl_next;

    while (slots != NULL) {
        u32 held = count < sizeof(HandleSlotArray) / sizeof(HandleSlot) ? count : (u32)(sizeof(HandleSlotArray) / sizeof(HandleSlot));   /* the slots the record holds */
        if (p >= &slots->slot[0] && p < &slots->slot[0] + held)
            return &slots->slot[p - &slots->slot[0]];
        if (next == NULL)
            break;
        count = (u32)next->count;
        slots = next->slots;
        next = next->next;
    }
    return NULL;
}

/* heap_block_find @ 0x80095EF4: the block of that tag that holds the payload; a handle (heap_handle_of) stands for the payload its slot holds. */
Block *heap_block_of_payload(Heap *h, const void *payload, s32 tag)
{
    HandleSlot *handle = heap_handle_of(h, payload);
    const void *place = handle != NULL ? handle->payload : payload;
    u32 pos;
    Block *b = h->first;

    if (address_place_of(place, &pos) != h) return NULL;
    while (b) {
        if (tag != b->tag || pos < b->pos || (b->next && pos >= b->next->pos)) b = b->next;
        else break;
    }
    return b;
}

/* ---------------------------------------------------------------------------------------------- typed records */
void *heap_block_record(const Block *b, s32 sid, u32 bytes)
{
    u32 pos = b->pos + HEAP_HEADER_BYTES;
    memset(heap_place(b->heap, pos), 0, bytes);
    return record_add(b->heap, pos, sid, 1, layout_structs[sid].n64_size, bytes);
}

/* ---- views */
/* the active record at pos of h whose type is sid and whose element starts there (a single record, or element k of an array), else NULL */
static void *active_view_at(Heap *h, u32 pos, s32 sid)
{
    for (const Rec *e = by_pos[pos_hash(h, pos)]; e != NULL; e = e->pos_next)
        if (e->r.active && e->r.heap == h && e->r.pos == pos && e->r.sid == sid) return e->r.host;
    for (unsigned i = 0; i < nrecords; i++) {   /* an element of an array record */
        const HeapRecordEntry *r = &recs[i]->r;
        if (!r->active || r->sid != sid || r->count <= 1 || r->heap != h || pos <= r->pos || pos >= r->pos + r->count * r->stride) continue;
        if ((pos - r->pos) % r->stride == 0) return (u8 *)r->host + (size_t)((pos - r->pos) / r->stride) * native_size_of(sid);
    }
    return NULL;
}

/* ---- the view passes' record cache (view_pass.h) ----
 * One entry per (heap, position, type) a view pass read without an active record: its host bytes from a pool of the view's, decoded again from
 * the arena (as a flush of the active records would leave it) at every read, so it shows what the simulation holds now. Nothing here is the
 * simulation's: the entries, the pool and the index are view regions. A full pool starts over (the pointers a view pass got earlier end). */
int view_pass_isolation;
static int view_pass_depth;

#define VIEW_CACHE_POOL_BYTES (1u << 20)
#define VIEW_CACHE_ENTRIES 16384u
#define VIEW_CACHE_HASH 4096u
typedef struct ViewCacheEntry {
    HeapRecordEntry r;            /* heap, pos, sid, bytes, stride, host (count 1, never active or registered) */
    u8 decoded[64];               /* the first bytes the last decode left in the host (VIEW_PASS_CHECK: a write through the copy) */
    int next;                     /* chain of the position index, -1 ends it */
} ViewCacheEntry;
typedef struct ViewCache {
    ViewCacheEntry entry[VIEW_CACHE_ENTRIES];
    unsigned count;
    int head[VIEW_CACHE_HASH];
    u32 pool_used;
    _Alignas(16) u8 pool[VIEW_CACHE_POOL_BYTES];
    unsigned read_this_pass[256]; /* the entries read in the current pass (VIEW_PASS_CHECK) */
    unsigned nread;
    int check;                    /* VIEW_PASS_CHECK=1 */
} ViewCache;
static ViewCache *view_cache;

static void view_cache_reset(void)
{
    view_cache->count = 0;
    view_cache->pool_used = 0;
    view_cache->nread = 0;
    for (unsigned i = 0; i < VIEW_CACHE_HASH; i++) view_cache->head[i] = -1;
}

static void view_cache_ready(void)
{
    static ViewCache cache;
    if (view_cache != NULL) return;
    view_cache = &cache;
    view_cache->check = getenv("VIEW_PASS_CHECK") != NULL;
    view_cache_reset();
}

void heap_view_cache_regions(void (*add)(void *user, const void *p, size_t n), void *user)
{
    view_cache_ready();
    add(user, &active_pages, sizeof active_pages);   /* the active records by page of a frame build's reads */
    add(user, view_cache, sizeof *view_cache);
    add(user, &view_cache, sizeof view_cache);
    add(user, &view_pass_depth, sizeof view_pass_depth);
}

void (*view_pass_alloc_enter)(void);
void (*view_pass_alloc_leave)(void);

void view_pass_enter(void)
{
    if (view_pass_depth++ == 0 && view_pass_isolation && view_pass_alloc_enter != NULL) view_pass_alloc_enter();
}

static void view_cache_check_writes(void)
{
    for (unsigned i = 0; i < view_cache->nread; i++) {
        const ViewCacheEntry *e = &view_cache->entry[view_cache->read_this_pass[i]];
        u32 n = native_size_of(e->r.sid) < sizeof e->decoded ? native_size_of(e->r.sid) : (u32)sizeof e->decoded;
        if (memcmp(e->r.host, e->decoded, n) != 0)
            fprintf(stderr, "view_pass: a view pass wrote its copy of a %s at heap position 0x%x (the write does not reach the simulation)\n",
                    layout_structs[e->r.sid].name, e->r.pos);
    }
    view_cache->nread = 0;
}

/* the simulation's words a view pass changes for its own drawing (view_pass_keep): their bytes before the pass, put back when it ends */
#define VIEW_PASS_KEPT 1024
#define VIEW_PASS_KEPT_BYTES 8
typedef struct ViewPassKept { void *at; u32 n; u8 bytes[VIEW_PASS_KEPT_BYTES]; } ViewPassKept;
static struct { ViewPassKept entry[VIEW_PASS_KEPT]; u32 n; } view_pass_kept;

void view_pass_keep(void *p, size_t n)
{
    u32 i;

    if (!view_pass_active())
        return;
    if (n > VIEW_PASS_KEPT_BYTES || view_pass_kept.n >= VIEW_PASS_KEPT)
        pp_fault("view_pass_keep: more than the pass can keep", (u32)n);
    for (i = 0; i < view_pass_kept.n; i++)
        if (view_pass_kept.entry[i].at == p)
            return;   /* kept already: the bytes before the pass */
    view_pass_kept.entry[view_pass_kept.n].at = p;
    view_pass_kept.entry[view_pass_kept.n].n = (u32)n;
    memcpy(view_pass_kept.entry[view_pass_kept.n].bytes, p, n);
    view_pass_kept.n++;
}

void view_pass_kept_region(const void **p, size_t *n)
{
    *p = &view_pass_kept;
    *n = sizeof view_pass_kept;
}

void view_pass_leave(void)
{
    if (view_pass_depth > 0 && --view_pass_depth == 0) {
        while (view_pass_kept.n > 0) {   /* the simulation's words as they were before the pass (last kept first) */
            const ViewPassKept *k = &view_pass_kept.entry[--view_pass_kept.n];
            memcpy(k->at, k->bytes, k->n);
        }
        if (view_cache != NULL && view_cache->check) view_cache_check_writes();
        if (view_pass_isolation && view_pass_alloc_leave != NULL) view_pass_alloc_leave();
    }
}

int view_pass_active(void) { return view_pass_isolation && view_pass_depth > 0; }

void view_alloc_enter(void)
{
    if (view_pass_isolation && view_pass_alloc_enter != NULL) view_pass_alloc_enter();
}

void view_alloc_leave(void)
{
    if (view_pass_isolation && view_pass_alloc_leave != NULL) view_pass_alloc_leave();
}

/* the depth each view_pass_sim_scope_enter left the view's memory at (nested loads: a font load inside a load's fixup) */
static int sim_scope_left;

void view_pass_sim_scope_enter(void)
{
    if (view_pass_active() && view_pass_alloc_leave != NULL && sim_scope_left++ == 0) view_pass_alloc_leave();
}

void view_pass_sim_scope_leave(void)
{
    if (view_pass_active() && view_pass_alloc_enter != NULL && --sim_scope_left == 0) view_pass_alloc_enter();
}

/* the host memory of a record a view pass makes comes from the simulation's side (the record list and its records are the simulation's) */
static void view_pass_sim_alloc_begin(s32 sid, u32 pos)
{
    if (view_cache != NULL && view_cache->check)
        fprintf(stderr, "view_pass: a view pass made a %s record at heap position 0x%x\n", layout_structs[sid].name, pos);
    if (view_pass_alloc_leave != NULL) view_pass_alloc_leave();
}

static void view_pass_sim_alloc_end(void)
{
    if (view_pass_alloc_enter != NULL) view_pass_alloc_enter();
}

static unsigned view_cache_hash(const Heap *h, u32 pos, s32 sid) { return (pos_hash(h, pos) ^ (unsigned)sid * 97u) & (VIEW_CACHE_HASH - 1); }

static void *view_cache_at(Heap *h, u32 pos, s32 sid, u32 stride, u32 bytes)
{
    u32 size = native_size_of(sid);
    u32 need = (size + 15u) & ~15u;
    unsigned k = view_cache_hash(h, pos, sid);
    ViewCacheEntry *e = NULL;
    u8 small[256];
    u8 *img;
    u32 n = stride > bytes ? stride : bytes;

    view_cache_ready();
    for (int i = view_cache->head[k]; i >= 0; i = view_cache->entry[i].next)
        if (view_cache->entry[i].r.heap == h && view_cache->entry[i].r.pos == pos && view_cache->entry[i].r.sid == sid) { e = &view_cache->entry[i]; break; }
    if (e == NULL) {
        if (view_cache->count == VIEW_CACHE_ENTRIES || view_cache->pool_used + need > VIEW_CACHE_POOL_BYTES) view_cache_reset();
        e = &view_cache->entry[view_cache->count];
        memset(e, 0, sizeof *e);
        e->r.heap = h;
        e->r.pos = pos;
        e->r.sid = sid;
        e->r.count = 1;
        e->r.stride = stride;
        e->r.bytes = bytes;
        e->r.host = view_cache->pool + view_cache->pool_used;
        view_cache->pool_used += need;
        e->next = view_cache->head[k];
        view_cache->head[k] = (int)view_cache->count++;
    }
    if (pos + n > heap_end_pos(h)) n = heap_end_pos(h) - pos;
    img = n + 8 <= sizeof small ? small : calloc(n + 8, 1);
    if (img == NULL) pp_fault("heap: out of host memory for a view read", n);
    memset(img, 0, n + 8);
    arena_bytes_flushed(h, pos, img, n);
    memset(e->r.host, 0, size);
    records_decode(sid, img, e->r.host, 1, stride, h->origin + pos);
    if (img != small) free(img);
    if (view_cache->check) {
        memcpy(e->decoded, e->r.host, size < sizeof e->decoded ? size : sizeof e->decoded);
        if (view_cache->nread < sizeof view_cache->read_this_pass / sizeof view_cache->read_this_pass[0])
            view_cache->read_this_pass[view_cache->nread++] = (unsigned)(e - view_cache->entry);
    }
    return e->r.host;
}

/* a host pointer into one of the view cache's copies: its entry and the original's offset of the member p names */
static HeapRecordEntry *view_cache_holding(const void *p, u32 *n64_off)
{
    if (view_cache == NULL || (const u8 *)p < view_cache->pool || (const u8 *)p >= view_cache->pool + view_cache->pool_used) return NULL;
    for (unsigned i = 0; i < view_cache->count; i++) {
        HeapRecordEntry *r = &view_cache->entry[i].r;
        if ((const u8 *)p < (const u8 *)r->host || (const u8 *)p >= (const u8 *)r->host + native_size_of(r->sid)) continue;
        *n64_off = record_member_off(r, p);
        return r;
    }
    return NULL;
}

/* the view of type sid at pos of h, `bytes` of the original's bytes (0: the record type's size): the active one, else a dormant one read again
 * from the arena, else a new one read from the arena (zero: a new zeroed record instead, what the game makes in a block it laid out) */
static void *view_at(Heap *h, u32 pos, s32 sid, u32 bytes, int zero)
{
    u32 stride = layout_structs[sid].heap_size && layout_structs[sid].span ? layout_structs[sid].span : layout_structs[sid].n64_size;   /* a view of a heap record type is the bytes its members reach (layout.h
                                                                                                  * span), not its block: one record of a record array (a CodebookNode) */
    Rec *e;
    void *host;

    if (bytes == 0) bytes = stride;
    if (pos + bytes > heap_end_pos(h)) bytes = heap_end_pos(h) - pos;   /* a record at the end of the arena holds the bytes there are */
    if (!zero && (host = active_view_at(h, pos, sid)) != NULL) return host;
    if (!zero && view_pass_active()) return view_cache_at(h, pos, sid, stride, bytes);   /* a view pass: the view's own copy (view_pass.h) */
    for (e = by_pos[pos_hash(h, pos)]; e != NULL; e = e->pos_next)
        if (e->r.heap == h && e->r.pos == pos && e->r.sid == sid && e->r.count <= 1) break;
    if (e == NULL) {
        e = record_entry(h, pos, sid, 1, stride, bytes, NULL);   /* registered and active, the record's bytes deactivated */
        if (zero) return e->r.host;   /* the record starts zeroed; the bytes stay what the block holds until a flush */
    } else {
        views_deactivate(h, pos, e->r.bytes ? e->r.bytes : 1, e);
        if (zero) memset(e->r.host, 0, native_size_of(sid));
        if (!e->r.active) {
            e->r.active = 1;
            flushed_reads_stale();
            rec_register(e);
        }
        if (zero) return e->r.host;
    }
    records_decode(sid, h->arena + pos, e->r.host, 1, stride, h->origin + pos);
    return e->r.host;
}

static Heap *view_place(const void *place, s32 offset, u32 *pos, const char *what)
{
    Heap *h = place_of(place, pos);

    if (h == NULL) pp_fault(what, (u32)offset);
    *pos += (u32)offset;
    if (*pos >= heap_end_pos(h)) pp_fault(what, *pos);
    return h;
}

void *heap_view(s32 sid, const void *place, s32 offset)
{
    u32 pos;
    Heap *h;

    for (const Rec *e = by_host[host_hash(place)]; e != NULL; e = e->host_next) {   /* the place is an active record of that type (an array's first) */
        if (e->r.host != place || e->r.sid != sid || !e->r.active) continue;
        if (offset == 0) return (void *)place;
        if (offset > 0 && e->r.count > 1 && (u32)offset % e->r.stride == 0 && (u32)offset / e->r.stride < e->r.count)
            return (u8 *)e->r.host + (size_t)((u32)offset / e->r.stride) * native_size_of(sid);
    }
    h = view_place(place, offset, &pos, "heap_view: not a heap place");
    return view_at(h, pos, sid, 0, 0);
}

void *heap_view_new(s32 sid, const void *place, s32 offset)
{
    u32 pos;
    Heap *h = view_place(place, offset, &pos, "heap_view_new: not a heap place");
    return view_at(h, pos, sid, 0, 1);
}

void *heap_place_at(const void *place, s32 offset)
{
    u32 pos;
    Heap *h = place_of(place, &pos);

    if (h == NULL || pos + (u32)offset > heap_end_pos(h)) pp_fault("heap_place_at: not a heap place", (u32)offset);
    return h->arena + pos + (u32)offset;
}

s32 heap_place_offset(const void *from, const void *to)
{
    u32 a, b = 0;
    Heap *h = place_of(from, &a);

    if (h == NULL || place_of(to, &b) != h) pp_fault("heap_place_offset: not two places of one heap", 0);
    return (s32)(b - a);
}

int heap_is_place(const void *p)
{
    u32 pos;
    return p != NULL && place_of(p, &pos) != NULL;
}

void *heap_record_reuse(s32 sid, void *payload, u32 bytes)
{
    u32 pos;
    Heap *h = place_of(payload, &pos);

    if (h == NULL) pp_fault("heap_record_reuse: not a heap place", bytes);
    return view_at(h, pos, sid, bytes, 0);
}

void *heap_handle_record(HandleSlot *slot, s32 sid)
{
    if (slot->payload != NULL)
        slot->payload = heap_record_reuse(sid, slot->payload, layout_structs[sid].n64_size);
    return slot->payload;
}

/* ---------------------------------------------------------------------------------------------- the allocator (mirror of game/memory) */
/* the first-fit step of heap_alloc / heap_init (heap_block_alloc @ 0x80097384): the block now in use; `owner` is the handle slot (NULL: none) */
static Block *block_alloc(Heap *heap, u32 size, void *owner, s32 tag)
{
    size = (size + 31) & ~31u;
    Block *b;
    for (b = heap->first; b; b = b->next)
        if (!b->used && b->size >= size) break;
    if (!b) pp_fault("heap: no free block large enough", size);
    if (b->size - size >= 64) {
        Block *n = heap_block_create(heap, b->pos + size + 32, b->next, b, b->size - size - 32, 0, NULL, 0);
        if (n->next) n->next->prev = n; else heap->last = n;
        b->next = n;
        b->size = size;
    }
    b->used = 1;
    b->owner = owner;
    b->tag = (s8)tag;
    return b;
}

u32 heap_alloc_addr(Heap *h, u32 size)
{
    Heap *heap = h ? h : heap_default();
    Block *b = block_alloc(heap, size, NULL, 0);
    heap_sync(heap);
    return heap_payload_origin(heap_block_payload(b));
}

/* heap_alloc_top @ 0x800CC3C0: the first free block that fits, searched from the end, carved from its high end */
u32 heap_alloc_top_addr(Heap *heap, u32 size)
{
    if (!heap) heap = heap_default();
    size = (size + 31) & ~31u;
    Block *b;
    for (b = heap->last; b; b = b->prev)
        if (!b->used && b->size >= size) break;
    if (!b) pp_fault("heap: no free block large enough (top)", size);
    u32 bs = b->size;
    if (bs - size >= 64) {
        Block *n = heap_block_create(heap, b->pos + bs - size, b->next, b, size, 1, NULL, 0);
        if (n->next) n->next->prev = n; else heap->last = n;
        b->next = n;
        b->size = bs - size - 32;
        b = n;
    } else {
        b->owner = NULL;
        b->used = 1;
        b->tag = 0;
    }
    heap_sync(heap);
    return heap_payload_origin(heap_block_payload(b));
}

/* heap_alloc_at @ 0x800A0FDC: a used block whose payload starts at `at` */
void *heap_alloc_at_place(void *at, u32 size)
{
    Heap *heap = heap_of_payload(at);
    u32 pos = heap_pos_of(heap, at);
    size = (size + 31) & ~31u;
    Block *b;
    for (b = heap->first; b; b = b->next)
        if (pos >= b->pos && (!b->next || pos < b->next->pos)) break;
    if (pos != b->pos + 32) {
        u32 before = pos - b->pos - 32;
        u32 bsize = b->size;
        Block *bnext = b->next, *bprev = b->prev;
        if (before < 64) heap_block_drop(b);         /* the new header overwrites part of the old one: the gap joins the block in front */
        Block *n = heap_block_create(heap, pos - 32, bnext, NULL, bsize - before, 1, NULL, 0);
        if (n->next) n->next->prev = n; else heap->last = n;
        if (before >= 64) {
            n->prev = b;
            b->next = n;
            b->size = bsize - n->size - 32;
        } else {
            n->prev = bprev;
            bprev->next = n;
            bprev->size += before;
        }
        b = n;
    }
    if (b->size - size >= 64) {
        Block *n = heap_block_create(heap, b->pos + size + 32, b->next, b, b->size - size - 32, 0, NULL, 0);
        if (n->next) n->next->prev = n; else heap->last = n;
        b->next = n;
        b->size = size;
    }
    b->owner = NULL;
    b->used = 1;
    b->tag = 0;
    heap_sync(heap);
    return heap_block_payload(b);
}

/* heap_free @ 0x80095FD8: poison the payload, free and merge with free neighbours (a header merged away is poisoned too) */
void heap_free_payload(void *payload, s32 tag)
{
    Heap *heap = heap_of_payload(payload);
    Block *block = heap ? heap_block_of_payload(heap, payload, tag) : NULL;
    if (!block) pp_fault("heap_free_payload: no such block", 0);
    heap_block_release(block);
    arena_poison(heap, block->pos + 32, block->size);
    if (block->owner) ((HandleSlot *)block->owner)->payload = NULL;   /* the handle slot that held the payload */
    Block *next = block->next;
    if (next && !next->used) {
        block->next = next->next;
        if (block->next) block->next->prev = block; else heap->last = block;
        block->size += next->size + 32;
        arena_poison(heap, next->pos, 32);
        heap_block_drop(next);
    }
    Block *prev = block->prev;
    block->owner = NULL;
    block->used = 0;
    block->tag = 0;
    block->lock = 0;
    if (prev && !prev->used) {
        prev->next = block->next;
        if (prev->next) prev->next->prev = prev; else heap->last = prev;
        prev->size += block->size + 32;
        arena_poison(heap, block->pos, 32);
        heap_block_drop(block);
    }
    heap_sync(heap);
}

/* heap_block_size @ 0x8009731C */
u32 heap_block_size_of(const void *payload)
{
    Heap *h = heap_of_payload(payload);
    return heap_block_of_payload(h, payload, 0)->size;
}

/* ---- typed allocation (heap.h) */
void *pp_heap_alloc(Heap *heap, u32 size);       /* memory/heap_alloc.c */
void *pp_heap_alloc_top(Heap *heap, u32 size);   /* memory/heap_alloc_top.c */

void *heap_alloc_bytes(Heap *h, u32 size) { return pp_heap_alloc(h, size); }
void *heap_alloc_top_bytes(Heap *h, u32 size) { return pp_heap_alloc_top(h, size); }

void *heap_records_over_range(void *payload, s32 sid, u32 count, u32 n64_stride)
{
    u32 pos;
    Heap *at = place_of(payload, &pos);

    if (at == NULL) pp_fault("heap_records_over_range: not a heap place", count * n64_stride);
    return record_add(at, pos, sid, count, n64_stride, count * n64_stride);
}

void *heap_records_reuse(void *payload, s32 sid, u32 count, u32 n64_stride)
{
    u32 pos;
    Heap *at = place_of(payload, &pos);
    void *host;

    if (at == NULL || pos + count * n64_stride > heap_end_pos(at)) pp_fault("heap_records_reuse: not bytes of a heap", count * n64_stride);
    host = record_add(at, pos, sid, count, n64_stride, count * n64_stride);
    records_decode(sid, at->arena + pos, host, count, n64_stride, at->origin + pos);
    return host;
}

void *heap_alloc_records(Heap *h, s32 sid, u32 count, u32 n64_stride) { return heap_records_over_range(pp_heap_alloc(h, count * n64_stride), sid, count, n64_stride); }

void *heap_table_at(void *payload, s32 sid, u32 size)
{
    u32 stride = layout_structs[sid].n64_size;
    u32 pos;
    Heap *at = place_of(payload, &pos);
    u32 count = stride != 0 && size / stride != 0 ? size / stride : 1;

    if (at == NULL) pp_fault("heap_table_at: not a heap place", size);
    return record_add(at, pos, sid, count, stride, size);
}

void *heap_alloc_table(Heap *h, s32 sid, u32 size) { return heap_table_at(pp_heap_alloc(h, size), sid, size); }

void *heap_payload_align(void *payload, u32 add, u32 mask)
{
    u32 at = heap_payload_origin(payload);
    return (u8 *)payload + (((at + add) & ~mask) - at);
}

void *overlay_region(void)
{
    Heap *h = heap_default();
    return heap_place(h, OVERLAY_REGION_ORIGIN - h->origin);
}

void heap_records_attach(s32 sid, const void *place, void *host, u32 count, u32 stride)
{
    u32 pos;
    Heap *h = place_of(place, &pos);
    Rec *e;

    if (h == NULL || pos + count * stride > heap_end_pos(h)) pp_fault("heap_records_attach: not bytes of a heap", count * stride);
    heap_records_detach(host);
    stale_forget(host, (size_t)(count ? count : 1) * native_size_of(sid));
    views_deactivate(h, pos, count * stride ? count * stride : 1, NULL);
    e = record_entry(h, pos, sid, count, stride, count * stride, host);
    e->registered = 0;   /* record_entry takes a given host for the importer's: this one is the caller's, registered here */
    e->r.owned = 0;
    e->caller = 1;
    rec_register(e);
}

void heap_records_detach(const void *host)
{
    for (Rec *e = by_host[host_hash(host)]; e != NULL; e = e->host_next) {
        if (e->r.host == host && e->caller) {
            record_drop(e);
            return;
        }
    }
}
