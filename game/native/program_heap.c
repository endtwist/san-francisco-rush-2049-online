/*
 * program_heap.c -- the two-zone allocator of rollback builds (program_heap.h).
 *
 * Every block has a 16-byte header: its total size (header included, a multiple of 16), the zone and a check word. A free small block
 * keeps the next block of its size list in its first payload word; a free large block keeps the next block of the address-ordered
 * large list there. A zone's allocator record (ZoneRecord) is the zone's first bytes, so a snapshot of [base, top) holds the lists too.
 */
#include "native/program_heap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <malloc/malloc.h>
#endif
#if !defined(__EMSCRIPTEN__)
#include <sys/mman.h>
#else
#include <unistd.h>
#endif

#ifndef PROGRAM_SIM_ZONE_BYTES
#define PROGRAM_SIM_ZONE_BYTES ((size_t)768 << 20)      /* reserved address space; pages are used as the top grows */
#endif
#ifndef PROGRAM_VIEW_ZONE_BYTES
#define PROGRAM_VIEW_ZONE_BYTES ((size_t)256 << 20)
#endif

#define BLOCK_ALIGN 16u
#define HEADER_BYTES 16u
#define SMALL_MAX_BLOCK 1040u                           /* blocks up to this size (1 KB of payload) use the size lists */
#define SMALL_CLASSES (SMALL_MAX_BLOCK / BLOCK_ALIGN + 1)
#define MIN_SPLIT_BLOCK 64u                             /* a large block is split only when the rest is at least this big */
#define BLOCK_CHECK 0x52424C4Bu                         /* "RBLK" */
#define ZONE_CHECK 0x525A4F4Eu                          /* "RZON" */

typedef struct BlockHeader {
    uint64_t size;
    uint32_t zone;
    uint32_t check;
} BlockHeader;
_Static_assert(sizeof(BlockHeader) == HEADER_BYTES, "block header size");

typedef struct ZoneRecord {
    uint32_t check;
    uint32_t zone;
    uint8_t *base, *top, *limit;
    BlockHeader *small_free[SMALL_CLASSES];             /* by block size / 16 */
    BlockHeader *large_free;                            /* address order */
    uint64_t allocs, frees, live_bytes, peak_bytes;
} ZoneRecord;

static ZoneRecord *zones[PROGRAM_ZONES];                /* set once at the first call, constant afterwards */
static int view_depth;

static void *payload_of(BlockHeader *b) { return (uint8_t *)b + HEADER_BYTES; }
static BlockHeader *header_of(const void *p) { return (BlockHeader *)((uint8_t *)p - HEADER_BYTES); }
static BlockHeader **next_link(BlockHeader *b) { return (BlockHeader **)payload_of(b); }

/* PROGRAM_HEAP_FIXED_BASE (native tests): the zones at this address and the next, as in every other process of the same binary, so a
 * raw memory hash compares across processes (with address randomisation off, tools/rollback/net_game.c) as it does across Wasm instances */
static uint8_t *reserve(size_t bytes, int zone)
{
#if !defined(__EMSCRIPTEN__)
    void *want = NULL;
#ifdef PROGRAM_HEAP_FIXED_BASE
    want = (void *)(uintptr_t)(PROGRAM_HEAP_FIXED_BASE + (zone ? PROGRAM_SIM_ZONE_BYTES : 0));
#endif
    (void)zone;
    void *p = mmap(want, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | (want ? MAP_FIXED : 0), -1, 0);
    return p == MAP_FAILED ? NULL : (uint8_t *)p;
#else
    (void)zone;
    void *p = sbrk((intptr_t)bytes);
    return p == (void *)-1 ? NULL : (uint8_t *)p;
#endif
}

static void zones_init(void)
{
    static const size_t sizes[PROGRAM_ZONES] = { PROGRAM_SIM_ZONE_BYTES, PROGRAM_VIEW_ZONE_BYTES };
    for (int z = 0; z < PROGRAM_ZONES; z++) {
        uint8_t *base = reserve(sizes[z], z);
        if (!base) { fputs("program_heap: cannot reserve a zone\n", stderr); abort(); }
        ZoneRecord *r = (ZoneRecord *)base;
        memset(r, 0, sizeof *r);
        r->check = ZONE_CHECK;
        r->zone = (uint32_t)z;
        r->base = base;
        r->limit = base + sizes[z];
        r->top = base + ((sizeof *r + BLOCK_ALIGN - 1) & ~(size_t)(BLOCK_ALIGN - 1));
        zones[z] = r;
    }
}

static ZoneRecord *zone_record(ProgramZone zone)
{
    if (!zones[0]) zones_init();
    return zones[zone];
}

static ZoneRecord *zone_of(const void *p)
{
    if (!p || !zones[0]) return NULL;
    for (int z = 0; z < PROGRAM_ZONES; z++)
        if ((const uint8_t *)p >= zones[z]->base && (const uint8_t *)p < zones[z]->limit) return zones[z];
    return NULL;
}

