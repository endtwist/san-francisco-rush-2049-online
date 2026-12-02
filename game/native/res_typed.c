/*
 * res_typed.c -- the typed loader objects of an OBJS resource slot (res_typed.h).
 */
#include <stdlib.h>
#include <string.h>
#include "native/res_typed.h"
#include "native/res.h"
#include "native/array_bounds.h"
#include "native/heap.h"
#include "native/gfx3d.h"
#include "native/pak_image.h"
#include "native/ghost.h"
#include "native/gbi.h"
#include "native/kernel_view.h"

#define TYPED_SLOTS 64      /* the resource slot table */
#define TYPED_HOSTS 8
#define MODEL_N64 88u
#define TEX_N64 36u
#define PAL_N64 24u

typedef struct TypedSlot {
    NlRes *res;
    u8 *bytes;                      /* a byte resource (res_bytes_attach): the block's bytes */
    u8 *block;                /* the heap payload the objects were made from (its first byte) */
    u32 size;                       /* bytes of the file */
    void *host[TYPED_HOSTS];        /* the registrations to undo */
    int nhost;
} TypedSlot;

static TypedSlot typed[TYPED_SLOTS];
void (*res_typed_map_hook)(u32 origin, u32 size, void *host, u32 host_size, u32 elem_n64, u32 elem_host, const char *what);
void (*res_typed_unmap_hook)(const void *host);
static int hook_added;

/* The loader objects of a dropped slot are not freed at once: scene node records, scene arrays and the callers' typed pointers made from them (the textures a node points at) may still
 * hold host pointers into them until the game has replaced those nodes. The oldest of the last QUARANTINE dropped resources is freed when a new one is dropped. */
#define QUARANTINE 128
static NlRes *quarantine[QUARANTINE];
static int quarantine_head;

static void quarantine_put(NlRes *res)
{
    if (res == NULL) {
        return;
    }
    nl_res_free(quarantine[quarantine_head]);
    quarantine[quarantine_head] = res;
    quarantine_head = (quarantine_head + 1) % QUARANTINE;
}

static void reg(TypedSlot *t, u32 n64, u32 size, void *host, u32 host_size, u32 elem_n64, u32 elem_host, const char *what)
{
    if (host == NULL || size == 0 || n64 == 0 || t->nhost == TYPED_HOSTS) {
        return;
    }
    if (res_typed_map_hook != NULL)
        res_typed_map_hook(n64, size, host, host_size, elem_n64, elem_host, what);
    t->host[t->nhost++] = host;
}

void res_typed_drop(int slot)
{
    TypedSlot *t;
    int i;

    if (slot < 0 || slot >= TYPED_SLOTS) {
        return;
    }
    t = &typed[slot];
    if (t->res != NULL) {
        /* the tables of the slot name the loader's arrays; until the slot is fixed up again they name the bytes of the block (the address words the original left there) */
        const NlObjs *o = nl_res_objs(t->res);
        u32 models = nl_res_n64(t->res, o->models);
        u32 textures = nl_res_n64(t->res, o->textures);
        u32 palettes = nl_res_n64(t->res, o->palettes);
        int own_models = model_tabs[slot].ptr == o->models;
        int own_textures = texture_tabs[slot].first == o->textures;
        int own_palettes = palette_tabs[slot].pal == o->palettes;

        u8 *block = t->block;
        u32 origin = block != NULL ? heap_payload_origin(block) : 0;

        for (i = 0; i < t->nhost; i++) {
            if (res_typed_unmap_hook != NULL)
                res_typed_unmap_hook(t->host[i]);
        }
        /* the place in the block's bytes each table word names (its chunk's offset in the block) */
        if (own_models) {
            model_tabs[slot].ptr = block != NULL ? (NlModel *)(block + (models - origin)) : NULL;
        }
        if (own_textures) {
            texture_tabs[slot].first = block != NULL ? (NlTexture *)(block + (textures - origin)) : NULL;
        }
        if (own_palettes) {
            palette_tabs[slot].pal = block != NULL ? (NlPalette *)(block + (palettes - origin)) : NULL;
        }
    }
    quarantine_put(t->res);
    memset(t, 0, sizeof *t);
}

/* the payload [place, place + size) of a heap block is freed or loaded again: the slots made from bytes inside it go (the heap's free hook) */
static int overlaps(const u8 *a, u32 an, const u8 *b, u32 bn)
{
    return (uintptr_t)a < (uintptr_t)b + bn && (uintptr_t)b < (uintptr_t)a + an;
}

