/*
 * nl_map.c -- the address map of the native loaders (see nl_core.h).
 */
#include "nl_core.h"
#include "native/view_pass.h"   /* view_alloc_enter / leave: the host index's memory */
#include <stdlib.h>

/* changes whenever an entry joins a map or a map is emptied (the host index below is checked again) */
static unsigned map_generation;

void nl_map_init(NlAddrMap *m)
{
    map_generation++;
    m->e = NULL;
    m->n = m->cap = 0;
}

void nl_map_free(NlAddrMap *m)
{
    free(m->e);
    nl_map_init(m);
}

static NlMapEnt *slot(NlAddrMap *m)
{
    map_generation++;
    if (m->n == m->cap) {
        int cap = m->cap ? m->cap * 2 : 16;
        NlMapEnt *e = (NlMapEnt *)realloc(m->e, (size_t)cap * sizeof *e);
        if (!e)
            return NULL;
        m->e = e;
        m->cap = cap;
    }
    return &m->e[m->n++];
}

int nl_map_add(NlAddrMap *m, u32 n64, u32 size, void *host, const char *what)
{
    NlMapEnt *e = slot(m);
    if (!e)
        return -1;
    e->n64 = n64;
    e->size = size;
    e->host = host;
    e->host_size = size;
    e->elem_n64 = e->elem_host = 0;
    e->what = what;
    return 0;
}

int nl_map_add_array(NlAddrMap *m, u32 n64, u32 elem_n64, void *host, u32 elem_host, u32 count, const char *what)
{
    NlMapEnt *e = slot(m);
    if (!e)
        return -1;
    e->n64 = n64;
    e->size = elem_n64 * count;
    e->host = host;
    e->host_size = elem_host * count;
    e->elem_n64 = elem_n64;
    e->elem_host = elem_host;
    e->what = what;
    return 0;
}

/* The console memory is below 16 MB: the low 24 bits identify an address whether it is written 0x8xxxxxxx,
 * 0xAxxxxxxx or as the 24-bit form the display lists carry. */
#define KEY(a) ((a) & 0x00FFFFFFu)

const NlMapEnt *nl_map_find_n64(const NlAddrMap *m, u32 n64)
{
    const NlMapEnt *best = NULL;
    u32 a = KEY(n64);
    for (int i = 0; i < m->n; i++) {
        const NlMapEnt *e = &m->e[i];
        u32 lo = KEY(e->n64);
        if (a >= lo && (a - lo < e->size || (e->size == 0 && a == lo)) && (!best || e->size < best->size))
            best = e;
    }
    return best;
}

/* ---- the host lookups' index (NEW, the online version) ----------------------------------------------------------------------------------------
 * nl_map_find_host answers what a scan of the entries in order does (of the entries holding the pointer, the one with the fewest host bytes, the
 * first of equals; a zero-byte entry holds only its own address) without the scan: the display lists' words ask it for every texture, model and
 * list pointer of every frame (gfx_origin_of over each loaded resource's map), a tenth of a race's whole simulation. The index of a map cuts the
 * host addresses at every entry's ends into spans, each with its answer, plus the zero-byte entries by address; a lookup is a binary search.
 * It is a cache, like the heap's record index (heap.c): who asks first decides when it is built, so its memory is the view zone's
 * (view_alloc_enter) and its statics a view region (nl_map_host_index_region), out of snapshots and the sim hash, and a restore drops it
 * (nl_map_host_index_drop). A dropped index, or one of another generation, is used again when the map still has the entries it was built
 * from (their host bytes, in order). */
#define HOST_INDEX_MAPS 256     /* the maps indexed at a time (the resource slots and the quarantine hold a few dozen) */
#define HOST_INDEX_MIN 24       /* a map of fewer entries is scanned */
typedef struct HostSpan { const u8 *lo; int entry; } HostSpan;       /* [lo, the next span's lo): entry answers (-1: none) */
typedef struct HostPoint { const u8 *at; int entry; } HostPoint;     /* a zero-byte entry */
typedef struct ListedEnt { const u8 *host; u32 host_size; } ListedEnt;
typedef struct HostIndex {
    const NlAddrMap *key;       /* the map this slot is for (host_index_slot) */
    const NlAddrMap *map;       /* the map the index was built from (NULL: none yet) */
    const NlMapEnt *entries;
    int n, nspans, npoints, cap, span_cap;
    unsigned generation;
    int dropped;
    HostSpan *spans;
    HostPoint *points;
    ListedEnt *listed;
} HostIndex;
static struct {
    HostIndex map[HOST_INDEX_MAPS];
    const NlMapEnt *painting;   /* the map whose entries order_cmp compares while an index is built (the build is not re-entrant) */
} host_index;

