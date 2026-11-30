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
#include <emscripten/heap.h>
extern unsigned char __heap_base;               /* wasm-ld: the first byte above the data and the stack */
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
#define ALIGNED_CHECK 0x52414C47u                       /* "RALG": the marker before an aligned pointer (program_heap_aligned) */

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
#if defined(__EMSCRIPTEN__) && PROGRAM_HEAP_OVERRIDE
/* Emscripten's C library allocates for itself before main(): the environment (__environ.c: the variables' strings and their pointer
 * array) and mmap's mappings (emscripten_mmap.c). An instance's environment differs between online peers (their settings), so its size
 * must move no block of either zone: in the sim zone it would move the game's blocks, and in the view zone the view blocks whose
 * addresses the game's records keep (both seen as every state hash of a race differing; web/test/env_hash_browser.mjs). They take a
 * bump arena of their own at the view zone's end instead, never freed (the environment lives as long as the instance), outside both
 * zones' blocks and outside every snapshot. */
#define LIBC_ARENA_BYTES ((size_t)256 << 10)
static uint8_t *libc_arena;   /* the same address on every peer; its fill level (which differs) is kept in the arena's first word */
#endif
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
    /* the linear memory above the program's data and stack (__heap_base): with -sMALLOC=none nothing else allocates there. The view zone
     * comes first, the whole of it in memory at once; the sim zone last, its memory grown only as its top grows (zone_grow), so a page
     * holds what the game uses, not the zone's reservation. The sim zone starts at the same address in every instance of a build. */
    static uintptr_t next;
    if (!next) next = ((uintptr_t)&__heap_base + 15u) & ~(uintptr_t)15u;
    uintptr_t base = next, end = base + bytes;
    uintptr_t now = zone == PROGRAM_ZONE_SIM ? base + 65536 : end;   /* the sim zone: its record and the first blocks */
    if (now > emscripten_get_heap_size() && !emscripten_resize_heap(now)) return NULL;
    next = end;
    return (uint8_t *)base;
#endif
}

/* the sim zone's memory up to `end` (Emscripten: the linear memory grows with the zone's top, in steps of at least 4 MB) */
static int zone_grow(const ZoneRecord *r, const uint8_t *end)
{
#if defined(__EMSCRIPTEN__)
    if (r->zone != PROGRAM_ZONE_SIM || (uintptr_t)end <= emscripten_get_heap_size()) return 1;
    uintptr_t want = (uintptr_t)end + ((size_t)4 << 20);
    if (want > (uintptr_t)r->limit) want = (uintptr_t)r->limit;
    return emscripten_resize_heap(want);
#else
    (void)r; (void)end;
    return 1;
#endif
}

