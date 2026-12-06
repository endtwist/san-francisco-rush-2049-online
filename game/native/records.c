/*
 * records.c -- the typed state's own tables and codec (layout.h): what the game needs of the layout table while it plays, with no image and no address map.
 *
 *   root tables       the roots of native_layout.c by original address and by host address: n64_root_origin / root_place
 *   foreign runs      host objects of the loaders and the thunks and the original's addresses of their bytes: foreign_add / n64_foreign_origin / foreign_host
 *   tokens            a pointer member whose word names no place of the state keeps the word (token_of / token_word)
 *   callbacks         the native function of a ROM code address and back (layout_callbacks.c is the table)
 *   record codec      records over heap arena bytes in the original's byte order: records_decode / records_encode. A pointer word resolves from
 *                     typed origins only: a record over a heap payload (heap.c's record list), an arena byte (heap_payload_origin), a place of the
 *                     layout table (n64_root_origin / root_place), a foreign run, the GPU boundary's named origins (gfx_origin_of / gfx_object_at)
 *   roots poison      heap_free's poison word into the statics of the model that lie over a freed payload (an overlay's)
 *
 * The test and export programs link the serializer (tools/native/harness/n64_ser.c), which sets n64_ser_hooks: the registrations, the record codec and
 * the roots poison then go to it. In the game n64_ser_hooks is NULL.
 */
#include "native/layout.h"
#include "native/view_pass.h"
#include "native/heap.h"
#include "native/overrun.h"
#include "native/gbi.h"
#include "boot/boot_vi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PHYS(a) ((a) & 0x1FFFFFFFu)
#define KSEG0 0x80000000u   /* origin: the cached segment the original addresses its memory through (GC_KSEG0 is the test image's, core/test/rdram_mirror.h) */

const N64SerHooks *n64_ser_hooks;

static u32 rd32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void wr32(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
static int ptr_kind(u8 kind) { return kind == KIND_PTR || kind == KIND_FN; }
static size_t member_host_size(const LayoutMember *m) { return ptr_kind(m->kind) ? sizeof(void *) : (m->kind == KIND_BYTES ? 1 : m->width); }

/* ------------------------------------------------------------------------------------------------- function pointers (layout_callbacks.c) */
/* the harness answers a callback from the recording: the function pointer a member gets for the ROM address (given the native one), and the address of such a pointer */
static AnyFn (*callback_override)(u32 rom_addr, AnyFn real);
static u32 (*callback_addr_override)(AnyFn fn);
void callbacks_override_set(AnyFn (*of)(u32 rom_addr, AnyFn real), u32 (*addr_of)(AnyFn fn))
{
    callback_override = of;
    callback_addr_override = addr_of;
}

AnyFn callback_of(u32 rom_addr)
{
    AnyFn real = NULL;

    for (unsigned i = 0; i < layout_ncallbacks; i++)
        if (layout_callbacks[i].addr == rom_addr) { real = layout_callbacks[i].fn; break; }
    if (real && callback_override) {
        AnyFn o = callback_override(rom_addr, real);
        if (o) return o;
    }
    return real;
}

u32 n64_callback_addr(AnyFn fn)
{
    if (!fn) return 0;
    if (callback_addr_override) {
        u32 a = callback_addr_override(fn);
        if (a) return a;
    }
    for (unsigned i = 0; i < layout_ncallbacks; i++)
        if (layout_callbacks[i].fn == fn) return layout_callbacks[i].addr;
    return 0;
}

/* ------------------------------------------------------------------------------------------------- root tables */
static int roots_ready;
u32 *roots_count_in_ram;       /* per root: the elements that lie inside the console memory */
u32 *roots_by_host;            /* root indices sorted by host address */
u32 *roots_end_prefix;         /* roots are sorted by original address: prefix maximum of the end address */

u32 roots_end(unsigned i)
{
    const LayoutRoot *r = &layout_roots[i];
    u32 w = r->sid >= 0 ? layout_structs[r->sid].n64_size : r->width;
    return r->n64_base + (roots_count_in_ram[i] ? (roots_count_in_ram[i] - 1) * r->n64_stride + w : 0);
}

/* every element of a root that lies in the original's [lo, hi) to its zero state (all its bytes zero: scalars 0, pointers NULL): the entry's clear of the
 * .bss on a cold start or an NMI reset (boot/boot_spine.c bsp_entry) */
void (*bss_clear_hook)(u32 lo, u32 hi);   /* NULL in the game: a harness clears the image bytes no root holds there too */
void roots_clear_range(u32 lo, u32 hi)
{
    roots_init();
    if (bss_clear_hook) bss_clear_hook(lo, hi);
    for (unsigned i = 0; i < layout_nroots; i++) {
        const LayoutRoot *r = &layout_roots[i];
        u32 w = r->sid >= 0 ? layout_structs[r->sid].n64_size : r->width;
        for (u32 e = 0; e < r->count; e++) {
            u32 a = r->n64_base + e * r->n64_stride;
            if (a >= lo && a + w <= hi) memset((u8 *)r->ptr + (size_t)e * r->native_stride, 0, r->native_stride);
        }
        /* the host-only seats past the original's count are cleared with element 0 (they have no place of their own in the original) */
        if (r->seats > r->count && r->n64_base >= lo && r->n64_base + w <= hi)
            memset((u8 *)r->ptr + (size_t)r->count * r->native_stride, 0, (size_t)(r->seats - r->count) * r->native_stride);
    }
}

static int cmp_host(const void *a, const void *b)
{
    const char *pa = (const char *)layout_roots[*(const u32 *)a].ptr, *pb = (const char *)layout_roots[*(const u32 *)b].ptr;
    return pa < pb ? -1 : pa > pb;
}

void roots_init(void)
{
    u32 mx = 0;

    if (roots_ready) return;
    roots_ready = 1;
    roots_count_in_ram = calloc(layout_nroots, sizeof(u32));
    roots_by_host = malloc(layout_nroots * sizeof(u32));
    roots_end_prefix = malloc(layout_nroots * sizeof(u32));
    if (!roots_count_in_ram || !roots_by_host || !roots_end_prefix) pp_fault("roots_init: out of host memory", layout_nroots);
    for (unsigned i = 0; i < layout_nroots; i++) {
        const LayoutRoot *r = &layout_roots[i];
        u32 w = r->sid >= 0 ? layout_structs[r->sid].n64_size : r->width;
        u32 n = r->count;
        u32 base = PHYS(r->n64_base);
        while (n && base + (n - 1) * r->n64_stride + w > RDRAM_BYTES) n--;
        roots_count_in_ram[i] = n;
        roots_by_host[i] = i;
    }
    qsort(roots_by_host, layout_nroots, sizeof(u32), cmp_host);
    for (unsigned i = 0; i < layout_nroots; i++) {
        u32 e = roots_end(i);
        if (e > mx) mx = e;
        roots_end_prefix[i] = mx;
    }
}

const void *struct_place(const LayoutStruct *s, u32 rem, char *eh)
{
    const LayoutMember *m = &layout_members[s->first];

    if (rem == 0) return eh;
    for (u32 i = 0; i < s->nmem; i++, m++) {
        if (m->kind == KIND_BYTES) {   /* any byte of a byte member (a u8 * into a buffer or a string) */
            if (rem >= m->n64_off && rem - m->n64_off < m->count) return eh + m->native_off + (rem - m->n64_off);
            continue;
        }
        if (rem < m->n64_off) continue;
        u32 d = rem - m->n64_off;
        if (d % m->es) continue;
        u32 k = d / m->es;
        if (k >= m->count) continue;
        {   /* a member whose native home is the record's first byte (its original offset is not 0): the pointer to the record is the one that maps back */
            const void *p = eh + m->native_off + (size_t)k * member_host_size(m);
            return p == (const void *)eh ? NULL : p;
        }
    }
    return NULL;
}

u32 n64_struct_origin_off(const LayoutStruct *s, size_t rem)
{
    const LayoutMember *m = &layout_members[s->first];

    if (rem == 0) return 0;
    for (u32 j = 0; j < s->nmem; j++, m++) {
        size_t esz = member_host_size(m);
        size_t sz = m->kind == KIND_BYTES ? m->count : esz * m->count;
        if (rem >= m->native_off && rem < m->native_off + sz) {
            size_t d = rem - m->native_off;
            if (m->kind == KIND_BYTES) return m->n64_off + (u32)d;
            if (d % esz) return ~0u;
            return m->n64_off + (u32)(d / esz) * m->es;
        }
    }
    return ~0u;
}

const void *root_elem_place(unsigned ri, u32 phys)
{
    const LayoutRoot *r = &layout_roots[ri];
    u32 base = PHYS(r->n64_base);
    if (phys < base) return NULL;
    u32 off = phys - base;
    u32 idx = off / r->n64_stride;
    u32 rem = off - idx * r->n64_stride;
    if (idx >= roots_count_in_ram[ri]) return NULL;
    char *eh = (char *)r->ptr + (size_t)idx * r->native_stride;
    if (r->sid < 0) return rem == 0 ? eh : NULL;
    return struct_place(&layout_structs[r->sid], rem, eh);
}

int n64_root_origin(const void *p, u32 *word)
{
    unsigned lo = 0, hi = layout_nroots;

    roots_init();
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if ((const char *)layout_roots[roots_by_host[mid]].ptr <= (const char *)p) lo = mid + 1; else hi = mid;
    }
    if (lo == 0) return 0;
    const LayoutRoot *r = &layout_roots[roots_by_host[lo - 1]];
    size_t off = (size_t)((const char *)p - (const char *)r->ptr);
    size_t idx = off / r->native_stride, rem = off % r->native_stride;
    if (idx >= r->count) return 0;
    if (r->sid < 0) {
        if (rem != 0 && !(r->n64_stride == 1 && r->native_stride == 1)) return 0;
        *word = r->n64_base + (u32)idx * r->n64_stride;
        return 1;
    }
    u32 o = n64_struct_origin_off(&layout_structs[r->sid], rem);
    if (o == ~0u) return 0;
    *word = r->n64_base + (u32)idx * r->n64_stride + o;
    return 1;
}