static void forget_range(void *place, u32 size)
{
    int i;

    for (i = 0; i < TYPED_SLOTS; i++) {
        TypedSlot *t = &typed[i];

        if ((t->res != NULL || t->bytes != NULL) && t->block != NULL && overlaps(t->block, t->size, (const u8 *)place, size)) {
            res_typed_drop(i);
        }
    }
}

void res_typed_forget(const void *block, u32 size)
{
    if (block != NULL) {
        forget_range(heap_arena_place(block), size);
    }
}

void res_typed_reset(void)
{
    int i;

    for (i = 0; i < TYPED_SLOTS; i++) {
        res_typed_drop(i);
    }
}

const NlObjs *res_typed_attach(int slot, int res_id, int method, void *block, u32 cap, u32 flags, int mirror, int first)
{
    u32 base = block != NULL ? heap_payload_origin(block) : 0;   /* the loader relocates the resource's words to the original's address of the block */
    TypedSlot *t;
    NlLoadParams p;
    NlRes *res;
    const NlObjs *o;
    const char *err = NULL;
    unsigned char *file;
    int n;

    if (slot < 0 || slot >= TYPED_SLOTS) {
        return NULL;
    }
    res_typed_drop(slot);
    if (block != NULL)
        forget_range(heap_arena_place(block), cap);
    if (block == NULL || nl_format_of_id(res_id) != NL_FMT_OBJS || cap == 0) {
        return NULL;
    }
    file = (unsigned char *)malloc(cap);
    if (file == NULL) {
        return NULL;
    }
    n = res_decode(res_id, method, file, cap);
    if (n <= 0) {
        free(file);
        return NULL;
    }
    p.base = base;
    p.flags = flags;
    p.mirror = mirror;
    p.first = first;
    res = nl_res_load(res_id, file, (size_t)n, &p, &err);
    free(file);
    if (res == NULL) {
        pp_fault("res_typed_attach: the resource does not load", (u32)res_id);
    }
    o = nl_res_objs(res);
    t = &typed[slot];
    t->res = res;
    t->block = heap_arena_place(block);
    t->size = (u32)n;
    reg(t, nl_res_n64(res, o->models), (u32)o->nmodels * MODEL_N64, o->models, (u32)o->nmodels * (u32)sizeof(NlModel), MODEL_N64, (u32)sizeof(NlModel), "map");
    reg(t, nl_res_n64(res, o->textures), (u32)o->ntextures * TEX_N64, o->textures, (u32)o->ntextures * (u32)sizeof(NlTexture), TEX_N64, (u32)sizeof(NlTexture), "map");
    reg(t, nl_res_n64(res, o->palettes), (u32)o->npalettes * PAL_N64, o->palettes, (u32)o->npalettes * (u32)sizeof(NlPalette), PAL_N64, (u32)sizeof(NlPalette), "map");
    /* the texels and colours: the bytes the game draws into (AnimateTrackMap rasterises the track into its texture) and the display lists load. NlTexture.image and
     * NlPalette.colors point into this chunk, so the chunk is the one home of these bytes: an address of the image chunk reads and writes the chunk (a
     * byte-holding entry, not "map"), the copy of the block holds them no longer */
    reg(t, nl_res_n64(res, o->imag), o->imag_size, o->imag, o->imag_size, 0, 0, "image chunk");
    reg(t, nl_res_n64(res, o->txld), o->txld_size, o->txld, o->txld_size, 0, 0, "map");
    reg(t, nl_res_n64(res, o->objs), o->objs_size, o->objs, o->objs_size, 0, 0, "map");
    if (!hook_added) {
        heap_free_hook_add(forget_range);
        hook_added = 1;
    }
    return o;
}

int res_is_bytes(int res_id)
{
    return (res_id >= RES_LANG_FIRST && res_id < RES_LANG_FIRST + RES_LANGS) || (res_id >= RES_SOUND_GROUPS && res_id <= RES_SAMPLE_RECORDS) || (res_id >= RES_SONG_FIRST && res_id < RES_SONG_FIRST + RES_SONGS);
}