void nl_map_host_index_region(const void **p, size_t *n)
{
    *p = &host_index;
    *n = sizeof host_index;
}

void nl_map_host_index_drop(void)
{
    for (int i = 0; i < HOST_INDEX_MAPS; i++) host_index.map[i].dropped = 1;
}

static int addr_cmp(const void *a, const void *b)
{
    const u8 *x = *(const u8 *const *)a, *y = *(const u8 *const *)b;
    return x < y ? -1 : x > y;
}
static int point_cmp(const void *a, const void *b)
{
    const HostPoint *x = a, *y = b;
    if (x->at != y->at) return x->at < y->at ? -1 : 1;
    return x->entry - y->entry;
}
static int order_cmp(const void *a, const void *b)   /* the scan's preference: fewer host bytes, then the earlier entry */
{
    int i = *(const int *)a, j = *(const int *)b;
    const NlMapEnt *e = host_index.painting;
    if (e[i].host_size != e[j].host_size) return e[i].host_size < e[j].host_size ? -1 : 1;
    return i - j;
}
static int span_at(const HostSpan *spans, int nspans, const u8 *p)   /* the last span starting at or before p, or -1 */
{
    int lo = 0, hi = nspans;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (spans[mid].lo <= p) lo = mid + 1;
        else hi = mid;
    }
    return lo - 1;
}
/* the next span at or after k not yet answered (union-find over the spans, path halving) */
static int next_open(int *next, int k)
{
    while (next[k] != k) { next[k] = next[next[k]]; k = next[k]; }
    return k;
}

static int host_index_build(HostIndex *x, const NlAddrMap *m)
{
    int n = m->n, nb = 0, np = 0;
    view_alloc_enter();
    if (x->cap < n) {
        x->cap = n + 64;
        x->listed = realloc(x->listed, (size_t)x->cap * sizeof *x->listed);
        x->points = realloc(x->points, (size_t)x->cap * sizeof *x->points);
    }
    if (x->span_cap < 2 * n + 1) {
        x->span_cap = 2 * n + 64;
        x->spans = realloc(x->spans, (size_t)x->span_cap * sizeof *x->spans);
    }
    const u8 **ends = malloc((size_t)(2 * n + 1) * sizeof *ends);
    int *order = malloc((size_t)(n + 1) * sizeof *order);
    int *next = malloc((size_t)(2 * n + 2) * sizeof *next);
    view_alloc_leave();
    if (!x->listed || !x->points || !x->spans || !ends || !order || !next) {
        free(ends); free(order); free(next);
        x->map = NULL;
        return 0;
    }
    int npos = 0;
    for (int i = 0; i < n; i++) {
        const NlMapEnt *e = &m->e[i];
        const u8 *lo = (const u8 *)e->host;
        x->listed[i] = (ListedEnt){ lo, e->host_size };
        if (e->host_size == 0) { x->points[np++] = (HostPoint){ lo, i }; continue; }
        ends[nb++] = lo;
        ends[nb++] = lo + e->host_size;
        order[npos++] = i;
    }
    qsort(x->points, (size_t)np, sizeof *x->points, point_cmp);
    qsort(ends, (size_t)nb, sizeof *ends, addr_cmp);
    int ns = 0;
    for (int i = 0; i < nb; i++)
        if (ns == 0 || x->spans[ns - 1].lo != ends[i]) x->spans[ns++] = (HostSpan){ ends[i], -1 };
    host_index.painting = m->e;
    qsort(order, (size_t)npos, sizeof *order, order_cmp);
    for (int k = 0; k <= ns; k++) next[k] = k;
    for (int j = 0; j < npos; j++) {   /* each entry answers the spans it holds that no preferred entry answered */
        const NlMapEnt *e = &m->e[order[j]];
        const u8 *lo = (const u8 *)e->host, *hi = lo + e->host_size;
        int first = span_at(x->spans, ns, lo), last = span_at(x->spans, ns, hi);   /* lo and hi are span starts */
        for (int k = next_open(next, first); k < last; k = next_open(next, k)) {
            x->spans[k].entry = order[j];
            next[k] = k + 1;
        }
    }
    free(ends); free(order); free(next);
    x->map = m;
    x->entries = m->e;
    x->n = n;
    x->nspans = ns;
    x->npoints = np;
    return 1;
}