void *root_place(u32 word)
{
    unsigned lo = 0, hi = layout_nroots;

    roots_init();
    if (word < KSEG0 || word >= KSEG0 + RDRAM_BYTES) return NULL;
    u32 phys = PHYS(word);
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (PHYS(layout_roots[mid].n64_base) <= phys) lo = mid + 1; else hi = mid;
    }
    for (unsigned i = lo; i-- > 0;) {
        if (PHYS(roots_end_prefix[i]) <= phys) break;
        if (phys < PHYS(roots_end(i))) {
            const void *q = root_elem_place(i, phys);
            if (q) return (void *)q;
        }
    }
    return NULL;
}

/* the element of a root array of record type `sid` that starts at phys, else NULL */
static void *root_record_at(s32 sid, u32 phys)
{
    unsigned lo = 0, hi = layout_nroots;

    roots_init();
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (PHYS(layout_roots[mid].n64_base) <= phys) lo = mid + 1; else hi = mid;
    }
    for (unsigned i = lo; i-- > 0;) {
        const LayoutRoot *r = &layout_roots[i];
        u32 base = PHYS(r->n64_base);
        if (r->sid == sid && phys >= base && r->n64_stride && (phys - base) % r->n64_stride == 0 && (phys - base) / r->n64_stride < roots_count_in_ram[i])
            return (char *)r->ptr + (size_t)((phys - base) / r->n64_stride) * r->native_stride;
        if (base + 0x100000u < phys) break;       /* no array of the model is longer */
    }
    return NULL;
}

/* ------------------------------------------------------------------------------------------------- foreign runs */
ForeignRun *foreign_runs;
u32 foreign_nruns;
static u32 runs_cap;
u32 *foreign_data_idx;         /* the runs that hold bytes (every run but the pointer-only "map" ones), ascending */
u32 foreign_ndata;
static u32 data_cap;

static void data_rebuild(void)
{
    if (data_cap < runs_cap) {
        data_cap = runs_cap;
        foreign_data_idx = realloc(foreign_data_idx, data_cap * sizeof *foreign_data_idx);
    }
    foreign_ndata = 0;
    for (u32 i = 0; i < foreign_nruns; i++)
        if (!foreign_runs[i].map) foreign_data_idx[foreign_ndata++] = i;
}

void foreign_add(u32 n64, u32 size, void *host, u32 host_size, u32 elem_n64, u32 elem_host, const char *what)
{
    ForeignRun f = { n64, size, host, host_size, elem_n64, elem_host, what, 0, 0, -1 };

    if (foreign_nruns == runs_cap) {
        runs_cap = runs_cap ? runs_cap * 2 : 64;
        foreign_runs = realloc(foreign_runs, runs_cap * sizeof(ForeignRun));
        if (!foreign_runs) pp_fault("foreign_add: out of host memory", runs_cap);
    }
    f.map = what != NULL && !strcmp(what, "map");
    f.local = what != NULL && !strcmp(what, "local");
    foreign_runs[foreign_nruns++] = f;
    data_rebuild();
}

void foreign_add_records(u32 n64, u32 count, void *host, s32 sid, u32 stride, const char *what)
{
    foreign_add(n64, count * stride, host, count * layout_structs[sid].native_size, stride, layout_structs[sid].native_size, what);
    foreign_runs[foreign_nruns - 1].sid = sid;
}

void foreign_remove(const void *host)
{
    for (u32 i = 0; i < foreign_nruns; i++)
        if (foreign_runs[i].host == host) {
            foreign_runs[i] = foreign_runs[--foreign_nruns];
            data_rebuild();
            return;
        }
}

const ForeignRun *foreign_find_data(u32 phys)
{
    const ForeignRun *best = NULL;
    for (u32 k = 0; k < foreign_ndata; k++) {
        const ForeignRun *f = &foreign_runs[foreign_data_idx[k]];
        u32 lo = PHYS(f->n64);
        if (phys >= lo && (phys - lo < f->size || (!f->size && phys == lo)) && (!best || f->size < best->size)) best = f;
    }
    return best;
}

int foreign_data_overlaps(u32 phys, u32 len)
{
    for (u32 k = 0; k < foreign_ndata; k++) {
        const ForeignRun *f = &foreign_runs[foreign_data_idx[k]];
        u32 lo = PHYS(f->n64);
        if (phys < lo + (f->size ? f->size : 1) && lo < phys + len) return 1;
    }
    return 0;
}

const ForeignRun *foreign_find(u32 phys)
{
    const ForeignRun *best = NULL;
    for (u32 i = 0; i < foreign_nruns; i++) {
        const ForeignRun *f = &foreign_runs[i];
        u32 lo = PHYS(f->n64);
        if (phys >= lo && (phys - lo < f->size || (!f->size && phys == lo)) && (!best || f->size < best->size)) best = f;
    }
    return best;
}

int n64_foreign_origin(const void *p, u32 *word)
{
    const ForeignRun *best = NULL;
    for (u32 i = 0; i < foreign_nruns; i++) {
        const ForeignRun *f = &foreign_runs[i];
        const u8 *lo = f->host;
        if ((const u8 *)p >= lo && ((size_t)((const u8 *)p - lo) < f->host_size || (!f->host_size && (const u8 *)p == lo))) {
            size_t d = (size_t)((const u8 *)p - lo);
            if (f->elem_n64 && d % f->elem_host != 0) continue;
            if (!best || f->host_size < best->host_size) best = f;
        }
    }
    if (!best) return 0;
    size_t d = (size_t)((const u8 *)p - (const u8 *)best->host);
    *word = best->elem_n64 ? best->n64 + (u32)(d / best->elem_host) * best->elem_n64 : best->n64 + (u32)d;
    return 1;
}

void *foreign_host(u32 n64)
{
    const ForeignRun *f = foreign_nruns ? foreign_find(PHYS(n64)) : NULL;
    if (!f) return NULL;
    u32 d = PHYS(n64) - PHYS(f->n64);
    if (!f->elem_n64) return (u8 *)f->host + d;
    return d % f->elem_n64 == 0 ? (u8 *)f->host + (size_t)(d / f->elem_n64) * f->elem_host : NULL;
}

/* ------------------------------------------------------------------------------------------------- tokens */
#define MAX_TOKENS (1u << 20)
#define TOKEN_HASH_SIZE (1u << 21)
static u32 tokens[MAX_TOKENS];
static u32 ntokens;
static u32 *token_hash;            /* open addressing, entry = index + 1 */

const void *token_of(u32 word)
{
    u32 h = (word * 2654435761u) >> 11;

    if (!token_hash) token_hash = calloc(TOKEN_HASH_SIZE, sizeof(u32));
    if (!token_hash) pp_fault("token_of: out of host memory", word);
    for (;;) {
        h &= TOKEN_HASH_SIZE - 1;
        u32 e = token_hash[h];
        if (!e) break;
        if (tokens[e - 1] == word) return &tokens[e - 1];
        h++;
    }
    if (ntokens == MAX_TOKENS) pp_fault("token_of: token table full", word);
    tokens[ntokens] = word;
    token_hash[h] = ++ntokens;
    return &tokens[ntokens - 1];
}

int is_token(const void *p) { return (const u32 *)p >= tokens && (const u32 *)p < tokens + MAX_TOKENS; }
u32 token_word(const void *p) { return *(const u32 *)p; }

void tokens_reset(void)
{
    if (ntokens) {
        memset(token_hash, 0, TOKEN_HASH_SIZE * sizeof(u32));
        ntokens = 0;
    }
}

/* ------------------------------------------------------------------------------------------------- the VI mode buffers */
ViModeState vi_mode_state;                 /* the two VI mode buffers (boot/boot_vi.h) */

