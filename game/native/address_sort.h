/*
 * address_sort.h -- a sort of records by an address they hold (NEW, the online version: a host-side helper, no game state).
 *
 * The host's indexes of the state (the heap's records by host address, the sim hash's holes) are sorted again whenever what they index changes,
 * which in an online match is about every field. The C library's qsort compares through a function pointer; this sorts by the address's bytes
 * (least significant first, a byte a pass, skipping the bytes every key shares), in a time linear in the count. The order of equal addresses is
 * kept (a stable sort).
 */
#ifndef NATIVE_ADDRESS_SORT_H
#define NATIVE_ADDRESS_SORT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* n records of `size` bytes at base, each with a uintptr_t at key_offset, into address order. scratch: n * size bytes. */
static inline void address_sort(void *base, size_t n, size_t size, size_t key_offset, void *scratch)
{
    unsigned char *from = (unsigned char *)base, *to = (unsigned char *)scratch;
    uintptr_t lo = UINTPTR_MAX, hi = 0;
    size_t i;

    if (n < 2) return;
    for (i = 0; i < n; i++) {
        uintptr_t k;
        memcpy(&k, from + i * size + key_offset, sizeof k);
        if (k < lo) lo = k;
        if (k > hi) hi = k;
    }
    for (unsigned shift = 0; shift < 8 * sizeof(uintptr_t) && ((hi - lo) >> shift) != 0; shift += 8) {
        size_t count[256] = { 0 }, at = 0;
        for (i = 0; i < n; i++) {
            uintptr_t k;
            memcpy(&k, from + i * size + key_offset, sizeof k);
            count[((k - lo) >> shift) & 0xFF]++;
        }
        for (unsigned d = 0; d < 256; d++) { size_t c = count[d]; count[d] = at; at += c; }
        for (i = 0; i < n; i++) {
            uintptr_t k;
            memcpy(&k, from + i * size + key_offset, sizeof k);
            memcpy(to + count[((k - lo) >> shift) & 0xFF]++ * size, from + i * size, size);
        }
        unsigned char *t = from; from = to; to = t;
    }
    if (from != (unsigned char *)base) memcpy(base, from, n * size);
}

#endif
