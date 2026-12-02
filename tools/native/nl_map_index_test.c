/* tools/native/nl_map_index_test.c -- nl_map_find_host's index (game/native/loaders/nl_map.c) answers what the scan of the entries in order
 * answers: random maps of nested, overlapping, equal and zero-byte entries, every host address around every entry's ends, after entries
 * join a map, after a restore drops the index, and with more maps than the index keeps (core_tests.sh). */
#include "native/loaders/nl_core.h"
#include "native/view_pass.h"
#include <stdio.h>
#include <stdlib.h>

void view_alloc_enter(void) {}
void view_alloc_leave(void) {}

/* the scan nl_map_find_host replaced: the entry with the fewest host bytes that holds p, the first of equals; a zero-byte entry holds its own address */
static const NlMapEnt *scan(const NlAddrMap *m, const void *host)
{
    const NlMapEnt *best = NULL;
    const u8 *p = (const u8 *)host;
    for (int i = 0; i < m->n; i++) {
        const NlMapEnt *e = &m->e[i];
        const u8 *lo = (const u8 *)e->host;
        if (p >= lo && ((size_t)(p - lo) < e->host_size || (e->host_size == 0 && p == lo)) && (!best || e->host_size < best->host_size))
            best = e;
    }
    return best;
}

static u8 arena[1 << 16];
static unsigned seed = 12345;
static unsigned rnd(unsigned n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }

static int check(const NlAddrMap *m, const char *what)
{
    int bad = 0;
    for (int i = 0; i < m->n && bad < 5; i++) {
        const u8 *lo = (const u8 *)m->e[i].host;
        for (long d = -2; d <= (long)m->e[i].host_size + 2; d += (d < 2 || d > (long)m->e[i].host_size - 2) ? 1 : 7) {
            const u8 *p = lo + d;
            if (p < arena || p >= arena + sizeof arena) continue;
            const NlMapEnt *want = scan(m, p), *got = nl_map_find_host(m, p);
            if (want != got) {
                fprintf(stderr, "%s: entry %d %+ld: index %ld, scan %ld\n", what, i, d, got ? (long)(got - m->e) : -1L, want ? (long)(want - m->e) : -1L);
                bad++;
            }
        }
    }
    return bad;
}

static void add_random(NlAddrMap *m, int k)
{
    for (int j = 0; j < k; j++) {
        u32 size = rnd(4) == 0 ? 0 : 1 + rnd(rnd(3) == 0 ? 4000 : 64);
        u32 at = rnd(sizeof arena - 4096);
        if (m->n && rnd(4) == 0) at = (u32)((const u8 *)m->e[rnd((unsigned)m->n)].host - arena);   /* the same start as another entry */
        nl_map_add(m, 0x80100000u + at, size, arena + at, "test");
    }
}

int main(void)
{
    int bad = 0;
    enum { MAPS = 300 };   /* more than the index keeps at a time (its table starts over) */
    static NlAddrMap maps[MAPS];
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < MAPS; i++) {
            nl_map_init(&maps[i]);
            add_random(&maps[i], 1 + rnd(round == 0 ? 40 : 300));
        }
        for (int i = 0; i < MAPS; i++) bad += check(&maps[i], "built");
        for (int i = 0; i < MAPS; i += 7) add_random(&maps[i], 1 + rnd(20));   /* entries join */
        for (int i = 0; i < MAPS; i++) bad += check(&maps[i], "grown");
        nl_map_host_index_drop();   /* a restore: the maps as they are are still the ones indexed */
        for (int i = 0; i < MAPS; i++) bad += check(&maps[i], "dropped");
        for (int i = 0; i < MAPS; i++) nl_map_free(&maps[i]);
    }
    printf("nl_map_index_test: %s\n", bad ? "FAILED" : "ok");
    return bad != 0;
}