/* ------------------------------------------------------------------------------------------------- typed origins of a place */
/* the record over a heap payload whose host records hold p: the entry and the original's offset of the member p names (~0u: padding) */
static const HeapRecordEntry *heap_record_holding(const void *p, u32 *off)
{
    const HeapRecordEntry *r = heap_record_containing(p);   /* the first record holding p (heap.c's index) */
    u32 size;
    size_t d;
    u32 k;
    u32 o;

    if (r == NULL)
        return NULL;
    size = layout_structs[r->sid].native_size;
    d = (size_t)((const u8 *)p - (const u8 *)r->host);
    k = (u32)(d / size);
    o = n64_struct_origin_off(&layout_structs[r->sid], d - (size_t)k * size);
    *off = o == ~0u ? ~0u : k * r->stride + o;
    return r;
}

static int heap_arena_holds(const void *p)
{
    const Heap *h;
    for (unsigned i = 0; (h = heap_nth(i)) != NULL; i++)
        if ((const u8 *)p >= h->arena && (const u8 *)p < h->arena + heap_end_pos(h)) return 1;
    return 0;
}

static int overrun_view_origin(const void *p, u32 *word);

/* the original's address of a place: a heap place, a place of the layout table, a foreign run, an output block of the frame (gfx_origin_of), a
 * member of an overrun view (overrun.h) */
/* ------------------------------------------------------------------------------------------------- seats (the online version's 16 seats)
 * The elements of a grown root past the original's count (LayoutRoot.seats) and the host-only seat runs (seat_run_add: per-car rows the model keeps
 * as six separate roots, car_slots_<k>) have no N64 home. A pointer to one is a word of the seat word space [SEAT_WORDS, SEAT_WORDS_END), above
 * the console memory, so a record that holds it (a heap record's bytes, an overrun view) keeps a word that names it again. */
typedef struct SeatRun { const u8 *host; u32 count, native_stride, n64_stride, word; s32 sid; const char *what; } SeatRun;
static SeatRun seat_runs[96];
static u32 seat_nruns, seat_word_next = SEAT_WORDS;
static int seat_roots_ready;

static void seat_run_push(const void *host, u32 count, s32 sid, u32 native_stride, u32 n64_stride, const char *what)
{
    SeatRun *r;

    if (seat_nruns == sizeof seat_runs / sizeof seat_runs[0]) pp_fault("seat_run_add: too many seat runs", seat_nruns);
    r = &seat_runs[seat_nruns++];
    r->host = (const u8 *)host;
    r->count = count;
    r->sid = sid;
    r->native_stride = native_stride;
    r->n64_stride = n64_stride;
    r->what = what;
    r->word = seat_word_next;
    seat_word_next += (count * n64_stride + 15u) & ~15u;
    if (seat_word_next > SEAT_WORDS_END) pp_fault("seat_run_add: the seat word space is full", seat_word_next);
}

static void seat_roots_init(void)
{
    if (seat_roots_ready) return;
    seat_roots_ready = 1;
    for (unsigned i = 0; i < layout_nroots; i++) {
        const LayoutRoot *r = &layout_roots[i];
        if (r->seats > r->count)
            seat_run_push((const u8 *)r->ptr + (size_t)r->count * r->native_stride, r->seats - r->count, r->sid, r->native_stride, r->n64_stride, r->name);
    }
}

void seat_run_add(const void *host, u32 count, s32 sid, u32 native_stride, u32 n64_stride, const char *what)
{
    seat_roots_init();
    seat_run_push(host, count, sid, native_stride, n64_stride, what);
}

int seat_origin(const void *p, u32 *word)
{
    seat_roots_init();
    for (u32 i = 0; i < seat_nruns; i++) {
        const SeatRun *r = &seat_runs[i];
        size_t off, idx, rem;
        u32 o;

        if ((const u8 *)p < r->host || (const u8 *)p >= r->host + (size_t)r->count * r->native_stride) continue;
        off = (size_t)((const u8 *)p - r->host);
        idx = off / r->native_stride;
        rem = off % r->native_stride;
        o = r->sid >= 0 ? n64_struct_origin_off(&layout_structs[r->sid], rem) : (rem == 0 ? 0 : ~0u);
        if (o == ~0u) return 0;
        *word = r->word + (u32)idx * r->n64_stride + o;
        return 1;
    }
    return 0;
}

void *seat_place(u32 word)
{
    seat_roots_init();
    for (u32 i = 0; i < seat_nruns; i++) {
        const SeatRun *r = &seat_runs[i];
        u32 off, idx, rem;
        char *eh;

        if (word < r->word || word - r->word >= r->count * r->n64_stride) continue;
        off = word - r->word;
        idx = off / r->n64_stride;
        rem = off - idx * r->n64_stride;
        eh = (char *)r->host + (size_t)idx * r->native_stride;
        if (r->sid < 0) return rem == 0 ? eh : NULL;
        return (void *)struct_place(&layout_structs[r->sid], rem, eh);
    }
    return NULL;
}

static int place_origin(const void *p, u32 *word)
{
    u32 off;
    const HeapRecordEntry *r;

    if (overrun_view_origin(p, word)) return 1;
    if (seat_origin(p, word)) return 1;      /* a host-only seat (the online version's 16 seats): before the scans of the heap records, which never
                                              * hold one (a 16-seat image read every seat pointer through them) */

    if (heap_arena_holds(p)) {
        *word = heap_payload_origin(p);
        return 1;
    }
    {   /* a heap's header record (heap.default_heap, Heap.next: the original's address of the header is the heap's origin) or a block's header */
        const Heap *h;
        for (unsigned i = 0; (h = heap_nth(i)) != NULL; i++)
            if (p == (const void *)h) { *word = h->origin; return 1; }
    }
    if ((r = heap_record_holding(p, &off)) != NULL) {
        if (off == ~0u) return 0;
        *word = r->heap->origin + r->pos + off;
        return 1;
    }
    if (gfx_origin_of(p, word)) return 1;
    return n64_heap_stale_origin(p, word);   /* a caller's records whose bytes went: the address they had */
}

/* the heap that holds the original's address word, and the position there */
static Heap *heap_of_word(u32 word, u32 *pos)
{
    Heap *h;
    for (unsigned i = 0; (h = heap_nth(i)) != NULL; i++)
        if (word >= h->origin && word - h->origin < heap_end_pos(h)) {
            *pos = word - h->origin;
            return h;
        }
    return NULL;
}

/* the record over a payload of type sid (or any type: sid -1) whose element starts at pos of h */
static void *heap_record_at(const Heap *h, u32 pos, s32 sid)
{
    const HeapRecordEntry *r;
    for (unsigned i = 0; (r = heap_record_nth(i)) != NULL; i++) {
        u32 count = r->count ? r->count : 1, stride = r->stride ? r->stride : layout_structs[r->sid].n64_size;
        if (r->heap != h || pos < r->pos || (sid >= 0 && r->sid != sid)) continue;
        if (count == 1 ? pos == r->pos : ((pos - r->pos) % stride == 0 && (pos - r->pos) / stride < count))
            return (u8 *)r->host + (size_t)((pos - r->pos) / (count == 1 ? 1 : stride)) * layout_structs[r->sid].native_size;
    }
    return NULL;
}

/* the member of a record over a payload that starts at pos of h */
static void *heap_member_at(const Heap *h, u32 pos)
{
    const HeapRecordEntry *r;
    for (unsigned i = 0; (r = heap_record_nth(i)) != NULL; i++) {
        u32 count = r->count ? r->count : 1, stride = r->stride ? r->stride : layout_structs[r->sid].n64_size;
        u32 span = count > 1 ? count * stride : (r->bytes ? r->bytes : layout_structs[r->sid].n64_size);
        if (r->heap != h || pos < r->pos || pos - r->pos >= span) continue;
        {
            u32 k = count > 1 ? (pos - r->pos) / stride : 0;
            const void *q = struct_place(&layout_structs[r->sid], pos - r->pos - k * stride, (char *)r->host + (size_t)k * layout_structs[r->sid].native_size);
            if (q) return (void *)q;
        }
    }
    return NULL;
}

/* the slot of a handle table's slot array that a record of one pointer (what a typed pointer to a handle names) at pos of h is */
static void *handle_slot_at(const Heap *h, u32 pos, s32 sid)
{
    const LayoutStruct *st = &layout_structs[sid];
    const HeapRecordEntry *r;

    if (sid == SID_HandleSlotArray || st->n64_size != 4 || st->nmem != 1) return NULL;
    if (layout_members[st->first].kind != KIND_PTR || layout_members[st->first].n64_off != 0 || layout_members[st->first].fn) return NULL;
    for (unsigned i = 0; (r = heap_record_nth(i)) != NULL; i++) {
        if (r->heap != h || r->sid != SID_HandleSlotArray || pos < r->pos || ((pos - r->pos) & 3u)) continue;
        if (pos - r->pos >= (r->bytes ? r->bytes : layout_structs[r->sid].n64_size)) continue;
        return (void **)r->host + (pos - r->pos) / 4u;
    }
    return NULL;
}

