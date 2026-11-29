/*
 * rb_snapshot.c -- save and restore of the whole simulation state of a fiber-mode program (rb_snapshot.h).
 */
#include "rb_snapshot.h"
#include "gcb.h"
#include "native/platform.h"
#include "native/program_heap.h"
#include "native/view_pass.h"

#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

typedef struct Range { uint8_t *p; size_t n; } Range;

#define MAX_RANGES 4096
#define MAX_VIEW_REGIONS 256
#define MAX_STACKS 64
#define MAX_VIEW_STATE_REGIONS 4096

/* this module's record: outside the zones and the data sections (mmap), so a restore never rewrites it */
typedef struct SnapshotLayout {
    int ready;
    Range statics[MAX_RANGES];              /* the data sections less the view regions and this record's pointer */
    int nstatics;
    size_t statics_bytes, view_bytes;
    Range scratch[MAX_RANGES];              /* the zone pieces of a size count or a hash */
    Range hashed[MAX_RANGES];               /* the pieces a hash covers (hashed_ranges) */
    uint64_t (*pages)[2];                   /* machine_sim_page_hashes' buffer (debugging), made on first use */
} SnapshotLayout;
static SnapshotLayout *layout;              /* set once by machine_snapshot_setup, constant afterwards */

struct MachineSnapshot {
    Range ranges[MAX_RANGES];               /* where each piece goes back to */
    int nranges;
    uint8_t *data;
    size_t bytes, cap;
    long field;
};

static void *map_bytes(size_t n)
{
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) { perror("rb_snapshot: mmap"); abort(); }
    return p;
}

static int range_cmp(const void *a, const void *b)
{
    const Range *x = a, *y = b;
    return x->p < y->p ? -1 : x->p > y->p;
}

/* [lo, hi) less the sorted, non-overlapping holes, appended to out */
static int subtract(uint8_t *lo, uint8_t *hi, const Range *holes, int nholes, Range *out, int n, int max)
{
    uint8_t *at = lo;
    for (int i = 0; i < nholes && at < hi; i++) {
        uint8_t *hs = holes[i].p, *he = holes[i].p + holes[i].n;
        if (he <= at || hs >= hi) continue;
        if (hs > at) { if (n >= max) abort(); out[n++] = (Range){ at, (size_t)(hs - at) }; }
        if (he > at) at = he;
    }
    if (at < hi) { if (n >= max) abort(); out[n++] = (Range){ at, (size_t)(hi - at) }; }
    return n;
}

/* the writable data sections of the program image: zero-fill and regular sections of writable segments, but not __DATA_CONST, the
 * symbol pointers or __const */
static int data_sections(Range *out, int max)
{
    const struct mach_header_64 *mh = (const struct mach_header_64 *)_dyld_get_image_header(0);
    intptr_t slide = _dyld_get_image_vmaddr_slide(0);
    const uint8_t *cmd = (const uint8_t *)(mh + 1);
    int n = 0;
    for (uint32_t c = 0; c < mh->ncmds; c++) {
        const struct load_command *lc = (const struct load_command *)cmd;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            if ((seg->initprot & VM_PROT_WRITE) && strncmp(seg->segname, "__DATA_CONST", 16) != 0) {
                const struct section_64 *sec = (const struct section_64 *)(seg + 1);
                for (uint32_t k = 0; k < seg->nsects; k++) {
                    uint32_t type = sec[k].flags & SECTION_TYPE;
                    if (type != S_REGULAR && type != S_ZEROFILL && type != S_GB_ZEROFILL) continue;
                    if (strncmp(sec[k].sectname, "__const", 16) == 0) continue;
                    if (sec[k].size == 0) continue;
                    if (n >= max) abort();
                    out[n++] = (Range){ (uint8_t *)(uintptr_t)(sec[k].addr + slide), (size_t)sec[k].size };
                }
            }
        }
        cmd += lc->cmdsize;
    }
    qsort(out, (size_t)n, sizeof *out, range_cmp);
    return n;
}