const u8 *res_bytes_attach(int slot, int res_id, int method, void *block, u32 cap)
{
    TypedSlot *t;

    (void)method;
    if (slot < 0 || slot >= TYPED_SLOTS) {
        return NULL;
    }
    res_typed_drop(slot);
    if (block != NULL)
        forget_range(heap_arena_place(block), cap);
    if (block == NULL || !res_is_bytes(res_id) || cap == 0) {
        return NULL;
    }
    /* res_load decoded the file into the block: the payload's bytes in the arena are the file's bytes in their on-disk (big-endian) order, the one home
     * the sound code and the language parse read and write */
    t = &typed[slot];
    t->bytes = heap_arena_place(block);
    t->block = t->bytes;
    t->size = cap;
    if (!hook_added) {
        heap_free_hook_add(forget_range);
        hook_added = 1;
    }
    return t->bytes;
}

const u8 *res_bytes_adopt(int slot, void *block, const u8 *bytes, u32 size)
{
    TypedSlot *t;
    u8 *place;

    if (slot < 0 || slot >= TYPED_SLOTS || block == NULL || size == 0) {
        return NULL;
    }
    res_typed_drop(slot);
    place = heap_arena_place(block);
    forget_range(place, size);
    heap_write(place, bytes, size);
    t = &typed[slot];
    t->bytes = place;
    t->block = place;
    t->size = size;
    if (!hook_added) {
        heap_free_hook_add(forget_range);
        hook_added = 1;
    }
    return place;
}

const u8 *res_bytes(int slot)
{
    return slot >= 0 && slot < TYPED_SLOTS ? typed[slot].bytes : NULL;
}

/* ---- the image of a Controller Pak note (pak_image.h)
 *
 * The bytes of the image are the payload of the note's image block: a record made over the payload holds its members, the rest is the arena's bytes. A range
 * of the image is read and written at the payload's place (heap_read / heap_write keep the records over it current). The dirty bitmap follows the
 * file bytes in the same payload; the save code writes it in place. */
static u8 *image_place(const PakNote *note)
{
    if (note->image_handle == NULL || note->image_handle->payload == NULL) {
        pp_fault("pak note image: the note has no image", note->file);
    }
    return heap_arena_place(note->image_handle->payload);
}

u8 *pak_note_dirty_bitmap(PakNote *note)
{
    (void)ARRAY_AT(ARRAY_AT(paks, note->port).file_bitmap, note->file);   /* the bound checks of the bitmap's size table */
    return image_place(note) + note->length;
}

void pak_note_image_get(PakNote *note, u32 off, u8 *dst, u32 len)
{
    if (len != 0) {
        heap_read(image_place(note) + off, dst, len);
    }
}

void pak_note_image_put(PakNote *note, u32 off, const u8 *src, u32 len)
{
    if (len != 0) {
        heap_write(image_place(note) + off, src, len);
    }
}

/* a member of the record over the payload (a ProfileBlock: its native offsets are the file's), else of a record of the note's bytes that the heap holds
 * over the same payload (the ghost block, a profile parsed from the image): its place in the arena less the image's */
u32 pak_note_image_offset(PakNote *note, const void *member)
{
    const u8 *base = (const u8 *)note->image_handle->payload;
    const u8 *m = (const u8 *)member;
    u32 off;

    if (base != NULL && m >= base && m < base + note->length) {
        return (u32)(m - base);
    }
    off = (u32)(heap_arena_place(member) - image_place(note));
    if (off >= note->length) {
        pp_fault("pak note image: member outside the note's file bytes", off);
    }
    return off;
}

/* ---- the ghost block (ghost.h): the 88-byte header record, then the deflated stream to the end of the heap block (arena bytes after the record) */
u8 *ghost_stream(GhostHeader *block)
{
    u32 size = heap_block_size_of(block);

    if (size < GHOST_HEADER_BYTES) {
        pp_fault("ghost_stream: heap block shorter than a ghost header", size);
    }
    return heap_arena_place(block) + GHOST_HEADER_BYTES;
}

/* ---- the display-list boundary (gbi.h): the address word of a place and the place a word names, from typed origins
 *
 * The words of a display list and of an RSP task are addresses of the original's memory (the microcode and the renderer resolve them), so the word of a place
 * is the original's address of that place: a heap place (an arena byte or a record over a payload: heap_payload_origin), a place of the layout table (a root
 * element or member: n64_root_origin), an object of a loaded resource (the loader's own map: nl_res_n64), the output blocks of the frame (the two frame blocks
 * and the two vertex buffers, at their places in the boot segment's .bss), the RDP output size record a graphics task names (its place in the .bss), a run a
 * lane still registers (n64_foreign_origin), or a token (the word itself). */