/* The level object pool holds one record type in the original; the venue code names its records as Target and the path-animation code as AnimObj
 * (one layout): a Target or AnimObj at a pool element is that element. */
static s32 pool_record_sid(s32 sid)
{
    return sid == SID_Target || sid == SID_AnimObj ? SID_LevelObject : sid;
}

/* ------------------------------------------------------------------------------------------------- the record codec */
/* Members whose word is no plain pointer: TexItem.output (a TexFrame: an image pointer or a display-list word) and Blit.user_word (the box of the first blit of a
 * UiBox, or a timer). */
static const LayoutMember *member_named(s32 sid, const char *name)
{
    for (u32 j = 0; j < layout_structs[sid].nmem; j++)
        if (!strcmp(layout_members[layout_structs[sid].first + j].name, name)) return &layout_members[layout_structs[sid].first + j];
    return NULL;
}
static const LayoutMember *m_tex_output, *m_blit_user_word;
static void codec_init(void)
{
    static int ready;
    if (ready) return;
    ready = 1;
    m_tex_output = member_named(SID_TexItem, "output");
    m_blit_user_word = member_named(SID_Blit, "user_word");
}

/* the record type of the record that starts at host p (a record over a payload, an element of a root array of records), else -1 */
static s32 record_sid_at(const void *p)
{
    u32 off;
    const HeapRecordEntry *r = heap_record_holding(p, &off);
    if (r != NULL) {
        size_t d = (size_t)((const u8 *)p - (const u8 *)r->host), ns = layout_structs[r->sid].native_size;
        return d % ns == 0 ? r->sid : -1;
    }
    {
        unsigned lo = 0, hi = layout_nroots;
        roots_init();
        while (lo < hi) {
            unsigned mid = (lo + hi) / 2;
            if ((const char *)layout_roots[roots_by_host[mid]].ptr <= (const char *)p) lo = mid + 1; else hi = mid;
        }
        if (lo) {
            const LayoutRoot *rt = &layout_roots[roots_by_host[lo - 1]];
            size_t o = (size_t)((const char *)p - (const char *)rt->ptr);
            if (rt->sid >= 0 && o / rt->native_stride < rt->count && o % rt->native_stride == 0) return rt->sid;
        }
    }
    return -1;
}

/* the page source reads the roots: a pointer to a host object with no original address (a scheduler client, a stack local of a thread entry in the
 * original) reads 0 there instead of faulting; the record codec of the heap keeps the fault */
static int unplaced_reads_zero;

u32 n64_word_of(const LayoutMember *m, const void *p)
{
    u32 word;

    if (m && (m->fn & MEMBER_INDEX) && ((uintptr_t)p < INDEX_WORDS || p == PTR_NONE))
        return (u32)(uintptr_t)p;                              /* the index of an index union */
    if (m && (m->fn & MEMBER_VALUE)) {                     /* a value / record union: a record's address, else the value word */
        u32 off, value;
        const HeapRecordEntry *r = p != NULL ? heap_record_holding(p, &off) : NULL;
        if (r != NULL && off != ~0u) return r->heap->origin + r->pos + off;
        memcpy(&value, &p, sizeof value);
        return value;
    }
    if (p == NULL) return 0;
    if (p == PTR_NONE) return 0xFFFFFFFFu;
    if (is_token(p)) return token_word(p);
    if (m && (m->fn & MEMBER_FN)) {
        AnyFn f;
        memcpy(&f, &p, sizeof f);
        if ((word = n64_callback_addr(f)) != 0) return word;
    }
    if (place_origin(p, &word)) return word;
    if (unplaced_reads_zero) return 0;
    pp_fault("n64_word_of: a pointer with no origin", m ? (u32)(m - layout_members) : 0);
    return 0;
}

/* the place an original's address names, untyped: a member of a record over a payload, a foreign run, a place of the layout table, an arena byte,
 * the GPU boundary's named origins; a word that names none is a token */
static void *place_of_word(u32 v)
{
    u32 pos;
    Heap *h;
    void *p;

    if (v == 0) return NULL;
    if (v == 0xFFFFFFFFu) return PTR_NONE;
    h = (v >= KSEG0 && v < KSEG0 + RDRAM_BYTES) ? heap_of_word(v, &pos) : NULL;
    if (h && (p = heap_member_at(h, pos)) != NULL) return p;
    if (foreign_nruns) {
        const ForeignRun *f = foreign_find(PHYS(v));
        if (f && f->map && !f->elem_n64) f = foreign_find_data(PHYS(v));   /* a byte chunk behind a pointer-only entry: the run that holds the bytes */
        if (f) {
            u32 d = PHYS(v) - PHYS(f->n64);
            if (!f->elem_n64) return (u8 *)f->host + d;
            if (d % f->elem_n64 == 0) return (u8 *)f->host + (size_t)(d / f->elem_n64) * f->elem_host;
        }
    }
    if ((p = root_place(v)) != NULL) return p;
    if (h) return heap_place(h, pos);
    if ((p = gfx_object_at(v)) != NULL) return p;
    if (v >= SEAT_WORDS && v < SEAT_WORDS_END && (p = seat_place(v)) != NULL) return p;
    return (void *)token_of(v);
}

void *n64_place_of(const LayoutMember *m, u32 v, s32 target)
{
    u32 pos;
    Heap *h;
    void *p;

    if (m && (m->fn & MEMBER_INDEX) && (v < INDEX_WORDS || v == 0xFFFFFFFFu))
        return (void *)(intptr_t)(s32)v;                       /* the index of an index union */
    if (m && (m->fn & MEMBER_VALUE)) {                     /* a value / record union: the record when the word names one of the target type */
        h = v >= KSEG0 && v < KSEG0 + RDRAM_BYTES ? heap_of_word(v, &pos) : NULL;
        p = h && m->target >= 0 ? heap_record_at(h, pos, m->target) : NULL;
        return p != NULL ? p : (void *)(uintptr_t)v;
    }
    if (m && (m->fn & MEMBER_FN) && v) {
        AnyFn f = callback_of(v);
        if (f) { memcpy(&p, &f, sizeof p); return p; }
    }
    if (target >= 0 && v >= KSEG0 && v < KSEG0 + RDRAM_BYTES && !(v & 3u)) {
        if ((h = heap_of_word(v, &pos)) != NULL) {
            if ((p = handle_slot_at(h, pos, target)) != NULL) return p;
            if ((p = heap_record_at(h, pos, target)) != NULL) return p;
            /* a heap place with no record of the target type: the view of that type there (heap_view, lane multiview) */
            return heap_view(target, heap_place(h, pos), 0);
        }
        if ((p = root_record_at(pool_record_sid(target), PHYS(v))) != NULL) return p;
    }
    return place_of_word(v);
}

static void scalar_in(u8 width, const u8 *s, u8 *d)
{
    switch (width) {
    case 1: *d = *s; break;
    case 2: { u16 v = (u16)(s[0] << 8 | s[1]); memcpy(d, &v, 2); break; }
    case 4: { u32 v = rd32(s); memcpy(d, &v, 4); break; }
    default: { u64 v = (u64)rd32(s) << 32 | rd32(s + 4); memcpy(d, &v, 8); break; }
    }
}

static void scalar_out(u8 width, const u8 *s, u8 *d)
{
    switch (width) {
    case 1: *d = *s; break;
    case 2: { u16 v; memcpy(&v, s, 2); d[0] = (u8)(v >> 8); d[1] = (u8)v; break; }
    case 4: { u32 v; memcpy(&v, s, 4); wr32(d, v); break; }
    default: { u64 v; memcpy(&v, s, 8); wr32(d, (u32)(v >> 32)); wr32(d + 4, (u32)v); break; }
    }
}

/* the elements of member m in the first `bytes` bytes of the record (0: all) */
static u32 elems_in(const LayoutMember *m, u32 bytes)
{
    if (bytes == 0 || m->kind == KIND_BYTES) return m->count;
    if (m->n64_off + m->width > bytes) return 0;
    u32 n = (bytes - m->n64_off - m->width) / m->es + 1;
    return n < m->count ? n : m->count;
}

/* Blit.user_word: the box when the union holds a UiBox record (or the token of a box word no record holds), else the timer */
static u32 blit_word_out(const u8 *host)
{
    void *p;
    s32 t;
    memcpy(&p, host, sizeof p);
    if (p != NULL && (is_token(p) || record_sid_at(p) == SID_UiBox)) return n64_word_of(NULL, p);
    memcpy(&t, host, sizeof t);
    return (u32)t;
}

