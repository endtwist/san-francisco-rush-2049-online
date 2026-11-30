/*
 * gbi.h -- the display-list commands of the graphics microcode (F3DEX2 and the RDP) as native code writes them.
 *
 * A command is a GfxCmd (two words, gfx.h); the high byte of w0 is the opcode. The opcodes below are the ones the 3D draw
 * code emits; gfx_emit appends one command at a cursor and advances it. An address inside a command is an N64 address word the
 * renderer resolves: gfx_emit_ptr takes the object the command names and writes its address word (gfx_address_of / gfx_object_at: the one
 * place that mapping is made).
 * The command buffer is output to the RSP, not game state. Every command goes into a frame block's command area (gfx3d.h), and gfx_emit checks the
 * cursor against it.
 */
#ifndef NATIVE_GBI_H
#define NATIVE_GBI_H
#include "native/gfx.h"
#include "native/layout.h"

#define G_VTX 0x01u
#define G_CULLDL 0x03u
#define G_TRI1 0x05u
#define G_TRI2 0x06u
#define G_TEXTURE 0xD7u
#define G_POPMTX 0xD8u
#define G_GEOMETRYMODE 0xD9u
#define G_MTX 0xDAu
#define G_MOVEWORD 0xDBu
#define G_MOVEMEM 0xDCu
#define G_DL 0xDEu
#define G_ENDDL 0xDFu
#define G_SETOTHERMODE_L 0xE2u
#define G_SETOTHERMODE_H 0xE3u
#define G_RDPLOADSYNC 0xE6u
#define G_RDPPIPESYNC 0xE7u
#define G_RDPTILESYNC 0xE8u
#define G_SETSCISSOR 0xEDu
#define G_SETPRIMDEPTH 0xEEu
#define G_LOADTLUT 0xF0u
#define G_SETTILESIZE 0xF2u
#define G_LOADBLOCK 0xF3u
#define G_LOADTILE 0xF4u
#define G_SETTILE 0xF5u
#define G_FILLRECT 0xF6u
#define G_SETFILLCOLOR 0xF7u
#define G_SETFOGCOLOR 0xF8u
#define G_SETPRIMCOLOR 0xFAu
#define G_SETENVCOLOR 0xFBu
#define G_SETCOMBINE 0xFCu
#define G_SETTIMG 0xFDu
#define G_SETCIMG 0xFFu

/* whether the frame's 3D list takes a command at `slot` (native/gfx3d.h: 0 once the frame block's command area is full, the command is dropped) */
int gfx3d_list_takes(GfxCmd *slot);

/* append one command at the cursor (a cursor into the frame's 3D list: past the end of its command area the command is dropped) */
static inline void gfx_emit(GfxCmd **cursor, u32 w0, u32 w1)
{
    GfxCmd *g = *cursor;

    if (!gfx3d_list_takes(g))
        return;
    g->w0 = w0;
    g->w1 = w1;
    *cursor = g + 1;
}

/* The address word of the display lists and the RSP task records (the microcode's 32-bit address of the console memory). This is the one boundary where a
 * place has an address: a display-list word must hold the original's address, because the RSP / the renderer resolve it. gfx_address_of gives the word of
 * an object or a place in a command buffer (NULL: 0), gfx_object_at the object or bytes a word names (0: NULL). Both are computed from typed origins, not
 * from a memory view: a heap place by heap_payload_origin (and the arena place of a heap word), a root element or member by the layout table's origins
 * (n64_root_origin / root_place), an object of a loaded resource by the loader's own map, the frame blocks and vertex buffers by their named origins
 * (res_typed.c). Every command that carries an address, and every reader of one, goes through these two. */
u32 gfx_address_of(const void *p);
/* gfx_address_of without the fault: 0 when p has no origin */
int gfx_origin_of(const void *p, u32 *word);
/* the original's bytes of [phys, phys + n) (physical) composed from the typed state: the heap arenas (with the records over their payloads), the
 * roots, the plain byte runs of the loaders and the thunks, the resources' byte objects and the frame's output blocks (gfx_frame_bytes). The
 * HLE renderer's frame record and the runner's frame dump read pages through it. */
