/*
 * page.c -- the page source of the GPU boundary (gbi.h gfx_page_read): the original's bytes of a range of the console memory composed from the
 * typed state, for the HLE renderer's frame record (Rush2049-Mac gcb.c) and the runner's frame dump. Every byte comes from a typed origin: a heap arena and
 * the records over its payloads, a root of the layout table (the record codec, records.c), a loader's byte run, a resource's byte object, the frame's
 * output blocks (gfx_frame_bytes). A byte nothing holds reads 0; a root element gives the bytes of its members (not its padding).
 */
#include "native/layout.h"
#include "native/heap.h"
#include "native/gbi.h"
#include "native/app.h"
#include <stdlib.h>
#include <string.h>

#define PHYS(a) ((a) & 0x1FFFFFFFu)
#define RAM_BYTES 0x800000u     /* the console's memory with the Expansion Pak */

static void overlay_bytes(u8 *dst, u32 phys, u32 n, const u8 *src, u32 src_phys, u32 src_n)
{
    u32 lo = phys > src_phys ? phys : src_phys, hi = phys + n < src_phys + src_n ? phys + n : src_phys + src_n;
    if (lo < hi) memcpy(dst + (lo - phys), src + (lo - src_phys), hi - lo);
}

/* the member bytes of a root element (tmp: the element as the record codec wrote it, w bytes from eb): the bytes the element's members hold. A record's
 * padding is no member: it is no typed origin of its bytes, which an overlapping root's member, a heap or a byte run may hold (the scheduler record sched
 * lies under the 641-byte record gc_aud_sched, whose only member is its first byte) */
static void overlay_members(u8 *dst, u32 phys, u32 n, const u8 *tmp, u32 eb, u32 w, const LayoutStruct *st)
{
    const LayoutMember *m = &layout_members[st->first];
    for (u32 j = 0; j < st->nmem; j++, m++) {
        if (m->kind == KIND_BYTES) {
            if (m->n64_off < w) overlay_bytes(dst, phys, n, tmp + m->n64_off, eb + m->n64_off, m->count < w - m->n64_off ? m->count : w - m->n64_off);
            continue;
        }
        for (u32 k = 0; k < m->count; k++) {
            u32 off = m->n64_off + k * m->es;
            if (off >= w) break;
            overlay_bytes(dst, phys, n, tmp + off, eb + off, m->width < w - off ? m->width : w - off);
        }
    }
}

/* An untyped run of the layout (bytes_store, and lang_data) yields the bytes that lie in a heap arena to the arena: the run stands for bytes the
 * generator saw at an address of the heap region (the default heap's header and first blocks, the language block's payload),
 * which the arena holds as the heap the game made there (the serializer's rule, tools/native/harness/n64_ser.c raw_run). */
static int raw_run(const LayoutRoot *r)
{
    return r->sid < 0 && (((const u8 *)r->ptr >= bytes_store && (const u8 *)r->ptr < bytes_store + sizeof bytes_store) || r->ptr == (const void *)lang_data);
}
/* the bytes [lo, hi) of an untyped run (its storage at base) that lie in no heap arena, into the page */
static void raw_outside_heaps(u8 *dst, u32 phys, const u8 *run, u32 base, u32 lo, u32 hi)
{
    while (lo < hi) {
        const Heap *h;
        u32 next = hi;
        int inside = 0;
        for (unsigned i = 0; (h = heap_nth(i)) != NULL; i++) {
            u32 hlo = PHYS(h->origin), hhi = hlo + heap_end_pos(h);
            if (lo >= hlo && lo < hhi) { lo = hhi; inside = 1; break; }
            if (hlo > lo && hlo < next) next = hlo;
        }
        if (inside) continue;
        memcpy(dst + (lo - phys), run + (lo - base), next - lo);
        lo = next;
    }
}

/* the header records of a heap (the Heap header at its origin, a Block header in front of every payload): their bytes are the arena's (heap_sync
 * writes them there) over any root that lies in the heap region, as the serializer's header objects claim their bytes over the roots.
 * b == NULL: the Heap header itself. */