static void blit_word_in(u32 v, u8 *host)
{
    void *p = NULL;
    s32 t = (s32)v;
    if (v >= KSEG0 && v < KSEG0 + RDRAM_BYTES && !(v & 3u)) {
        p = n64_place_of(NULL, v, SID_UiBox);
        if (p != NULL && (is_token(p) || record_sid_at(p) == SID_UiBox)) {
            memcpy(host, &p, sizeof p);
            return;
        }
    }
    memset(host, 0, sizeof p);
    memcpy(host, &t, sizeof t);
}

/* TexItem.output (tex_frame.h): the word is .word when it is set, else the image's address; a frame read from a word
 * gets both (the place a KSEG0 word names, and the word) */
static void tex_frame_in(u32 v, u8 *host)
{
    TexFrame f;
    memset(&f, 0, sizeof f);
    f.word = v;
    f.image = v >= KSEG0 && v < KSEG0 + RDRAM_BYTES ? (const u8 *)n64_place_of(NULL, v, -1) : NULL;
    memcpy(host, &f, sizeof f);
}

static u32 tex_frame_out(const u8 *host)
{
    TexFrame f;
    memcpy(&f, host, sizeof f);
    return f.word != 0 || f.image == NULL ? f.word : n64_word_of(NULL, f.image);
}

/* one record of struct sid from the original's bytes img; only the members whose bytes overlap [lo, hi) of the record (offsets) */
static void record_in(s32 sid, const u8 *img, u8 *host, u32 bytes, u32 lo, u32 hi)
{
    const LayoutStruct *st = &layout_structs[sid];
    const LayoutMember *m = &layout_members[st->first];

    for (u32 i = 0; i < st->nmem; i++, m++) {
        u32 cnt = elems_in(m, bytes);
        u32 span = m->kind == KIND_BYTES ? m->count : (cnt ? (cnt - 1) * m->es + m->width : 0);
        u8 *d = host + m->native_off;
        const u8 *s = img + m->n64_off;
        if (m->n64_off >= hi || m->n64_off + span <= lo) continue;
        if (m->kind == KIND_BYTES) { memcpy(d, s, m->count); continue; }
        if (ptr_kind(m->kind)) {
            for (u32 k = 0; k < cnt; k++, s += m->es) {
                void *p = n64_place_of(m, rd32(s), m->kind == KIND_PTR ? m->target : -1);
                memcpy(d + (size_t)k * sizeof(void *), &p, sizeof p);
            }
        } else if (cnt && m == m_blit_user_word) {
            blit_word_in(rd32(s), d);
        } else if (cnt && m == m_tex_output) {
            tex_frame_in(rd32(s), d);
        } else {
            for (u32 k = 0; k < cnt; k++, s += m->es) scalar_in(m->width, s, d + (size_t)k * m->width);
        }
    }
}

static void record_out(s32 sid, u8 *img, const u8 *host, u32 bytes)
{
    const LayoutStruct *st = &layout_structs[sid];
    const LayoutMember *m = &layout_members[st->first];

    for (u32 i = 0; i < st->nmem; i++, m++) {
        const u8 *s = host + m->native_off;
        u8 *d = img + m->n64_off;
        u32 cnt = elems_in(m, bytes);
        if (m->kind == KIND_BYTES) { memcpy(d, s, m->count); continue; }
        if (ptr_kind(m->kind)) {
            for (u32 k = 0; k < cnt; k++, d += m->es) {
                void *p;
                memcpy(&p, s + (size_t)k * sizeof(void *), sizeof p);
                wr32(d, n64_word_of(m, p));
            }
        } else if (cnt && m == m_blit_user_word) {
            wr32(d, blit_word_out(s));
        } else if (cnt && m == m_tex_output) {
            wr32(d, tex_frame_out(s));
        } else {
            for (u32 k = 0; k < cnt; k++, d += m->es) scalar_out(m->width, s + (size_t)k * m->width, d);
        }
    }
}

/* a single record holds the bytes given (the members past them are the next block's); an array holds its records whole */
static u32 record_bytes(u32 count, u32 stride) { return count <= 1 && stride ? stride : 0; }

void records_decode(s32 sid, const u8 *img, void *host, u32 count, u32 n64_stride, u32 n64)
{
    if (n64_ser_hooks && n64_ser_hooks->records_read) { n64_ser_hooks->records_read(sid, img, host, count, n64_stride, n64); return; }
    codec_init();
    for (u32 k = 0; k < (count ? count : 1u); k++)
        record_in(sid, img + (size_t)k * n64_stride, (u8 *)host + (size_t)k * layout_structs[sid].native_size, record_bytes(count, n64_stride), 0, ~0u);
}

void records_encode(s32 sid, const void *host, u32 count, u32 n64_stride, u32 n64, u8 *img)
{
    if (n64_ser_hooks && n64_ser_hooks->records_write) { n64_ser_hooks->records_write(sid, host, count, n64_stride, n64, img); return; }
    codec_init();
    for (u32 k = 0; k < (count ? count : 1u); k++)
        record_out(sid, img + (size_t)k * n64_stride, (const u8 *)host + (size_t)k * layout_structs[sid].native_size, record_bytes(count, n64_stride));
}

void root_elem_write(const LayoutRoot *r, u32 e, u8 *tmp)
{
    const u8 *s = (const u8 *)r->ptr + (size_t)e * r->native_stride;
    codec_init();          /* the union members' codecs (Blit.user_word, TexItem.output) for the roots too */
    if (r->sid >= 0) {
        record_out(r->sid, tmp, s, 0);
    } else if (r->kind == KIND_FN) {             /* a function pointer variable: its callback's ROM code address (cb_frame) */
        AnyFn f;
        void *q;
        u32 word;
        memcpy(&f, s, sizeof f);
        memcpy(&q, s, sizeof q);
        wr32(tmp, f != NULL && (word = n64_callback_addr(f)) != 0 ? word : n64_word_of(NULL, q));
    } else if (r->kind == KIND_PTR) {
        void *q;
        memcpy(&q, s, sizeof q);
        wr32(tmp, n64_word_of(NULL, q));
    } else {
        scalar_out(r->width, s, tmp);
    }
}

void root_elem_read_view(const LayoutRoot *r, u32 e, u8 *tmp)
{
    unplaced_reads_zero = 1;
    root_elem_write(r, e, tmp);
    unplaced_reads_zero = 0;
}

void roots_poison_words(u32 n64, u32 len, u32 word)
{
    u32 lo = PHYS(n64) & ~3u, hi = PHYS(n64) + len;
    u8 *tmp = NULL;
    size_t tmp_size = 0;

    if (n64_ser_hooks && n64_ser_hooks->roots_poison) { n64_ser_hooks->roots_poison(n64, len, word); return; }
    roots_init();
    codec_init();
    for (unsigned i = 0; i < layout_nroots; i++) {
        const LayoutRoot *r = &layout_roots[i];
        u32 base = PHYS(r->n64_base), end = PHYS(roots_end(i));
        u32 w = r->sid >= 0 ? layout_structs[r->sid].n64_size : r->width;
        if (end <= lo || base >= hi || !r->n64_stride) continue;
        if (tmp_size < w + 8) { tmp_size = w + 8; tmp = realloc(tmp, tmp_size); }
        for (u32 e = (base >= lo ? 0 : (lo - base) / r->n64_stride); e < roots_count_in_ram[i]; e++) {
            u32 eb = base + e * r->n64_stride, a, plo = ~0u, phi = 0;
            if (eb >= hi) break;
            if (eb + w <= lo) continue;
            root_elem_read_view(r, e, tmp);   /* only the members the poison covers are read back */
            /* every word of the root over the range reads the poison, also under a record over the payload (a merged-away block header: heap_free poisons it,
             * then drops its record; the static under it must read the poison, not its old value) */
            for (a = (eb > lo ? eb : lo) & ~3u; a < eb + w && a < hi; a += 4) {
                for (u32 j = 0; j < 4; j++) {
                    if (a + j < eb || a + j >= eb + w) continue;
                    tmp[a + j - eb] = (u8)(word >> (24 - 8 * j));
                    if (a + j - eb < plo) plo = a + j - eb;
                    if (a + j - eb + 1 > phi) phi = a + j - eb + 1;
                }
            }
            if (plo == ~0u) continue;
            {
                u8 *d = (u8 *)r->ptr + (size_t)e * r->native_stride;
                if (r->sid >= 0) record_in(r->sid, tmp, d, 0, plo, phi);
                else if (r->kind == KIND_PTR || r->kind == KIND_FN) { void *q = place_of_word(rd32(tmp)); memcpy(d, &q, sizeof q); }
                else scalar_in(r->width, tmp, d);
            }
        }
    }
    free(tmp);
}


/* ------------------------------------------------------------------------------------------------- an index past a native array (overrun.h) */
/* The element type of a native array whose place the model knows, and that place in the original. An element is `parts` native elements of the
 * base type (more than one: a row of a 2-D array), `part_stride` original bytes apart. */