int program_heap_owns(const void *p) { return zone_of(p) != NULL; }

static size_t block_size_for(size_t size)
{
    if (size > ((size_t)1 << 40)) return 0;
    size_t n = (size + HEADER_BYTES + BLOCK_ALIGN - 1) & ~(size_t)(BLOCK_ALIGN - 1);
    return n < 2 * BLOCK_ALIGN ? 2 * BLOCK_ALIGN : n;
}

static void count_alloc(ZoneRecord *r, size_t bytes)
{
    r->allocs++;
    r->live_bytes += bytes;
    if (r->live_bytes > r->peak_bytes) r->peak_bytes = r->live_bytes;
}

static BlockHeader *from_top(ZoneRecord *r, size_t need)
{
    if ((size_t)(r->limit - r->top) < need) { fputs("program_heap: zone exhausted\n", stderr); abort(); }
    BlockHeader *b = (BlockHeader *)r->top;
    r->top += need;
    b->size = need;
    return b;
}

static BlockHeader *take_large(ZoneRecord *r, size_t need)
{
    for (BlockHeader **link = &r->large_free; *link; link = next_link(*link)) {
        BlockHeader *b = *link;
        if (b->size < need) continue;
        BlockHeader *next = *next_link(b);
        if (b->size - need >= MIN_SPLIT_BLOCK) {        /* the low part is handed out, the rest stays in the list in b's place */
            BlockHeader *rest = (BlockHeader *)((uint8_t *)b + need);
            rest->size = b->size - need;
            rest->zone = r->zone;
            rest->check = BLOCK_CHECK;
            *next_link(rest) = next;
            *link = rest;
            b->size = need;
        } else {
            *link = next;
        }
        return b;
    }
    return NULL;
}

#if PROGRAM_HEAP_DEBUG
#include <execinfo.h>
#include <unistd.h>
/* debugging (PROGRAM_HEAP_DEBUG=1): PROGRAM_HEAP_TRACE=<hex offset> prints the call stack of every sim-zone allocation that covers that
 * offset from the zone base */
static void trace_block(ZoneRecord *r, BlockHeader *b, const char *what)
{
    static long offset = -2, zone;
    if (offset == -2) {
        const char *e = getenv("PROGRAM_HEAP_TRACE"), *z = getenv("PROGRAM_HEAP_TRACE_ZONE");
        offset = e ? strtol(e, NULL, 16) : -1;
        zone = z ? atol(z) : PROGRAM_ZONE_SIM;
    }
    if (offset < 0 || r->zone != (uint32_t)zone) return;
    long lo = (long)((uint8_t *)b - r->base), hi = lo + (long)b->size;
    if (offset < lo || offset >= hi) return;
    fprintf(stderr, "program_heap: %s of block [0x%lx, 0x%lx), which covers 0x%lx, at:\n", what, lo, hi, offset);
    void *frames[24];
    int n = backtrace(frames, 24);
    backtrace_symbols_fd(frames, n, 2);
}
#else
#define trace_block(r, b, what) ((void)0)
#endif

void *program_heap_alloc(ProgramZone zone, size_t size)
{
    ZoneRecord *r = zone_record(zone);
    size_t need = block_size_for(size);
    if (!need) return NULL;
    BlockHeader *b = NULL;
    if (need <= SMALL_MAX_BLOCK) {
        BlockHeader **list = &r->small_free[need / BLOCK_ALIGN];
        if (*list) { b = *list; *list = *next_link(b); }
    } else {
        b = take_large(r, need);
    }
    if (!b) b = from_top(r, need);
    b->zone = r->zone;
    b->check = BLOCK_CHECK;
    count_alloc(r, b->size);
    trace_block(r, b, "allocation");
    return payload_of(b);
}

/* a header that is not one: a write past the end of the block before it, or a pointer the zone never handed out. Reports the block whose
 * end overlaps the header (walking the zone's blocks from its base) and stops. */
static void bad_block(ZoneRecord *r, const void *p, const char *what)
{
    const uint8_t *target = (const uint8_t *)header_of(p);
    const uint8_t *at = r->base + ((sizeof *r + BLOCK_ALIGN - 1) & ~(size_t)(BLOCK_ALIGN - 1));
    const BlockHeader *prev = NULL;
    while (at < r->top && at < target) {
        const BlockHeader *b = (const BlockHeader *)at;
        if (b->size < 2 * BLOCK_ALIGN || b->size > (size_t)(r->top - at)) break;   /* the walk itself met a broken header */
        prev = b;
        at += b->size;
    }
    fprintf(stderr, "program_heap: %s of %p (zone %u offset 0x%lx): bad header (size %llu check %08x); the block before it starts at offset 0x%lx, size %llu\n",
            what, p, r->zone, (unsigned long)(target - r->base), (unsigned long long)((const BlockHeader *)target)->size,
            ((const BlockHeader *)target)->check, prev ? (unsigned long)((const uint8_t *)prev - r->base) : 0UL,
            prev ? (unsigned long long)prev->size : 0ULL);
    abort();
}