void machine_snapshot_setup(void)
{
    if (layout) return;
    SnapshotLayout *l = map_bytes(sizeof *l);
    Range sections[64];
    int nsec = data_sections(sections, 64);
    GcbRegion views[MAX_VIEW_REGIONS];
    int nview = gcb_view_regions(views, MAX_VIEW_REGIONS);
    if (nview > MAX_VIEW_REGIONS) { fprintf(stderr, "rb_snapshot: %d view regions\n", nview); abort(); }
    Range holes[MAX_VIEW_REGIONS + 2];
    int nholes = 0;
    for (int i = 0; i < nview; i++) { holes[nholes++] = (Range){ (uint8_t *)views[i].p, views[i].n }; l->view_bytes += views[i].n; }
    holes[nholes++] = (Range){ (uint8_t *)&layout, sizeof layout };
    const void *host; size_t host_n;
    kernel_host_region(&host, &host_n);   /* the host's saved context: its stack pointer differs with the host's call depth */
    if (host_n) holes[nholes++] = (Range){ (uint8_t *)host, host_n };
    qsort(holes, (size_t)nholes, sizeof *holes, range_cmp);
    for (int i = 0; i < nsec; i++)
        l->nstatics = subtract(sections[i].p, sections[i].p + sections[i].n, holes, nholes, l->statics, l->nstatics, MAX_RANGES);
    for (int i = 0; i < l->nstatics; i++) l->statics_bytes += l->statics[i].n;
    l->ready = 1;
    layout = l;
}

/* the sim zone's pieces: [base, top) less the dead part of each fiber stack, or (whole_stacks) less every fiber stack */
static int zone_ranges(Range *out, int n, int max, int whole_stacks, size_t *used, size_t *dead)
{
    ProgramZoneInfo z;
    program_heap_zone_info(PROGRAM_ZONE_SIM, &z);
    KernelStackRange stacks[MAX_STACKS];
    int ns = kernel_fiber_stacks(stacks, MAX_STACKS);
    if (ns > MAX_STACKS) abort();
    Range holes[MAX_STACKS];
    for (int i = 0; i < ns; i++) {
        uint8_t *base = (uint8_t *)stacks[i].base, *low = (uint8_t *)stacks[i].low, *high = (uint8_t *)stacks[i].high;
        holes[i] = (Range){ base, (size_t)((whole_stacks ? high : low) - base) };
        if (used) *used += (size_t)(high - low);
        if (dead) *dead += (size_t)(low - base);
    }
    qsort(holes, (size_t)ns, sizeof *holes, range_cmp);
    return subtract(z.base, z.top, holes, ns, out, n, max);
}

MachineSnapshot *machine_snapshot_new(void)
{
    MachineSnapshot *s = map_bytes(sizeof *s);
    s->field = -1;
    return s;
}

void machine_snapshot_free(MachineSnapshot *s)
{
    if (!s) return;
    if (s->data) munmap(s->data, s->cap);
    munmap(s, sizeof *s);
}

void machine_snapshot_save(MachineSnapshot *s)
{
    if (!layout) machine_snapshot_setup();
    memcpy(s->ranges, layout->statics, (size_t)layout->nstatics * sizeof *s->ranges);
    s->nranges = zone_ranges(s->ranges, layout->nstatics, MAX_RANGES, 0, NULL, NULL);
    size_t total = 0;
    for (int i = 0; i < s->nranges; i++) total += s->ranges[i].n;
    if (total > s->cap) {
        if (s->data) munmap(s->data, s->cap);
        s->cap = total + total / 8;
        s->data = map_bytes(s->cap);
    }
    uint8_t *at = s->data;
    for (int i = 0; i < s->nranges; i++) { memcpy(at, s->ranges[i].p, s->ranges[i].n); at += s->ranges[i].n; }
    s->bytes = total;
}

void machine_snapshot_restore(const MachineSnapshot *s)
{
    ProgramZoneInfo before, after;
    program_heap_zone_info(PROGRAM_ZONE_SIM, &before);
    const uint8_t *at = s->data;
    for (int i = 0; i < s->nranges; i++) { memcpy(s->ranges[i].p, at, s->ranges[i].n); at += s->ranges[i].n; }
    program_heap_zone_info(PROGRAM_ZONE_SIM, &after);
    if (before.top > after.top) memset(after.top, 0, (size_t)(before.top - after.top));   /* above the top every byte is zero */
    heap_record_index_drop();   /* the heap's record index is a cache outside the snapshot (native/view_pass.h) */
}

size_t machine_snapshot_bytes(const MachineSnapshot *s) { return s->bytes; }
long machine_snapshot_field(const MachineSnapshot *s) { return s->field; }
void machine_snapshot_set_field(MachineSnapshot *s, long field) { s->field = field; }