static void zones_init(void)
{
    static const size_t sizes[PROGRAM_ZONES] = { PROGRAM_SIM_ZONE_BYTES, PROGRAM_VIEW_ZONE_BYTES };
#if defined(__EMSCRIPTEN__)
    static const int order[PROGRAM_ZONES] = { PROGRAM_ZONE_VIEW, PROGRAM_ZONE_SIM };   /* the growing zone last (reserve) */
#else
    static const int order[PROGRAM_ZONES] = { PROGRAM_ZONE_SIM, PROGRAM_ZONE_VIEW };
#endif
    for (int k = 0; k < PROGRAM_ZONES; k++) {
        int z = order[k];
        uint8_t *base = reserve(sizes[z], z);
        if (!base) { fputs("program_heap: cannot reserve a zone\n", stderr); abort(); }
        ZoneRecord *r = (ZoneRecord *)base;
        memset(r, 0, sizeof *r);
        r->check = ZONE_CHECK;
        r->zone = (uint32_t)z;
        r->base = base;
        r->limit = base + sizes[z];
        r->top = base + ((sizeof *r + BLOCK_ALIGN - 1) & ~(size_t)(BLOCK_ALIGN - 1));
#if defined(__EMSCRIPTEN__) && PROGRAM_HEAP_OVERRIDE
        if (z == PROGRAM_ZONE_VIEW) {   /* the C library's arena: the view zone's last bytes (emscripten_builtin_malloc below) */
            r->limit -= LIBC_ARENA_BYTES;
            libc_arena = r->limit;
            *(uint8_t **)libc_arena = libc_arena + BLOCK_ALIGN;
        }
#endif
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

/* an exhausted zone: what it held when an allocation of `need` bytes found no room (stderr), so a crash report tells a leak (live bytes
 * near the zone's size) from fragmentation (free bytes below the top, in blocks too small for the request) */
static void report_exhausted(const ZoneRecord *r, size_t need)
{
    size_t below_top = (size_t)(r->top - r->base), free_large = 0, largest = 0, free_small = 0;
    unsigned nlarge = 0;
    for (const BlockHeader *b = r->large_free; b; b = *(BlockHeader *const *)((const uint8_t *)b + HEADER_BYTES)) {
        free_large += b->size; nlarge++;
        if (b->size > largest) largest = b->size;
    }
    for (unsigned c = 0; c < SMALL_CLASSES; c++)
        for (const BlockHeader *b = r->small_free[c]; b; b = *(BlockHeader *const *)((const uint8_t *)b + HEADER_BYTES)) free_small += b->size;
    fprintf(stderr, "program_heap: zone %u exhausted: request %zu bytes; zone %zu, top at %zu, live %llu (peak %llu); free below the top: "
            "%zu in %u large blocks (largest %zu), %zu in small blocks\n", r->zone, need, (size_t)(r->limit - r->base), below_top,
            (unsigned long long)r->live_bytes, (unsigned long long)r->peak_bytes, free_large, nlarge, largest, free_small);
}

static BlockHeader *from_top(ZoneRecord *r, size_t need)
{
    if ((size_t)(r->limit - r->top) < need || !zone_grow(r, r->top + need)) {
        report_exhausted(r, need);
        abort();
    }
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

/* an aligned pointer (program_heap_aligned) to the payload of the block it lies in; any other pointer is itself */
static void *unaligned_of(void *p)
{
    BlockHeader *m = header_of(p);
    return zone_of(p) && m->check == ALIGNED_CHECK ? (uint8_t *)p - m->size : p;
}

/* a block whose payload holds `size` bytes at a multiple of `align` (a power of two): an alignment above the blocks' 16 bytes is cut
 * from a larger block, with a marker header (ALIGNED_CHECK, the offset back to the payload) right before the aligned pointer */
void *program_heap_aligned(ProgramZone zone, size_t align, size_t size)
{
    if (align <= BLOCK_ALIGN) return program_heap_alloc(zone, size);
    if (size > (size_t)-1 - align - HEADER_BYTES) return NULL;
    uint8_t *raw = program_heap_alloc(zone, size + align + HEADER_BYTES);
    if (!raw) return NULL;
    uint8_t *q = (uint8_t *)(((uintptr_t)raw + HEADER_BYTES + align - 1) & ~(uintptr_t)(align - 1));
    BlockHeader *m = header_of(q);
    m->size = (uint64_t)(q - raw);
    m->zone = header_of(raw)->zone;
    m->check = ALIGNED_CHECK;
    return q;
}

void program_heap_free(void *p)
{
    if (!p) return;
    p = unaligned_of(p);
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
    if (unaligned_of(p) != p) {                         /* an aligned block moves to a plain one */
        void *q = program_heap_alloc((ProgramZone)header_of(unaligned_of(p))->zone, size);
        if (q) memcpy(q, p, size);                      /* a realloc of an aligned block only grows it (the old size is not kept) */
        program_heap_free(p);
        return q;
    }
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
int program_heap_view_suspend(void) { int depth = view_depth; view_depth = 0; return depth; }
void program_heap_view_resume(int depth) { view_depth = depth; }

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
#if defined(__EMSCRIPTEN__)
/* Emscripten linked with -sMALLOC=none (web/build.sh): the rest of the allocator interface its C library and JavaScript runtime use */
static ProgramZone current_zone(void) { return view_depth ? PROGRAM_ZONE_VIEW : PROGRAM_ZONE_SIM; }
void *memalign(size_t align, size_t size) { return program_heap_aligned(current_zone(), align, size); }
void *aligned_alloc(size_t align, size_t size) { return memalign(align, size); }
int posix_memalign(void **out, size_t align, size_t size)
{
    void *p = memalign(align, size);
    if (!p) return 12;   /* ENOMEM */
    *out = p;
    return 0;
}
/* the C library's own allocations: its arena (LIBC_ARENA_BYTES above), then the view zone once that is full */
static void *libc_arena_alloc(size_t align, size_t size)
{
    if (!zones[0]) zones_init();
    if (align < BLOCK_ALIGN) align = BLOCK_ALIGN;
    uint8_t **top = (uint8_t **)libc_arena;
    uintptr_t at = ((uintptr_t)*top + align - 1) & ~(uintptr_t)(align - 1);
    if (at >= (uintptr_t)*top && size <= (size_t)(libc_arena + LIBC_ARENA_BYTES - (uint8_t *)at)) {
        *top = (uint8_t *)at + size;
        return (void *)at;
    }
    return program_heap_aligned(PROGRAM_ZONE_VIEW, align, size);
}
static int in_libc_arena(const void *p) { return libc_arena && (const uint8_t *)p >= libc_arena && (const uint8_t *)p < libc_arena + LIBC_ARENA_BYTES; }
void *emscripten_builtin_malloc(size_t size) { return libc_arena_alloc(BLOCK_ALIGN, size); }
void *emscripten_builtin_memalign(size_t align, size_t size) { return libc_arena_alloc(align, size); }
void *emscripten_builtin_calloc(size_t count, size_t size)
{
    if (size && count > (size_t)-1 / size) return NULL;
    void *p = libc_arena_alloc(BLOCK_ALIGN, count * size);
    if (p) memset(p, 0, count * size);   /* the arena is never reused, but the view zone fallback may be */
    return p;
}
void emscripten_builtin_free(void *p) { if (!in_libc_arena(p)) free(p); }
void *__libc_malloc(size_t size) { return malloc(size); }
void *__libc_calloc(size_t count, size_t size) { return calloc(count, size); }
void __libc_free(void *p) { free(p); }
size_t malloc_usable_size(void *p)
{
    if (!p) return 0;
    BlockHeader *b = header_of(unaligned_of(p));
    return (size_t)b->size - HEADER_BYTES - (size_t)((uint8_t *)p - (uint8_t *)unaligned_of(p));
}
#endif
#endif