#define FRAME_BLOCK_ORIGIN_A 0x800586D0u    /* origin: the boot segment's .bss, the command block of frame task 0 */
#define FRAME_BLOCK_ORIGIN_B 0x8006A090u    /* origin: the boot segment's .bss, the command block of frame task 1 */
#define VTX_BUFFER_ORIGIN 0x80161498u       /* origin: the vertex buffers of the two frames (51200 bytes each), above the game's data */
#define RDP_SIZE_ORIGIN 0x80084A50u         /* origin: the boot segment's .bss, the RDP output size record of the graphics tasks (frame_task_submit.c) */
/* NEW (online): the wide frame blocks (gfx3d.h) have no place in the console's 8 MB; their words start at the first address past it, one after the other */
#define FRAME_WIDE_ORIGIN 0x80800000u

enum { FRAME_OUTPUTS = 6 };
static const struct { const void *host; u32 size; u32 origin; } frame_outputs[FRAME_OUTPUTS] = {
    { &frame_dl[0], (u32)sizeof frame_dl[0], FRAME_BLOCK_ORIGIN_A },
    { &frame_dl[1], (u32)sizeof frame_dl[1], FRAME_BLOCK_ORIGIN_B },
    { vtx_buffer[0], (u32)sizeof vtx_buffer[0], VTX_BUFFER_ORIGIN },
    { vtx_buffer[1], (u32)sizeof vtx_buffer[1], VTX_BUFFER_ORIGIN + GFX3D_VTX_BYTES },
    { &frame_dl_wide[0], (u32)sizeof frame_dl_wide[0], FRAME_WIDE_ORIGIN },
    { &frame_dl_wide[1], (u32)sizeof frame_dl_wide[1], FRAME_WIDE_ORIGIN + (u32)sizeof frame_dl_wide[0] },
};
_Static_assert((FRAME_WIDE_ORIGIN & 0x00FFFFFFu) + 2 * sizeof(FrameDlWide) <= 0x01000000u, "the wide blocks within the renderer's 16 MB of addresses");

/* the heap that holds p (an arena byte or a member of a record over a payload) */
static int heap_holds(const void *p)
{
    unsigned i;
    const Heap *h;

    for (i = 0; (h = heap_nth(i)) != NULL; i++)
        if ((const u8 *)p >= h->arena && (const u8 *)p < h->arena + heap_end_pos(h))
            return 1;
    return heap_record_containing(p) != NULL;   /* a record's native bytes (heap.c's index) */
}

int gfx_origin_of(const void *p, u32 *word)
{
    int i;

    if (p == NULL) {
        *word = 0;
        return 1;
    }
    if (is_token(p)) {      /* a pointer whose word names no place of the state keeps the word (an unused model level's list word): the command carries it */
        *word = token_word(p);
        return 1;
    }
    if (heap_holds(p)) {
        *word = heap_payload_origin(p);
        return 1;
    }
    if (n64_root_origin(p, word))
        return 1;
    /* the frame's output blocks before the resources (a display list's vertex and matrix words are mostly theirs): they are the game's own
     * statics (gfx_frame_begin.c, render_view.c), never an object a loader allocated, so no resource's map holds them and the order changes
     * no answer (NEW: the order, for the time a race spends here) */
    for (i = 0; i < FRAME_OUTPUTS; i++) {
        const u8 *lo = (const u8 *)frame_outputs[i].host;

        if ((const u8 *)p >= lo && (const u8 *)p < lo + frame_outputs[i].size) {
            *word = frame_outputs[i].origin + (u32)((const u8 *)p - lo);
            return 1;
        }
    }
    for (i = 0; i < TYPED_SLOTS; i++)
        if (typed[i].res != NULL && (*word = nl_res_n64(typed[i].res, p)) != 0)
            return 1;
    /* a dropped slot's objects (quarantine): a pointer the game still holds into them is the address the original's word keeps, the place the
     * resource had (a blit's texture after the bank it came from was replaced) */
    for (i = 0; i < QUARANTINE; i++)
        if (quarantine[i] != NULL && (*word = nl_res_n64(quarantine[i], p)) != 0)
            return 1;
    if (p == frame_task_rdp_size_object()) {
        *word = RDP_SIZE_ORIGIN;
        return 1;
    }
    return n64_foreign_origin(p, word);
}

u32 gfx_address_of(const void *p)
{
    u32 word;

    if (!gfx_origin_of(p, &word))
        pp_fault("gfx_address_of: a place with no origin", 0);
    return word;
}