static void give_large(ZoneRecord *r, BlockHeader *b)
{
    BlockHeader **link = &r->large_free, *prev = NULL;
    while (*link && *link < b) { prev = *link; link = next_link(*link); }
    BlockHeader *next = *link;
    if (next && (uint8_t *)b + b->size == (uint8_t *)next) {        /* merge with the block after */
        b->size += next->size;
        next = *next_link(next);
    }
    *next_link(b) = next;
    *link = b;
    if (prev && (uint8_t *)prev + prev->size == (uint8_t *)b) {      /* merge with the block before */
        prev->size += b->size;
        *next_link(prev) = next;
        b = prev;
    }
    if ((uint8_t *)b + b->size == r->top) {                          /* the last block: the top comes down */
        BlockHeader **l = &r->large_free;
        while (*l != b) l = next_link(*l);
        *l = *next_link(b);
        size_t bytes = b->size;
        r->top = (uint8_t *)b;
        memset(b, 0, bytes);                                         /* above the top every byte is zero (program_heap.h) */
    }
}

#if defined(__APPLE__) && PROGRAM_HEAP_OVERRIDE
static void foreign_free(void *p)
{
    malloc_zone_t *z = malloc_zone_from_ptr(p);
    if (z) malloc_zone_free(z, p);
    else { fprintf(stderr, "program_heap: free of an unknown pointer %p\n", p); abort(); }
}
#endif

void program_heap_free(void *p)
{
    if (!p) return;
    ZoneRecord *r = zone_of(p);
    if (!r) {
#if defined(__APPLE__) && PROGRAM_HEAP_OVERRIDE
        foreign_free(p);
        return;
#else
        fprintf(stderr, "program_heap: free of a pointer outside the zones %p\n", p);
        abort();
#endif
    }
    BlockHeader *b = header_of(p);
    if (b->check != BLOCK_CHECK || b->zone != r->zone) bad_block(r, p, "free");
    trace_block(r, b, "free");
    b->check = 0;
    r->frees++;
    r->live_bytes -= b->size;
    if (b->size <= SMALL_MAX_BLOCK) {
        BlockHeader **list = &r->small_free[b->size / BLOCK_ALIGN];
        *next_link(b) = *list;
        *list = b;
    } else {
        give_large(r, b);
    }
}

void *program_heap_realloc(void *p, size_t size)
{
    if (!p) return program_heap_alloc(view_depth ? PROGRAM_ZONE_VIEW : PROGRAM_ZONE_SIM, size);
    ZoneRecord *r = zone_of(p);
    if (!r) {
#if defined(__APPLE__) && PROGRAM_HEAP_OVERRIDE
        malloc_zone_t *z = malloc_zone_from_ptr(p);
        if (z) return malloc_zone_realloc(z, p, size);
#endif
        fprintf(stderr, "program_heap: realloc of a pointer outside the zones %p\n", p);
        abort();
    }
    BlockHeader *b = header_of(p);
    if (b->check != BLOCK_CHECK || b->zone != r->zone) bad_block(r, p, "realloc");
    size_t need = block_size_for(size ? size : 1);
    if (!need) return NULL;
    if (b->size >= need) return p;
    if (b->size > SMALL_MAX_BLOCK && (uint8_t *)b + b->size == r->top && (size_t)(r->limit - (uint8_t *)b) >= need) {
        r->live_bytes += need - b->size;                 /* the last block grows in place */
        if (r->live_bytes > r->peak_bytes) r->peak_bytes = r->live_bytes;
        r->top = (uint8_t *)b + need;
        b->size = need;
        return p;
    }
    void *q = program_heap_alloc((ProgramZone)r->zone, size);
    memcpy(q, p, b->size - HEADER_BYTES);
    program_heap_free(p);
    return q;
}

void program_heap_view_enter(void) { view_depth++; }
void program_heap_view_leave(void) { if (view_depth > 0) view_depth--; }

void program_heap_zone_info(ProgramZone zone, ProgramZoneInfo *out)
{
    ZoneRecord *r = zone_record(zone);
    out->base = r->base;
    out->top = r->top;
    out->limit = r->limit;
    out->allocs = r->allocs;
    out->frees = r->frees;
    out->live_bytes = r->live_bytes;
    out->peak_bytes = r->peak_bytes;
}

#if PROGRAM_HEAP_OVERRIDE
void *malloc(size_t size) { return program_heap_alloc(view_depth ? PROGRAM_ZONE_VIEW : PROGRAM_ZONE_SIM, size); }
void free(void *p) { program_heap_free(p); }
void *realloc(void *p, size_t size) { return program_heap_realloc(p, size); }
void *calloc(size_t count, size_t size)
{
    if (size && count > (size_t)-1 / size) return NULL;
    void *p = malloc(count * size);
    if (p) memset(p, 0, count * size);
    return p;
}
#endif