static void heap_header_overlay(const Heap *h, const Block *b, u8 *dst, u32 phys, u32 n)
{
    u8 tmp[64];
    u32 hlo = PHYS(h->origin), hn = heap_end_pos(h), hb = layout_structs[SID_Heap].n64_size < sizeof tmp ? layout_structs[SID_Heap].n64_size : (u32)sizeof tmp;
    if (hlo >= phys + n || hlo + hn <= phys) return;
    if (!b) {
        if (hb <= hn) { heap_read_view(heap_place((Heap *)h, 0), tmp, hb); overlay_bytes(dst, phys, n, tmp, hlo, hb); }
        return;
    }
    if (hlo + b->pos >= phys + n || hlo + b->pos + HEAP_HEADER_BYTES <= phys || b->pos + HEAP_HEADER_BYTES > hn) return;
    heap_read_view(heap_place((Heap *)h, b->pos), tmp, HEAP_HEADER_BYTES);
    overlay_bytes(dst, phys, n, tmp, hlo + b->pos, HEAP_HEADER_BYTES);
}

/* the scratch of one page read: the record codec's element or a record's bytes */
typedef struct { u8 *tmp; size_t size; } Scratch;
static u8 *scratch(Scratch *s, size_t n)
{
    if (s->size < n) { s->size = n; s->tmp = realloc(s->tmp, n); }
    return s->tmp;
}

/* root i's bytes in [phys, phys + n) */
static void root_overlay(unsigned i, u8 *dst, u32 phys, u32 n, Scratch *s)
{
    const LayoutRoot *rt = &layout_roots[i];
    u32 base = PHYS(rt->n64_base), end = PHYS(roots_end(i));
    u32 w = rt->sid >= 0 ? layout_structs[rt->sid].n64_size : rt->width;
    if (end <= phys || base >= phys + n || !rt->n64_stride) return;
    if (raw_run(rt)) {                                  /* an untyped run: its bytes outside the heap arenas */
        raw_outside_heaps(dst, phys, (const u8 *)rt->ptr, base, base > phys ? base : phys, end < phys + n ? end : phys + n);
        return;
    }
    u32 span = rt->sid >= 0 && layout_structs[rt->sid].span > w ? layout_structs[rt->sid].span : w;   /* the encoder writes every member, up to the span */
    u8 *tmp = scratch(s, span + 8);
    for (u32 e = base >= phys ? 0 : (phys - base) / rt->n64_stride; e < roots_count_in_ram[i]; e++) {
        u32 eb = base + e * rt->n64_stride;
        if (eb >= phys + n) break;
        if (eb + w <= phys) continue;
        memset(tmp, 0, span);
        root_elem_read_view(rt, e, tmp);
        if (rt->sid >= 0) overlay_members(dst, phys, n, tmp, eb, w, &layout_structs[rt->sid]);
        else overlay_bytes(dst, phys, n, tmp, eb, w);
    }
}

static u32 record_bytes(const HeapRecordEntry *r)
{
    return r->count > 1 ? r->count * r->stride : (r->bytes ? r->bytes : layout_structs[r->sid].n64_size);
}

/* a record over a payload: its bytes in [phys, phys + n) (they hold their bytes over a root of an overlay's statics) */
static void record_overlay(const HeapRecordEntry *r, u8 *dst, u32 phys, u32 n, Scratch *s)
{
    u32 rlo = PHYS(r->heap->origin + r->pos), rn = record_bytes(r);
    if (rlo >= phys + n || rlo + rn <= phys) return;
    u8 *tmp = scratch(s, rn + 8);
    memset(tmp, 0, rn);
    heap_read_view(heap_place(r->heap, r->pos), tmp, rn);
    overlay_bytes(dst, phys, n, tmp, rlo, rn);
}

/* a plain byte run of a loader or a thunk */
static void run_overlay(const ForeignRun *f, u8 *dst, u32 phys, u32 n)
{
    if (f->elem_n64 || !f->host_size) return;
    overlay_bytes(dst, phys, n, f->host, PHYS(f->n64), f->size < f->host_size ? f->size : f->host_size);
}

/* ---- the page index (gfx_page_index_begin / gfx_page_index_end) ---------------------------------------------------------------------
 * A frame build reads a few hundred pages of a state that does not change while it runs, and every page read walked every root, record,
 * heap header and byte run of the layout. Between begin and end, each 4 KB page of the low 8 MB lists the ones whose bytes can reach it
 * (a superset: the overlays above still test their own ranges), in the order the full walk takes them, so a page read gives the same
 * bytes from the candidates only. */