void machine_sim_sizes(MachineSimSizes *out)
{
    if (!layout) machine_snapshot_setup();
    memset(out, 0, sizeof *out);
    out->statics = layout->statics_bytes;
    out->view_statics = layout->view_bytes;
    int n = zone_ranges(layout->scratch, 0, MAX_RANGES, 0, &out->stacks_used, &out->stacks_dead);
    for (int i = 0; i < n; i++) out->zone += layout->scratch[i].n;
    out->zone -= out->stacks_used;                 /* the zone figure is the heap without the stacks */
    ProgramZoneInfo v;
    program_heap_zone_info(PROGRAM_ZONE_VIEW, &v);
    out->view_zone = (size_t)(v.top - v.base);
}

/* four independent multiply-xor lanes over 64-bit words, the tail bytes folded in last */
typedef struct { uint64_t h[4]; uint64_t len; } Hasher;
static void hash_bytes(Hasher *x, const uint8_t *p, size_t n)
{
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        uint64_t w[4];
        memcpy(w, p + i, 32);
        for (int k = 0; k < 4; k++) { x->h[k] ^= w[k]; x->h[k] *= 0x100000001B3ull; x->h[k] ^= x->h[k] >> 29; }
    }
    for (; i < n; i++) { x->h[0] ^= p[i]; x->h[0] *= 0x100000001B3ull; }
    x->len += n;
}

/* the hashed pieces: the statics and the sim zone (less every fiber stack), less the state of this machine's views (gcb_view_state_regions),
 * into layout->hashed */
static int hashed_ranges(void)
{
    static GcbRegion view_state[MAX_VIEW_STATE_REGIONS];
    static Range holes[MAX_VIEW_STATE_REGIONS];
    Range *pieces = layout->scratch;
    int n = 0;
    for (int i = 0; i < layout->nstatics; i++) pieces[n++] = layout->statics[i];
    n = zone_ranges(pieces, n, MAX_RANGES, 1, NULL, NULL);
    int nv = gcb_view_state_regions(view_state, MAX_VIEW_STATE_REGIONS);
    if (nv > MAX_VIEW_STATE_REGIONS) { fprintf(stderr, "rb_snapshot: %d view state regions\n", nv); abort(); }
    for (int i = 0; i < nv; i++) holes[i] = (Range){ (uint8_t *)view_state[i].p, view_state[i].n };
    qsort(holes, (size_t)nv, sizeof *holes, range_cmp);
    int m = 0;
    for (int i = 0; i < nv; i++) {   /* merged, so subtract sees sorted non-overlapping holes */
        if (m > 0 && holes[i].p <= holes[m - 1].p + holes[m - 1].n) {
            uint8_t *end = holes[i].p + holes[i].n;
            if (end > holes[m - 1].p + holes[m - 1].n) holes[m - 1].n = (size_t)(end - holes[m - 1].p);
        } else holes[m++] = holes[i];
    }
    int k = 0;
    for (int i = 0; i < n; i++) k = subtract(pieces[i].p, pieces[i].p + pieces[i].n, holes, m, layout->hashed, k, MAX_RANGES);
    return k;
}

uint64_t machine_sim_hash(void)
{
    if (!layout) machine_snapshot_setup();
    int n = hashed_ranges();
    Hasher x = { { 0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull, 0x27D4EB2F165667C5ull }, 0 };
    for (int i = 0; i < n; i++) hash_bytes(&x, layout->hashed[i].p, layout->hashed[i].n);
    uint64_t r = 0;
    for (int k = 0; k < 4; k++) { r ^= x.h[k]; r *= 0xFF51AFD7ED558CCDull; r ^= r >> 33; }
    return r ^ x.len;
}

/* the first `max` runs of bytes that differ between two snapshots of the same layout, reported as unslid image addresses (statics:
 * look them up with nm -n) or zone offsets; returns the differing byte count */
size_t machine_snapshot_diff(const MachineSnapshot *a, const MachineSnapshot *b, int max)
{
    intptr_t slide = _dyld_get_image_vmaddr_slide(0);
    ProgramZoneInfo z;
    program_heap_zone_info(PROGRAM_ZONE_SIM, &z);
    size_t diff = 0, off = 0;
    int reported = 0;
    int n = a->nranges < b->nranges ? a->nranges : b->nranges;
    if (a->nranges != b->nranges) fprintf(stderr, "DIFF the layouts differ: %d and %d ranges\n", a->nranges, b->nranges);
    for (int i = 0; i < n; i++) {
        if (a->ranges[i].p != b->ranges[i].p || a->ranges[i].n != b->ranges[i].n) {
            fprintf(stderr, "DIFF range %d differs in place or size\n", i);
            return (size_t)-1;
        }
        const uint8_t *x = a->data + off, *y = b->data + off;
        for (size_t k = 0; k < a->ranges[i].n; k++) {
            if (x[k] == y[k]) continue;
            size_t run = 1;
            while (k + run < a->ranges[i].n && x[k + run] != y[k + run]) run++;
            diff += run;
            if (reported < max) {
                uint8_t *at = a->ranges[i].p + k;
                if (at >= z.base && at < z.limit) fprintf(stderr, "DIFF zone+0x%lx len %zu\n", (unsigned long)(at - z.base), run);
                else fprintf(stderr, "DIFF image 0x%lx len %zu\n", (unsigned long)((uintptr_t)at - (uintptr_t)slide), run);
                reported++;
            }
            k += run - 1;
        }
        off += a->ranges[i].n;
    }
    return diff;
}