/* the index holds the map as it is now: the same entries over the same host bytes */
static int host_index_matches(const HostIndex *x, const NlAddrMap *m)
{
    if (x->map != m || x->entries != m->e || x->n != m->n) return 0;
    for (int i = 0; i < m->n; i++)
        if (x->listed[i].host != (const u8 *)m->e[i].host || x->listed[i].host_size != m->e[i].host_size) return 0;
    return 1;
}

/* the map's slot: open addressing on the map's address; a full table starts over (every index is built again as it is asked for) */
static HostIndex *host_index_slot(const NlAddrMap *m)
{
    unsigned h = (unsigned)(((uintptr_t)m >> 3) * 2654435761u) % HOST_INDEX_MAPS;
    for (int probe = 0; probe < HOST_INDEX_MAPS; probe++) {
        HostIndex *c = &host_index.map[(h + (unsigned)probe) % HOST_INDEX_MAPS];
        if (c->key == m) return c;
        if (c->key == NULL) {
            c->key = m;
            c->map = NULL;
            return c;
        }
    }
    for (int i = 0; i < HOST_INDEX_MAPS; i++) host_index.map[i].key = NULL, host_index.map[i].map = NULL;
    host_index.map[h].key = m;
    return &host_index.map[h];
}

static const HostIndex *host_index_of(const NlAddrMap *m)
{
    HostIndex *x = host_index_slot(m);
    if (x->map == m && x->generation == map_generation && !x->dropped) return x;
    if (!host_index_matches(x, m) && !host_index_build(x, m)) return NULL;
    x->generation = map_generation;
    x->dropped = 0;
    return x;
}

static const NlMapEnt *find_host_scan(const NlAddrMap *m, const void *host)
{
    const NlMapEnt *best = NULL;
    const u8 *p = (const u8 *)host;
    for (int i = 0; i < m->n; i++) {
        const NlMapEnt *e = &m->e[i];
        const u8 *lo = (const u8 *)e->host;
        if (p >= lo && ((size_t)(p - lo) < e->host_size || (e->host_size == 0 && p == lo)) &&
            (!best || e->host_size < best->host_size))
            best = e;
    }
    return best;
}

const NlMapEnt *nl_map_find_host(const NlAddrMap *m, const void *host)
{
    if (m->n < HOST_INDEX_MIN) return find_host_scan(m, host);
    const HostIndex *x = host_index_of(m);
    if (x == NULL) return find_host_scan(m, host);
    const u8 *p = (const u8 *)host;
    int lo = 0, hi = x->npoints;   /* a zero-byte entry at p: the first of them (it holds fewer bytes than any other) */
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (x->points[mid].at < p) lo = mid + 1;
        else hi = mid;
    }
    if (lo < x->npoints && x->points[lo].at == p) {
#ifdef NL_MAP_INDEX_CHECK
        if (&m->e[x->points[lo].entry] != find_host_scan(m, host)) abort();
#endif
        return &m->e[x->points[lo].entry];
    }
    int k = span_at(x->spans, x->nspans, p);
    const NlMapEnt *found = k >= 0 && x->spans[k].entry >= 0 ? &m->e[x->spans[k].entry] : NULL;
#ifdef NL_MAP_INDEX_CHECK   /* -DNL_MAP_INDEX_CHECK: every lookup checked against the scan (a test build) */
    if (found != find_host_scan(m, host)) abort();
#endif
    return found;
}

void *nl_map_host(const NlAddrMap *m, u32 n64)
{
    const NlMapEnt *e = nl_map_find_n64(m, n64);
    if (!e)
        return NULL;
    u32 d = KEY(n64) - KEY(e->n64);
    if (!e->elem_n64)
        return (u8 *)e->host + d;
    if (d % e->elem_n64)
        return NULL;
    return (u8 *)e->host + (size_t)(d / e->elem_n64) * e->elem_host;
}

u32 nl_map_n64(const NlAddrMap *m, const void *host)
{
    const NlMapEnt *e = nl_map_find_host(m, host);
    if (!e)
        return 0;
    size_t d = (size_t)((const u8 *)host - (const u8 *)e->host);
    if (!e->elem_n64)
        return e->n64 + (u32)d;
    if (d % e->elem_host)
        return 0;
    return e->n64 + (u32)(d / e->elem_host) * e->elem_n64;
}