#define INDEX_PAGE_SHIFT 12u
#define INDEX_PAGES (0x800000u >> INDEX_PAGE_SHIFT)
typedef struct { u32 *start; u32 *item; } PageLists;   /* the items of page p: item[start[p] .. start[p + 1]) */
typedef struct { const Heap *heap; const Block *block; } HeaderRef;
static struct {
    int on;
    PageLists roots, records, runs, headers;
    HeaderRef *header_refs;
} page_index;

/* the pages of [lo, hi) (at least the page of lo) */
static void page_span(u32 lo, u32 hi, u32 *first, u32 *last)
{
    if (hi <= lo) hi = lo + 1;
    *first = lo >> INDEX_PAGE_SHIFT;
    *last = (hi - 1) >> INDEX_PAGE_SHIFT;
}

/* lists of n items whose byte range item k gives (range: [lo, hi) physical, or 0 to leave the item out) */
static int lists_build(PageLists *l, unsigned n, int (*range)(unsigned k, u32 *lo, u32 *hi))
{
    l->start = calloc(INDEX_PAGES + 1, sizeof *l->start);
    if (!l->start) return -1;
    u32 total = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            for (u32 p = 0, at = 0; p <= INDEX_PAGES; p++) { u32 c = l->start[p]; l->start[p] = at; at += c; }
            l->item = malloc((size_t)(total ? total : 1) * sizeof *l->item);
            if (!l->item) return -1;
        }
        u32 *fill = pass == 1 ? calloc(INDEX_PAGES, sizeof *fill) : NULL;
        if (pass == 1 && !fill) return -1;
        for (unsigned k = 0; k < n; k++) {
            u32 lo, hi, first, last;
            if (!range(k, &lo, &hi)) continue;
            if (lo >= 0x800000u) continue;                          /* no indexed page reaches it */
            if (hi < lo) { first = 0; last = INDEX_PAGES - 1; }     /* a wrapped range: every page */
            else page_span(lo, hi, &first, &last);
            if (last >= INDEX_PAGES) last = INDEX_PAGES - 1;
            for (u32 p = first; p <= last; p++) {
                if (pass == 0) { l->start[p]++; total++; }
                else l->item[l->start[p] + fill[p]++] = k;
            }
        }
        free(fill);
    }
    return 0;
}

static int root_range(unsigned i, u32 *lo, u32 *hi)
{
    const LayoutRoot *rt = &layout_roots[i];
    if (!rt->n64_stride) return 0;
    *lo = PHYS(rt->n64_base); *hi = PHYS(roots_end(i));
    return 1;
}
static int record_range(unsigned i, u32 *lo, u32 *hi)
{
    const HeapRecordEntry *r = heap_record_nth(i);
    *lo = PHYS(r->heap->origin + r->pos); *hi = *lo + record_bytes(r);
    return 1;
}
static int run_range(unsigned k, u32 *lo, u32 *hi)
{
    const ForeignRun *f = &foreign_runs[foreign_data_idx[k]];
    if (f->elem_n64 || !f->host_size) return 0;
    *lo = PHYS(f->n64); *hi = *lo + (f->size < f->host_size ? f->size : f->host_size);
    return 1;
}
static int header_range(unsigned k, u32 *lo, u32 *hi)
{
    const HeaderRef *r = &page_index.header_refs[k];
    *lo = PHYS(r->heap->origin) + (r->block ? r->block->pos : 0);
    *hi = *lo + (r->block ? HEAP_HEADER_BYTES : 64u);
    return 1;
}

static void lists_free(PageLists *l) { free(l->start); free(l->item); l->start = NULL; l->item = NULL; }

void gfx_page_index_end(void)
{
    heap_flushed_reads_end();
    lists_free(&page_index.roots); lists_free(&page_index.records); lists_free(&page_index.runs); lists_free(&page_index.headers);
    free(page_index.header_refs);
    page_index.header_refs = NULL;
    page_index.on = 0;
}