/* ---- the bridge's snapshot callbacks (gcb.h GcbSnapshotOps) over a ring of machine snapshots ---- */
typedef struct SnapshotRing {
    int depth;
    MachineSnapshot *start;
    MachineSnapshot **ring;                 /* the state after tick t at t % depth */
} SnapshotRing;

static void ring_save(void *user, long tick)
{
    SnapshotRing *r = user;
    MachineSnapshot *s = tick < 0 ? r->start : r->ring[tick % r->depth];
    machine_snapshot_save(s);
    machine_snapshot_set_field(s, tick);
}

static int ring_restore(void *user, long tick)
{
    SnapshotRing *r = user;
    MachineSnapshot *s = tick < 0 ? r->start : r->ring[tick % r->depth];
    if (machine_snapshot_field(s) != tick) return -1;    /* overwritten: deeper than the ring */
    machine_snapshot_restore(s);
    return 0;
}

static uint64_t ring_hash(void *user) { (void)user; return machine_sim_hash(); }

void machine_snapshot_ring_ops(GcbSnapshotOps *ops, int depth)
{
    SnapshotRing *r = map_bytes(sizeof *r);
    r->depth = depth;
    r->start = machine_snapshot_new();
    r->ring = map_bytes((size_t)depth * sizeof *r->ring);
    for (int i = 0; i < depth; i++) r->ring[i] = machine_snapshot_new();
    ops->user = r;
    ops->save = ring_save;
    ops->restore = ring_restore;
    ops->hash = ring_hash;
}

/* debugging: the bytes the sim hash covers, written to `path` as records "address (8 bytes), length (8 bytes), bytes": two processes'
 * dumps compared show the state that depends on the process (addresses of host memory) */
int machine_sim_dump(const char *path)
{
    if (!layout) machine_snapshot_setup();
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int n = hashed_ranges();
    for (int i = 0; i < n; i++) {
        const Range *piece = &layout->hashed[i];
        uint64_t head[2] = { (uint64_t)(uintptr_t)piece->p, (uint64_t)piece->n };
        fwrite(head, sizeof head, 1, f);
        fwrite(piece->p, 1, piece->n, f);
    }
    fclose(f);
    return 0;
}

/* debugging: the hash of each 4 KB page of the bytes the sim hash covers, after `tick`, written to `f` as "tick, count, then count
 * (page address, hash) pairs" (net_game NET_GAME_PAGE_LOG): two peers' files compared name the pages where they first differ */
void machine_sim_page_hashes(FILE *f, long tick)
{
    if (!layout) machine_snapshot_setup();
    int n = hashed_ranges();
    if (!layout->pages) layout->pages = map_bytes((size_t)(1u << 16) * sizeof *layout->pages);   /* outside the statics the hash covers */
    uint64_t (*pages)[2] = layout->pages;
    uint64_t count = 0;
    for (int i = 0; i < n; i++) {
        const uint8_t *p = layout->hashed[i].p, *end = p + layout->hashed[i].n;
        while (p < end && count < (1u << 16)) {
            const uint8_t *page_end = (const uint8_t *)(((uintptr_t)p | 4095u) + 1);
            if (page_end > end) page_end = end;
            Hasher x = { { 0x9E3779B97F4A7C15ull, 0, 0, 0 }, 0 };
            hash_bytes(&x, p, (size_t)(page_end - p));
            uint64_t page = (uint64_t)((uintptr_t)p & ~(uintptr_t)4095u);
            if (count > 0 && pages[count - 1][0] == page) pages[count - 1][1] = pages[count - 1][1] * 31u + x.h[0];
            else { pages[count][0] = page; pages[count][1] = x.h[0]; count++; }
            p = page_end;
        }
    }
    int64_t head[2] = { tick, (int64_t)count };
    fwrite(head, sizeof head, 1, f);
    fwrite(pages, sizeof *pages, count, f);
    fflush(f);
}
