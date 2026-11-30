/*
 * rdl_mem — the memory the display-list interpreter reads.
 *
 * A frame is interpreted from pages: 4 KB pieces of big-endian game memory (command words, matrices, vertices, texels, object records) keyed by
 * their physical page. A page is taken from the source (the fill function) the first time the interpreter reads it, and kept. The bridge
 * runs one pass over the frame on the game thread with the live fill function (the pages the frame reads are copied into the store), freezes
 * the store and hands it to the build on another thread: the build reads only the copied pages, never the game's memory, and a frame costs
 * the pages it touches instead of an 8 MB copy. Addresses outside the 16 MB range and pages that were never taken read as 0.
 *
 * ROM: none (C helper)
 */
#include "rdl.h"

#include <stdlib.h>
#include <string.h>

#define RDL_MEM_PAGES (RDL_MEM_SPACE / RDL_MEM_PAGE)     /* the pages a store can take */
#define RDL_MEM_IMAGE_PAGES (RDL_MEM_SIZE / RDL_MEM_PAGE)   /* the pages of an image (rdl_mem_to_image) */

#define RDL_MEM_CHUNK_PAGES 64   /* pages are cut from chunks of this many: a frame's few hundred pages are a few allocations */

struct RdlMemory {
    uint8_t   *page[RDL_MEM_PAGES];
    uint8_t   *chunk[RDL_MEM_PAGES / RDL_MEM_CHUNK_PAGES + 1];
    uint32_t   nchunks, chunk_used;   /* pages taken from the last chunk */
    RdlPageFill fill;
    void      *user;
    void      *owned_user;      /* freed with the store (image sources) */
    int        frozen;
    uint32_t   npages;
};

typedef struct { const uint8_t *image; uint32_t size; } ImageSource;

static void fill_from_image(void *user, uint32_t phys, uint8_t *dst)
{
    const ImageSource *s = (const ImageSource *)user;
    uint32_t avail = phys < s->size ? s->size - phys : 0;
    if (avail > RDL_MEM_PAGE) avail = RDL_MEM_PAGE;
    if (avail) memcpy(dst, s->image + phys, avail);
    if (avail < RDL_MEM_PAGE) memset(dst + avail, 0, RDL_MEM_PAGE - avail);
}

RdlMemory *rdl_mem_new(RdlPageFill fill, void *user)
{
    RdlMemory *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->fill = fill;
    m->user = user;
    return m;
}

RdlMemory *rdl_mem_from_image(const uint8_t *image, uint32_t size)
{
    ImageSource *s = malloc(sizeof *s);
    RdlMemory *m = s ? rdl_mem_new(fill_from_image, s) : NULL;
    if (!m) { free(s); return NULL; }
    s->image = image;
    s->size = size;
    m->owned_user = s;
    return m;
}

void rdl_mem_free(RdlMemory *m)
{
    if (!m) return;
    for (uint32_t i = 0; i < m->nchunks; i++) free(m->chunk[i]);
    free(m->owned_user);
    free(m);
}

void rdl_mem_freeze(RdlMemory *m)
{
    m->frozen = 1;
}

uint32_t rdl_mem_pages(const RdlMemory *m)
{
    return m->npages;
}

/* the page holding physical address `phys`, taken from the source when it is new and the store is not frozen; NULL when it reads as 0 */
static const uint8_t *page_of(RdlMemory *m, uint32_t phys)
{
    uint32_t pn = phys / RDL_MEM_PAGE;
    if (pn >= RDL_MEM_PAGES) return NULL;
    if (m->page[pn]) return m->page[pn];
    if (m->frozen || !m->fill) return NULL;
    if (!m->nchunks || m->chunk_used == RDL_MEM_CHUNK_PAGES) {
        uint8_t *chunk = malloc((size_t)RDL_MEM_CHUNK_PAGES * RDL_MEM_PAGE);
        if (!chunk) return NULL;
        m->chunk[m->nchunks++] = chunk;
        m->chunk_used = 0;
    }
    uint8_t *p = m->chunk[m->nchunks - 1] + (size_t)m->chunk_used++ * RDL_MEM_PAGE;
    m->fill(m->user, pn * RDL_MEM_PAGE, p);
    m->page[pn] = p;
    m->npages++;
    return p;
}

const uint8_t *rdl_mem_page(RdlMemory *m, uint32_t addr)
{
    return page_of(m, addr & 0x00FFFFFFu);
}

void rdl_mem_touch(RdlMemory *m, uint32_t addr, uint32_t len)
{
    uint32_t a = addr & 0x00FFFFFFu;
    if (!len) return;
    if (len > RDL_MEM_SPACE) len = RDL_MEM_SPACE;
    for (uint32_t pn = a / RDL_MEM_PAGE; pn <= (a + len - 1) / RDL_MEM_PAGE && pn < RDL_MEM_PAGES; pn++)
        (void)page_of(m, pn * RDL_MEM_PAGE);
}

uint8_t rdl_mem_r8(RdlMemory *m, uint32_t addr)
{
    uint32_t a = addr & 0x00FFFFFFu;
    const uint8_t *p = page_of(m, a);
    return p ? p[a % RDL_MEM_PAGE] : 0;
}

uint16_t rdl_mem_r16(RdlMemory *m, uint32_t addr)
{
    uint32_t a = addr & 0x00FFFFFFu;
    const uint8_t *p = page_of(m, a);
    if (p && a % RDL_MEM_PAGE <= RDL_MEM_PAGE - 2) {
        p += a % RDL_MEM_PAGE;
        return (uint16_t)((p[0] << 8) | p[1]);
    }
    return (uint16_t)((rdl_mem_r8(m, a) << 8) | rdl_mem_r8(m, a + 1));
}

uint32_t rdl_mem_r32(RdlMemory *m, uint32_t addr)
{
    uint32_t a = addr & 0x00FFFFFFu;
    const uint8_t *p = page_of(m, a);
    if (p && a % RDL_MEM_PAGE <= RDL_MEM_PAGE - 4) {
        p += a % RDL_MEM_PAGE;
        return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    }
    return ((uint32_t)rdl_mem_r16(m, a) << 16) | rdl_mem_r16(m, a + 2);
}

void rdl_mem_read(RdlMemory *m, uint32_t addr, void *dst, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    uint32_t a = addr & 0x00FFFFFFu;
    while (n) {
        uint32_t in_page = RDL_MEM_PAGE - a % RDL_MEM_PAGE;
        uint32_t k = n < in_page ? n : in_page;
        const uint8_t *p = page_of(m, a);
        if (p) memcpy(d, p + a % RDL_MEM_PAGE, k);
        else memset(d, 0, k);
        d += k; a += k; n -= k;
    }
}

void rdl_mem_to_image(const RdlMemory *m, uint8_t *image)
{
    for (uint32_t i = 0; i < RDL_MEM_IMAGE_PAGES; i++) {
        if (m->page[i]) memcpy(image + (size_t)i * RDL_MEM_PAGE, m->page[i], RDL_MEM_PAGE);
        else memset(image + (size_t)i * RDL_MEM_PAGE, 0, RDL_MEM_PAGE);
    }
}