int gfx_page_index_begin(void)
{
    gfx_page_index_end();
    roots_init();
    unsigned nrecords = 0, nheaders = 0;
    const Heap *h;
    while (heap_record_nth(nrecords)) nrecords++;
    for (unsigned i = 0; (h = heap_nth(i)) != NULL; i++) {
        nheaders++;
        for (const Block *b = h->first; b != NULL; b = b->next) nheaders++;
    }
    page_index.header_refs = malloc((size_t)(nheaders ? nheaders : 1) * sizeof *page_index.header_refs);
    if (!page_index.header_refs) { gfx_page_index_end(); return -1; }
    unsigned k = 0;
    for (unsigned i = 0; (h = heap_nth(i)) != NULL; i++) {
        page_index.header_refs[k++] = (HeaderRef){ h, NULL };
        for (const Block *b = h->first; b != NULL; b = b->next) page_index.header_refs[k++] = (HeaderRef){ h, b };
    }
    if (lists_build(&page_index.roots, layout_nroots, root_range) || lists_build(&page_index.records, nrecords, record_range) ||
        lists_build(&page_index.runs, foreign_ndata, run_range) || lists_build(&page_index.headers, nheaders, header_range)) {
        gfx_page_index_end();
        return -1;
    }
    page_index.on = 1;
    heap_flushed_reads_begin();
    return 0;
}

void gfx_page_read(u32 phys, u8 *dst, u32 n)
{
    const Heap *h;
    const HeapRecordEntry *r;
    Scratch s = { NULL, 0 };

    phys = PHYS(phys);
    memset(dst, 0, n);
    if (phys >= RAM_BYTES) {        /* past the console's memory only the online version's wide frame blocks (native/gfx3d.h) have words */
        gfx_frame_bytes(phys, dst, n);
        return;
    }
    roots_init();
    /* the heap arenas (the records over their payloads written into the bytes first) */
    for (unsigned i = 0; (h = heap_nth(i)) != NULL; i++) {
        u32 hlo = PHYS(h->origin), hn = heap_end_pos(h);
        u32 lo = phys > hlo ? phys : hlo, hi = phys + n < hlo + hn ? phys + n : hlo + hn;
        if (lo < hi) heap_read_view(heap_place((Heap *)h, lo - hlo), dst + (lo - phys), hi - lo);
    }
    u32 page = phys >> INDEX_PAGE_SHIFT;
    if (page_index.on && n && page < INDEX_PAGES && ((phys + n - 1) >> INDEX_PAGE_SHIFT) == page) {   /* the candidates of the page, in walk order */
        const PageLists *l = &page_index.roots;
        for (u32 j = l->start[page]; j < l->start[page + 1]; j++) root_overlay(l->item[j], dst, phys, n, &s);
        l = &page_index.headers;
        for (u32 j = l->start[page]; j < l->start[page + 1]; j++) {
            const HeaderRef *ref = &page_index.header_refs[l->item[j]];
            heap_header_overlay(ref->heap, ref->block, dst, phys, n);
        }
        l = &page_index.records;
        for (u32 j = l->start[page]; j < l->start[page + 1]; j++) record_overlay(heap_record_nth(l->item[j]), dst, phys, n, &s);
        l = &page_index.runs;
        for (u32 j = l->start[page]; j < l->start[page + 1]; j++) run_overlay(&foreign_runs[foreign_data_idx[l->item[j]]], dst, phys, n);
    } else {
        for (unsigned i = 0; i < layout_nroots; i++) root_overlay(i, dst, phys, n, &s);
        for (unsigned i = 0; (h = heap_nth(i)) != NULL; i++) {
            heap_header_overlay(h, NULL, dst, phys, n);
            for (const Block *b = h->first; b != NULL; b = b->next) heap_header_overlay(h, b, dst, phys, n);
        }
        for (unsigned i = 0; (r = heap_record_nth(i)) != NULL; i++) record_overlay(r, dst, phys, n, &s);
        for (u32 k = 0; k < foreign_ndata; k++) run_overlay(&foreign_runs[foreign_data_idx[k]], dst, phys, n);
    }
    gfx_resource_bytes(phys, dst, n);
    gfx_frame_bytes(phys, dst, n);
    free(s.tmp);
}