typedef struct ArrayElem {
    u32 origin;          /* the original's address of element 0 */
    u32 stride;          /* original bytes from one element to the next */
    u32 parts, part_stride, part_bytes;
    size_t part_host;    /* host bytes of one part */
    s32 sid;             /* record parts: the struct id; -1: scalar, pointer or byte parts */
    u8 kind, width;
    const LayoutMember *m;  /* parts of a member array: the member (the pointer codec's flags and target) */
} ArrayElem;

/* the member of struct s whose host bytes hold native offset rem, and the index of the element there (NULL: none, or not at an element's start) */
static const LayoutMember *member_at_host(const LayoutStruct *s, size_t rem, u32 *k)
{
    const LayoutMember *m = &layout_members[s->first];
    for (u32 j = 0; j < s->nmem; j++, m++) {
        size_t esz = member_host_size(m), sz = m->kind == KIND_BYTES ? m->count : esz * m->count;
        if (rem < m->native_off || rem >= m->native_off + sz) continue;
        if ((rem - m->native_off) % esz) return NULL;
        *k = (u32)((rem - m->native_off) / esz);
        return m;
    }
    return NULL;
}

/* the parts of an element of elem_size host bytes over a base type of part_host bytes */
static int elem_parts(ArrayElem *e, size_t elem_size)
{
    if (e->part_host == 0 || elem_size % e->part_host) return 0;
    e->parts = (u32)(elem_size / e->part_host);
    e->stride = e->parts * e->part_stride;
    return 1;
}

/* the array whose element 0 is the host place `first`, inside a record of struct sid at host `rec` whose original address is `rec_origin`: the record
 * array itself (rem 0, whole records) or an array member of the record */
static int elem_in_record(s32 sid, const u8 *rec, u32 rec_origin, u32 rec_stride, const void *first, size_t elem_size, ArrayElem *e)
{
    const LayoutStruct *st = &layout_structs[sid];
    size_t rem = (size_t)((const u8 *)first - rec);
    u32 k;
    const LayoutMember *m;

    if (rem == 0 && elem_size % st->native_size == 0) {
        e->origin = rec_origin;
        e->sid = sid;
        e->part_stride = rec_stride;
        e->part_bytes = st->n64_size;
        e->part_host = st->native_size;
        return elem_parts(e, elem_size);
    }
    if ((m = member_at_host(st, rem, &k)) == NULL) return 0;
    e->origin = rec_origin + m->n64_off + k * (m->kind == KIND_BYTES ? 1u : m->es);
    e->sid = -1;
    e->kind = m->kind;
    e->width = m->kind == KIND_BYTES ? 1 : m->width;
    e->m = m;
    e->part_stride = m->kind == KIND_BYTES ? 1 : m->es;
    e->part_bytes = e->width;
    e->part_host = member_host_size(m);
    return elem_parts(e, elem_size);
}

static int overrun_view_elem(const void *first, size_t elem_size, ArrayElem *e);

/* the element type and the original's place of the native array whose element 0 is `first`: a root of the layout table, an array member of a root
 * element, of a record over a heap payload or of an overrun view */
static int array_elem_of(const void *first, size_t elem_size, ArrayElem *e)
{
    unsigned lo = 0, hi = layout_nroots;
    const HeapRecordEntry *hr;

    memset(e, 0, sizeof *e);
    roots_init();
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if ((const char *)layout_roots[roots_by_host[mid]].ptr <= (const char *)first) lo = mid + 1; else hi = mid;
    }
    if (lo) {
        const LayoutRoot *r = &layout_roots[roots_by_host[lo - 1]];
        size_t off = (size_t)((const char *)first - (const char *)r->ptr);
        size_t idx = off / r->native_stride;
        if (idx < r->count) {
            const u8 *elem = (const u8 *)r->ptr + idx * r->native_stride;
            u32 origin = r->n64_base + (u32)idx * r->n64_stride;
            if (r->sid >= 0) return elem_in_record(r->sid, elem, origin, r->n64_stride, first, elem_size, e);
            if (off % r->native_stride) return 0;
            e->origin = origin;
            e->sid = -1;
            e->kind = r->kind;
            e->width = r->width;
            e->part_stride = r->n64_stride;
            e->part_bytes = r->width;
            e->part_host = r->native_stride;
            return elem_parts(e, elem_size);
        }
    }
    if (overrun_view_elem(first, elem_size, e)) return 1;
    for (u32 i = 0; i < foreign_nruns; i++) {    /* a typed run of host records that stand for the original's (foreign_add_records) */
        const ForeignRun *f = &foreign_runs[i];
        size_t d;
        if (f->sid < 0 || (const u8 *)first < (const u8 *)f->host || (const u8 *)first >= (const u8 *)f->host + f->host_size) continue;
        d = (size_t)((const u8 *)first - (const u8 *)f->host) / f->elem_host;
        return elem_in_record(f->sid, (const u8 *)f->host + d * f->elem_host, f->n64 + (u32)d * f->elem_n64, f->elem_n64, first, elem_size, e);
    }
    for (unsigned i = 0; (hr = heap_record_nth(i)) != NULL; i++) {
        size_t ns = layout_structs[hr->sid].native_size, d;
        u32 count = hr->count ? hr->count : 1, stride = hr->stride ? hr->stride : layout_structs[hr->sid].n64_size;
        if ((const u8 *)first < (const u8 *)hr->host || (const u8 *)first >= (const u8 *)hr->host + count * ns) continue;
        d = (size_t)((const u8 *)first - (const u8 *)hr->host) / ns;
        return elem_in_record(hr->sid, (const u8 *)hr->host + d * ns, hr->heap->origin + hr->pos + (u32)d * stride, stride, first, elem_size, e);
    }
    return 0;
}

/* the original's bytes of an element: from the first byte of its first part to the last byte of its last */
static u32 elem_bytes(const ArrayElem *e) { return (e->parts - 1) * e->part_stride + e->part_bytes; }

/* ---- the original's bytes at an address, from their homes
 * A byte's home is a member of a root element (the record codec writes the element out and reads back only the members a write covers), else an
 * arena byte of a heap, else a byte of a foreign byte run, else a loose byte: a byte the model holds nowhere (an unmodelled range), kept here as the
 * loads put it and the overrun views write it. The harness's serializer knows every home itself (N64SerHooks.bytes_read / bytes_write). */
#define LOOSE_PAGE 4096u
static u8 *loose_pages[RDRAM_BYTES / LOOSE_PAGE];

/* A byte past the console memory (an element whose start lies inside it and whose end runs past it: the original reads only the members inside)
 * reads as 0; a store there is the original's fault. */
static u8 loose_byte(u32 phys)
{
    const u8 *p = phys < RDRAM_BYTES ? loose_pages[phys / LOOSE_PAGE] : NULL;
    return p ? p[phys % LOOSE_PAGE] : 0;
}
static void loose_byte_set(u32 phys, u8 v)
{
    u8 **p;
    if (phys >= RDRAM_BYTES) pp_fault("overrun: a store past the console memory", phys);
    p = &loose_pages[phys / LOOSE_PAGE];
    if (*p == NULL && v == 0) return;
    if (*p == NULL && (*p = calloc(LOOSE_PAGE, 1)) == NULL) pp_fault("overrun: out of host memory", phys);
    (*p)[phys % LOOSE_PAGE] = v;
}

void loose_bytes_load(u32 at, const u8 *bytes, u32 n)
{
    u32 phys = PHYS(at);
    for (u32 i = 0; i < n && phys + i < RDRAM_BYTES; i++) loose_byte_set(phys + i, bytes ? bytes[i] : 0);
}

/* the member of a record of struct s that covers byte rem (NULL: padding) */
static const LayoutMember *member_covering(const LayoutStruct *s, u32 rem)
{
    const LayoutMember *m = &layout_members[s->first];
    for (u32 i = 0; i < s->nmem; i++, m++) {
        if (rem < m->n64_off) continue;
        u32 d = rem - m->n64_off;
        if (m->kind == KIND_BYTES ? d < m->count : (d / m->es < m->count && d % m->es < m->width)) return m;
    }
    return NULL;
}

/* the root and element whose member (or scalar) holds the byte phys */
static int root_byte_home(u32 phys, unsigned *ri, u32 *ei)
{
    unsigned lo = 0, hi = layout_nroots;
    roots_init();
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (PHYS(layout_roots[mid].n64_base) <= phys) lo = mid + 1; else hi = mid;
    }
    for (unsigned i = lo; i-- > 0;) {
        const LayoutRoot *r = &layout_roots[i];
        u32 base = PHYS(r->n64_base), w = r->sid >= 0 ? layout_structs[r->sid].n64_size : r->width, e, rem;
        if (PHYS(roots_end_prefix[i]) <= phys) break;
        if (phys >= PHYS(roots_end(i)) || !r->n64_stride) continue;
        e = (phys - base) / r->n64_stride;
        rem = phys - base - e * r->n64_stride;
        if (e >= roots_count_in_ram[i] || rem >= w) continue;
        if (r->sid >= 0 && member_covering(&layout_structs[r->sid], rem) == NULL) continue;
        *ri = i;
        *ei = e;
        return 1;
    }
    return 0;
}