void gfx_page_read(u32 phys, u8 *dst, u32 n);
/* A pass that reads many pages of a state that does not change meanwhile (the HLE renderer's frame record or build) brackets them with these:
 * begin indexes the state's roots, records, heap headers and byte runs by page, so each page read walks only those that reach it (the same
 * bytes); end drops the index. begin returns -1 when it could not index (the reads then walk everything). */
int gfx_page_index_begin(void);
void gfx_page_index_end(void);
void gfx_resource_bytes(u32 phys, u8 *dst, u32 n);
void *gfx_object_at(u32 word);

/* the `n` bytes a command word names (a loaded display list, a vertex block, a palette): big-endian bytes in place, read and written directly; NULL for 0
 * (res_typed.c) */
u8 *gfx_bytes_at(u32 word, u32 n);

/* The physical address the RSP and RDP read an object at (osVirtualToPhysical of its address word): what a task record and the frame buffer
 * registers hold. NULL gives 0xFFFFFFFF, the value osVirtualToPhysical gives for an address outside the console memory. */
static inline u32 gfx_physical(const void *p)
{
    return p != NULL ? gfx_address_of(p) & 0x1FFFFFFFu : 0xFFFFFFFFu;
}

/* append one command whose second word is the address of an object (NULL: 0) */
static inline void gfx_emit_ptr(GfxCmd **cursor, u32 w0, const void *target)
{
    gfx_emit(cursor, w0, gfx_address_of(target));
}

/* append one command whose second word is the address of a byte `offset` into an object (the lights of a viewport record: the record is
 * the base, the light blocks follow it in the data segment) */
static inline void gfx_emit_ptr_at(GfxCmd **cursor, u32 w0, const void *base, u32 offset)
{
    gfx_emit(cursor, w0, gfx_address_of(base) + offset);
}

/* set the address word of an already emitted command (the branch of a pushed sub-list, known once the list is complete) to the object `target` */
static inline void gfx_patch_ptr(GfxCmd *command, const void *target)
{
    command->w1 = gfx_address_of(target);
}

/* gDPPipeSync */
static inline void gfx_pipesync(GfxCmd **cursor)
{
    gfx_emit(cursor, G_RDPPIPESYNC << 24, 0);
}

/* gSPGeometryMode: the bits `clear` are cleared, the bits `set` are set */
static inline void gfx_geometrymode(GfxCmd **cursor, u32 clear, u32 set)
{
    gfx_emit(cursor, G_GEOMETRYMODE << 24 | (~clear & 0xFFFFFFu), set);
}

/* gDPSetOtherMode low / high word: `len` bits from bit `shift` get `data` (already in place) */
static inline void gfx_othermode_l(GfxCmd **cursor, u32 shift, u32 len, u32 data)
{
    gfx_emit(cursor, G_SETOTHERMODE_L << 24 | ((32 - shift - len) & 0xFFu) << 8 | ((len - 1) & 0xFFu), data);
}

static inline void gfx_othermode_h(GfxCmd **cursor, u32 shift, u32 len, u32 data)
{
    gfx_emit(cursor, G_SETOTHERMODE_H << 24 | ((32 - shift - len) & 0xFFu) << 8 | ((len - 1) & 0xFFu), data);
}

/* gDPSetScissor: the corners in pixels (the commands carry them in 10.2 fixed point) */
static inline void gfx_setscissor(GfxCmd **cursor, u32 mode, f32 ulx, f32 uly, f32 lrx, f32 lry)
{
    gfx_emit(cursor, G_SETSCISSOR << 24 | ((u32)pp_f2i_s32(ulx * 4.0f) & 0xFFFu) << 12 | ((u32)pp_f2i_s32(uly * 4.0f) & 0xFFFu),
             (mode & 3u) << 24 | ((u32)pp_f2i_s32(lrx * 4.0f) & 0xFFFu) << 12 | ((u32)pp_f2i_s32(lry * 4.0f) & 0xFFFu));
}

#endif
