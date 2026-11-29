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
 * writes them there) over any root that lies in the heap region, as the serializer's header objects claim their bytes over the roots */
static void heap_headers(u8 *dst, u32 phys, u32 n)
{
    const Heap *h;
    u8 tmp[64];
    for (unsigned i = 0; (h = heap_nth(i)) != NULL; i++) {
        u32 hlo = PHYS(h->origin), hn = heap_end_pos(h), hb = layout_structs[SID_Heap].n64_size < sizeof tmp ? layout_structs[SID_Heap].n64_size : (u32)sizeof tmp;
        if (hlo >= phys + n || hlo + hn <= phys) continue;
        if (hb <= hn) { heap_read_view(heap_place((Heap *)h, 0), tmp, hb); overlay_bytes(dst, phys, n, tmp, hlo, hb); }
        for (const Block *b = h->first; b != NULL; b = b->next) {
            if (hlo + b->pos >= phys + n || hlo + b->pos + HEAP_HEADER_BYTES <= phys || b->pos + HEAP_HEADER_BYTES > hn) continue;
            heap_read_view(heap_place((Heap *)h, b->pos), tmp, HEAP_HEADER_BYTES);
            overlay_bytes(dst, phys, n, tmp, hlo + b->pos, HEAP_HEADER_BYTES);
        }
    }
}

void gfx_page_read(u32 phys, u8 *dst, u32 n)
{
    const Heap *h;
    const HeapRecordEntry *r;
    u8 *tmp = NULL;
    size_t tmp_size = 0;

    phys = PHYS(phys);
    memset(dst, 0, n);
    roots_init();
    /* the heap arenas (the records over their payloads written into the bytes first) */
    for (unsigned i = 0; (h = heap_nth(i)) != NULL; i++) {
        u32 hlo = PHYS(h->origin), hn = heap_end_pos(h);
        u32 lo = phys > hlo ? phys : hlo, hi = phys + n < hlo + hn ? phys + n : hlo + hn;
        if (lo < hi) heap_read_view(heap_place((Heap *)h, lo - hlo), dst + (lo - phys), hi - lo);
    }
    /* the roots */
    for (unsigned i = 0; i < layout_nroots; i++) {
        const LayoutRoot *rt = &layout_roots[i];
        u32 base = PHYS(rt->n64_base), end = PHYS(roots_end(i));
        u32 w = rt->sid >= 0 ? layout_structs[rt->sid].n64_size : rt->width;
        if (end <= phys || base >= phys + n || !rt->n64_stride) continue;
        if (raw_run(rt)) {                                  /* an untyped run: its bytes outside the heap arenas */
            raw_outside_heaps(dst, phys, (const u8 *)rt->ptr, base, base > phys ? base : phys, end < phys + n ? end : phys + n);
            continue;
        }
        u32 span = rt->sid >= 0 && layout_structs[rt->sid].span > w ? layout_structs[rt->sid].span : w;   /* the encoder writes every member, up to the span */
        if (tmp_size < span + 8) { tmp_size = span + 8; tmp = realloc(tmp, tmp_size); }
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
    heap_headers(dst, phys, n);
    /* the records over payloads (they hold their bytes over a root of an overlay's statics) */
    for (unsigned i = 0; (r = heap_record_nth(i)) != NULL; i++) {
        u32 rlo = PHYS(r->heap->origin + r->pos), rn = r->count > 1 ? r->count * r->stride : (r->bytes ? r->bytes : layout_structs[r->sid].n64_size);
        if (rlo >= phys + n || rlo + rn <= phys) continue;
        if (tmp_size < rn + 8) { tmp_size = rn + 8; tmp = realloc(tmp, tmp_size); }
        memset(tmp, 0, rn);
        heap_read_view(heap_place(r->heap, r->pos), tmp, rn);
        overlay_bytes(dst, phys, n, tmp, rlo, rn);
    }
    /* the plain byte runs of the loaders and the thunks */
    for (u32 k = 0; k < foreign_ndata; k++) {
        const ForeignRun *f = &foreign_runs[foreign_data_idx[k]];
        if (f->elem_n64 || !f->host_size) continue;
        overlay_bytes(dst, phys, n, f->host, PHYS(f->n64), f->size < f->host_size ? f->size : f->host_size);
    }
    gfx_resource_bytes(phys, dst, n);
    gfx_frame_bytes(phys, dst, n);
    free(tmp);
}