/* the plain byte objects of the loaded resources over [phys, phys + n) of the original's memory (a record array of a loader has its own layout: not written) */
void gfx_resource_bytes(u32 phys, u8 *dst, u32 n)
{
    int i, k;

    for (i = 0; i < TYPED_SLOTS; i++) {
        const NlAddrMap *m;

        if (typed[i].res == NULL)
            continue;
        m = nl_res_map(typed[i].res);
        for (k = 0; k < m->n; k++) {
            const NlMapEnt *e = &m->e[k];
            u32 lo = e->n64 & 0x1FFFFFFFu, size = e->size < e->host_size ? e->size : e->host_size;
            u32 a = phys > lo ? phys : lo, z = phys + n < lo + size ? phys + n : lo + size;

            if (e->elem_n64 != 0 || e->host == NULL || a >= z)
                continue;
            memcpy(dst + (a - phys), (const u8 *)e->host + (a - lo), z - a);
        }
    }
}

/* the active records over heap payloads (heap.h views) that lie in [lo, lo + n) of the image: the game's records over a resource's bytes (a
 * venue's animation keys and placement scenes) hold what the game wrote there after the load */
static void heap_records_over(u8 *img, u32 size, u32 lo, u32 n)
{
    static u8 *tmp;
    static size_t tmp_size;
    const HeapRecordEntry *r;
    unsigned i;

    for (i = 0; (r = heap_record_nth(i)) != NULL; i++) {
        u32 rlo = (r->heap->origin + r->pos) & 0x1FFFFFFFu;
        u32 rn = r->count > 1 ? r->count * r->stride : (r->bytes ? r->bytes : layout_structs[r->sid].n64_size);

        if (!r->active || rlo < lo || rlo + rn > lo + n || rlo + rn > size)
            continue;
        if (rn > tmp_size) {
            tmp_size = rn;
            tmp = realloc(tmp, tmp_size);
            if (tmp == NULL) pp_fault("res_typed_image: out of host memory", rn);
        }
        heap_read(heap_place(r->heap, r->pos), tmp, rn);
        memcpy(img + rlo, tmp, rn);
    }
}

/* a place a resource's record names outside the resources' objects (nl_outside_n64): its origin (a heap block, a frame block, a root) */
static u32 outside_word(const void *p)
{
    u32 word;

    return gfx_origin_of(p, &word) ? word : 0;
}

void res_typed_image(u8 *img, u32 size)
{
    static u8 *buf;
    static size_t cap;
    int i;

    nl_outside_n64 = outside_word;

    for (i = 0; i < TYPED_SLOTS; i++) {
        const TypedSlot *t = &typed[i];
        size_t n = t->res != NULL ? nl_res_file_size(t->res) : 0;
        u32 at;

        if (n == 0 || t->block == NULL)
            continue;
        if (n > cap) {
            cap = n;
            buf = realloc(buf, cap);
            if (buf == NULL) pp_fault("res_typed_image: out of host memory", (u32)n);
        }
        at = heap_payload_origin(t->block) & 0x1FFFFFFFu;
        if (nl_res_serialize(t->res, buf, n) != n || at >= size)
            continue;
        memcpy(img + at, buf, n < size - at ? n : size - at);
        heap_records_over(img, size, at, (u32)n);
    }
}

void *gfx_object_at(u32 word)
{
    unsigned k;
    int i;
    const Heap *h;
    void *p;

    if (word == 0)
        return NULL;
    for (k = 0; (h = heap_nth(k)) != NULL; k++)
        if (word >= h->origin && word - h->origin < heap_end_pos(h))
            return heap_place((Heap *)h, word - h->origin);
    for (i = 0; i < TYPED_SLOTS; i++)
        if (typed[i].res != NULL && (p = nl_map_host(nl_res_map(typed[i].res), word)) != NULL)
            return p;
    for (i = 0; i < FRAME_OUTPUTS; i++)
        if (word >= frame_outputs[i].origin && word - frame_outputs[i].origin < frame_outputs[i].size)
            return (u8 *)frame_outputs[i].host + (word - frame_outputs[i].origin);
    if (word == RDP_SIZE_ORIGIN)
        return (void *)frame_task_rdp_size_object();
    if ((p = root_place(word)) != NULL)
        return p;
    return foreign_host(word);
}

/* the `n` bytes a command word names, in place: the place the word names (a display list, a vertex block or a palette is a byte run of the place) */
u8 *gfx_bytes_at(u32 word, u32 n)
{
    (void)n;
    return (u8 *)gfx_object_at(word);
}