static Heap *heap_holding(u32 phys, u32 *pos) { return heap_of_word(KSEG0 | phys, pos); }

static const ForeignRun *foreign_byte_run(u32 phys)
{
    const ForeignRun *f = foreign_nruns ? foreign_find_data(phys) : NULL;
    return f && !f->elem_n64 && f->host_size && phys - PHYS(f->n64) < f->host_size ? f : NULL;
}

/* a host buffer of at least n bytes that grows as asked (*buf, *cap: the caller's own pair) */
static u8 *grown(u8 **buf, size_t *cap, size_t n)
{
    if (*cap < n) {
        free(*buf);
        if ((*buf = malloc(n)) == NULL) pp_fault("overrun: out of host memory", (u32)n);
        *cap = n;
    }
    return *buf;
}

static u8 *elem_image;          /* one root element in the original's bytes (model_bytes_read / model_bytes_write) */
static size_t elem_image_cap;

static void model_bytes_read(u32 at, u8 *dst, u32 n)
{
    u8 *tmp = NULL;
    unsigned cri = ~0u;
    u32 cei = 0;

    if (n64_ser_hooks && n64_ser_hooks->bytes_read) {
        u32 inside = PHYS(at) >= RDRAM_BYTES ? 0 : PHYS(at) + n > RDRAM_BYTES ? RDRAM_BYTES - PHYS(at) : n;
        n64_ser_hooks->bytes_read(at, dst, inside);
        memset(dst + inside, 0, n - inside);          /* past the console memory: loose_byte */
        return;
    }
    for (u32 i = 0; i < n; i++) {
        u32 phys = PHYS(at + i), pos, ei;
        unsigned ri;
        const ForeignRun *f;
        if (root_byte_home(phys, &ri, &ei)) {
            const LayoutRoot *r = &layout_roots[ri];
            if (ri != cri || ei != cei) {
                tmp = grown(&elem_image, &elem_image_cap, r->sid >= 0 ? layout_structs[r->sid].n64_size : r->width);
                root_elem_read_view(r, ei, tmp);
                cri = ri;
                cei = ei;
            }
            dst[i] = tmp[phys - PHYS(r->n64_base) - ei * r->n64_stride];
        } else if (heap_holding(phys, &pos) != NULL) {
            heap_bytes(KSEG0 | phys, &dst[i], 1);
        } else if ((f = foreign_byte_run(phys)) != NULL) {
            dst[i] = ((const u8 *)f->host)[phys - PHYS(f->n64)];
        } else {
            dst[i] = loose_byte(phys);
        }
    }
}

static void model_bytes_write(u32 at, const u8 *src, u32 n)
{

    if (n64_ser_hooks && n64_ser_hooks->bytes_write) {
        if (PHYS(at) + n > RDRAM_BYTES) pp_fault("overrun: a store past the console memory", PHYS(at) + n);
        n64_ser_hooks->bytes_write(at, src, n);
        return;
    }
    codec_init();
    for (u32 i = 0; i < n; i++) {
        u32 phys = PHYS(at + i), pos, ei;
        unsigned ri;
        Heap *h;
        const ForeignRun *f;
        if (root_byte_home(phys, &ri, &ei)) {
            const LayoutRoot *r = &layout_roots[ri];
            u32 rem = phys - PHYS(r->n64_base) - ei * r->n64_stride;
            u8 *d = (u8 *)r->ptr + (size_t)ei * r->native_stride;
            u8 *tmp = grown(&elem_image, &elem_image_cap, r->sid >= 0 ? layout_structs[r->sid].n64_size : r->width);
            root_elem_read_view(r, ei, tmp);
            tmp[rem] = src[i];
            if (r->sid >= 0) record_in(r->sid, tmp, d, 0, rem, rem + 1);
            else if (r->kind == KIND_PTR || r->kind == KIND_FN) { void *q = place_of_word(rd32(tmp)); memcpy(d, &q, sizeof q); }
            else scalar_in(r->width, tmp, d);
        } else if ((h = heap_holding(phys, &pos)) != NULL) {
            heap_write(heap_place(h, pos), &src[i], 1);
        } else if ((f = foreign_byte_run(phys)) != NULL) {
            ((u8 *)f->host)[phys - PHYS(f->n64)] = src[i];
        } else {
            loose_byte_set(phys, src[i]);
        }
    }
}

/* ---- homes of the element's own type */
/* the same class of value: a pointer, a function, a byte of a byte run, or any other scalar (a scalar's host bits are its N64 value of that width,
 * whatever its kind) */
static int same_class(u8 a, u8 b)
{
    if (ptr_kind(a) || ptr_kind(b)) return a == b;
    return (a == KIND_BYTES) == (b == KIND_BYTES);
}

/* the scalar, pointer or byte member (or scalar root element) of width `width` and kind's class that starts at phys, else NULL */
static void *scalar_home_at(u32 phys, u8 kind, u8 width)
{
    unsigned ri;
    u32 ei;
    const LayoutRoot *r;
    u32 rem, d;
    u8 *elem;
    const LayoutMember *m;

    if (!root_byte_home(phys, &ri, &ei)) return NULL;
    r = &layout_roots[ri];
    rem = phys - PHYS(r->n64_base) - ei * r->n64_stride;
    elem = (u8 *)r->ptr + (size_t)ei * r->native_stride;
    if (r->sid < 0) return rem == 0 && r->width == width && same_class(r->kind, kind) ? elem : NULL;
    m = member_covering(&layout_structs[r->sid], rem);
    d = rem - m->n64_off;
    if (m->kind == KIND_BYTES) return width == 1 && kind == KIND_BYTES ? elem + m->native_off + d : NULL;
    if (d % m->es || m->width != width || !same_class(m->kind, kind)) return NULL;
    return elem + m->native_off + (size_t)(d / m->es) * member_host_size(m);
}

/* ---- overrun views */
typedef struct OverrunView {
    u32 at, bytes;
    ArrayElem e;
    u8 *host, *snap;        /* the element (host bytes), the original's bytes it was last read from */
    size_t host_cap, snap_cap;
    int live;
} OverrunView;
#define OVERRUN_VIEWS 64u
static OverrunView overrun_views[OVERRUN_VIEWS];
static u32 overrun_next, overrun_stale_bytes;

u32 overrun_stale(void) { return overrun_stale_bytes; }

static void view_decode(OverrunView *v)
{
    const ArrayElem *e = &v->e;
    model_bytes_read(v->at, v->snap, v->bytes);
    codec_init();
    for (u32 k = 0; k < e->parts; k++) {
        const u8 *s = v->snap + k * e->part_stride;
        u8 *d = v->host + k * e->part_host;
        if (e->sid >= 0) {
            records_decode(e->sid, s, d, 1, e->part_bytes, v->at + k * e->part_stride);
        } else if (e->kind == KIND_BYTES) {
            *d = *s;
        } else if (ptr_kind(e->kind)) {
            void *p = e->m ? n64_place_of(e->m, rd32(s), e->kind == KIND_PTR ? e->m->target : -1) : place_of_word(rd32(s));
            if (!e->m && e->kind == KIND_FN) {   /* a function pointer variable: the callback of its ROM code address */
                AnyFn fn = callback_of(rd32(s));
                if (fn) memcpy(&p, &fn, sizeof p);
            }
            memcpy(d, &p, sizeof p);
        } else {
            scalar_in(e->width, s, d);
        }
    }
}

static void view_encode(const OverrunView *v, u8 *out)
{
    const ArrayElem *e = &v->e;
    memcpy(out, v->snap, v->bytes);       /* the bytes no member of the element covers stay as read */
    codec_init();
    for (u32 k = 0; k < e->parts; k++) {
        u8 *d = out + k * e->part_stride;
        const u8 *s = v->host + k * e->part_host;
        if (e->sid >= 0) {
            records_encode(e->sid, s, 1, e->part_bytes, v->at + k * e->part_stride, d);
        } else if (e->kind == KIND_BYTES) {
            *d = *s;
        } else if (ptr_kind(e->kind)) {
            void *p;
            AnyFn fn;
            u32 w;
            memcpy(&p, s, sizeof p);
            memcpy(&fn, s, sizeof fn);
            wr32(d, !e->m && e->kind == KIND_FN && fn && (w = n64_callback_addr(fn)) != 0 ? w : n64_word_of(e->m, p));
        } else {
            scalar_out(e->width, s, d);
        }
    }
}

/* the view holds a change the code made since it was last read or written back */
static u8 *changed_image;
static size_t changed_image_cap;

static int view_changed_bytes(const OverrunView *v)
{
    u8 *mine = grown(&changed_image, &changed_image_cap, v->bytes);
    view_encode(v, mine);
    return memcmp(mine, v->snap, v->bytes) != 0;
}

/* the bytes the code changed in the view into their homes (a byte another path changed meanwhile as well, to another value, is a conflict); a live
 * view whose bytes they overlap reads them again. A view the code did not change costs its encoding only: nothing is read. */
static u8 *flush_mine, *flush_now;
static size_t flush_mine_cap, flush_now_cap;
static void views_reread_over(const OverrunView *writer, u32 at, u32 n);

static void view_flush(OverrunView *v)
{
    u8 *mine = grown(&flush_mine, &flush_mine_cap, v->bytes), *now = grown(&flush_now, &flush_now_cap, v->bytes);
    u32 j = 0;

    view_encode(v, mine);
    if (view_pass_active() && getenv("VIEW_PASS_CHECK") && memcmp(mine, v->snap, v->bytes) != 0)
        fprintf(stderr, "view_pass: a view pass flushed an overrun view's changes (0x%08x, %u bytes)\n", v->at, v->bytes);
    while (j < v->bytes) {
        u32 run, k;
        if (mine[j] == v->snap[j]) {
            j++;
            continue;
        }
        for (run = j; run < v->bytes && mine[run] != v->snap[run]; run++) {}
        model_bytes_read(v->at + j, now + j, run - j);
        for (k = j; k < run; k++)
            if (now[k] != v->snap[k] && now[k] != mine[k]) pp_fault("overrun: a byte of an overrun view changed under it", v->at + k);
        model_bytes_write(v->at + j, mine + j, run - j);
        memcpy(v->snap + j, mine + j, run - j);
        views_reread_over(v, v->at + j, run - j);
        j = run;
    }
}

void overrun_flush(void)
{
    for (u32 i = 0; i < OVERRUN_VIEWS; i++)
        if (overrun_views[i].live) view_flush(&overrun_views[i]);
}

/* the overrun view whose host holds p, and the part k there */
static const OverrunView *view_holding(const void *p, u32 *k)
{
    for (u32 i = 0; i < OVERRUN_VIEWS; i++) {
        const OverrunView *v = &overrun_views[i];
        size_t host = (size_t)v->e.parts * v->e.part_host;
        if (!v->live || (const u8 *)p < v->host || (const u8 *)p >= v->host + host) continue;
        *k = (u32)((size_t)((const u8 *)p - v->host) / v->e.part_host);
        return v;
    }
    return NULL;
}

/* an array inside an overrun view of records (an array member of the record there, or the records themselves) */
static int overrun_view_elem(const void *first, size_t elem_size, ArrayElem *e)
{
    u32 k;
    const OverrunView *v = view_holding(first, &k);
    if (v == NULL) return 0;
    if (v->e.sid < 0) {        /* a view of scalars: the array of its parts */
        *e = v->e;
        e->origin = v->at + k * v->e.part_stride;
        return elem_parts(e, elem_size);
    }
    return elem_in_record(v->e.sid, v->host + k * v->e.part_host, v->at + k * v->e.part_stride, v->e.part_stride, first, elem_size, e);
}

/* the original's address of a member of an overrun view */
static int overrun_view_origin(const void *p, u32 *word)
{
    u32 k, o;
    const OverrunView *v = view_holding(p, &k);
    size_t rem;
    if (v == NULL) return 0;
    rem = (size_t)((const u8 *)p - v->host) - (size_t)k * v->e.part_host;
    if (v->e.sid < 0) {
        if (rem) return 0;
        o = 0;
    } else if ((o = n64_struct_origin_off(&layout_structs[v->e.sid], rem)) == ~0u) {
        return 0;
    }
    *word = v->at + k * v->e.part_stride + o;
    return 1;
}

int n64_overrun_origin(const void *p, u32 *word)
{
    return overrun_view_origin(p, word);
}

/* every live view but `writer` over any of the original's bytes [at, at + n) reads its bytes again (they were just written into their homes) */
static void views_reread_over(const OverrunView *writer, u32 at, u32 n)
{
    for (u32 i = 0; i < OVERRUN_VIEWS; i++) {
        OverrunView *o = &overrun_views[i];
        if (o == writer || !o->live || o->at >= at + n || o->at + o->bytes <= at) continue;
        if (view_changed_bytes(o)) {        /* it holds changes of its own: its flush compares them with what the homes hold now (a conflict faults) */
            overrun_stale_bytes++;
            continue;
        }
        view_decode(o);
    }
}

static int same_elem(const ArrayElem *a, const ArrayElem *b)
{
    return a->sid == b->sid && a->kind == b->kind && a->width == b->width && a->parts == b->parts && a->part_stride == b->part_stride && a->m == b->m;
}

/* the overrun view of element type e at the original's address at (the live one when there is one: it was just read again) */
static void *overrun_view(u32 at, const ArrayElem *e)
{
    OverrunView *v;
    size_t host = (size_t)e->parts * e->part_host;
    u32 bytes = elem_bytes(e);

    for (u32 i = 0; i < OVERRUN_VIEWS; i++)
        if (overrun_views[i].live && overrun_views[i].at == at && same_elem(&overrun_views[i].e, e)) {
            view_decode(&overrun_views[i]);     /* written back above; read again: another path may have changed its bytes */
            return overrun_views[i].host;
        }
    v = &overrun_views[overrun_next++ % OVERRUN_VIEWS];
    grown(&v->host, &v->host_cap, host);
    grown(&v->snap, &v->snap_cap, bytes);
    memset(v->host, 0, host);
    v->at = at;
    v->bytes = bytes;
    v->e = *e;
    v->live = 1;
    view_decode(v);
    return v->host;
}

/* the element of type e at the original's address at */
static void *overrun_element(u32 at, const ArrayElem *ep, unsigned line)
{
    ArrayElem e = *ep;
    u32 phys, bytes, pos;
    Heap *h;
    void *p;

    bytes = elem_bytes(&e);
    phys = PHYS(at);
    if (at < KSEG0 || at >= 0xC0000000u || phys >= RDRAM_BYTES) pp_fault("native array index out of range", line);
    overrun_flush();                        /* the overrun accesses before this one are in their homes: this one reads what they wrote */
    if (e.parts == 1 && e.sid >= 0) {
        if ((p = root_record_at(pool_record_sid(e.sid), phys)) != NULL) return p;
        if ((h = heap_holding(phys, &pos)) != NULL && pos + bytes <= heap_end_pos(h)) return heap_view(e.sid, heap_place(h, pos), 0);
    }
    if (e.parts == 1 && e.sid < 0 && (p = scalar_home_at(phys, e.kind, e.width)) != NULL) return p;
    return overrun_view(at, &e);
}

void (*overrun_note_hook)(const void *first, u32 array_origin, u32 index, unsigned line);

void *overrun_at(const void *first, size_t elem_size, u32 index, unsigned line)
{
    ArrayElem e;

    if (!array_elem_of(first, elem_size, &e)) pp_fault("native array index out of range", line);
    if (overrun_note_hook) overrun_note_hook(first, e.origin, index, line);
    if (view_pass_active() && getenv("VIEW_PASS_CHECK"))
        fprintf(stderr, "view_pass: a view pass read past an array (origin 0x%08x, index %u, line %u)\n", e.origin, index, line);
    return overrun_element(e.origin + index * e.stride, &e, line);   /* the original's 32-bit address arithmetic */
}

/* the original's address of [place + off, place + off + n): a place with no origin, or a range outside the console memory, is a fault */
static u32 original_range(const void *place, u32 off, u32 n, unsigned line)
{
    u32 at;

    if (!place_origin(place, &at) && !n64_root_origin(place, &at) && !n64_foreign_origin(place, &at)) pp_fault("original_bytes: a place with no origin", line);
    at += off;                                  /* the original's 32-bit address arithmetic */
    if (at < KSEG0 || at >= 0xC0000000u || PHYS(at) + n > RDRAM_BYTES) pp_fault("native array index out of range", line);
    return at;
}

void original_bytes(const void *place, u32 off, u8 *dst, u32 n, unsigned line)
{
    u32 at = original_range(place, off, n, line);

    overrun_flush();                        /* the overrun views' changed bytes are in their homes */
    model_bytes_read(at, dst, n);
}

void original_bytes_write(const void *place, u32 off, const u8 *src, u32 n, unsigned line)
{
    u32 at = original_range(place, off, n, line);

    overrun_flush();
    model_bytes_write(at, src, n);
    views_reread_over(NULL, at, n);             /* the live overrun views over those bytes read them again */
}

void *overrun_row(const void *row0, const void *row1, size_t row_size, u32 index, unsigned line)
{
    ArrayElem e, e1;

    if (!array_elem_of(row0, row_size, &e) || !array_elem_of(row1, row_size, &e1)) pp_fault("native array index out of range", line);
    if (overrun_note_hook) overrun_note_hook(row0, e.origin, index, line);
    return overrun_element(e.origin + index * (e1.origin - e.origin), &e, line);
}
