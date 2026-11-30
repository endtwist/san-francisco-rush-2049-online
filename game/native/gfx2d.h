/*
 * gfx2d.h -- the 2D UI display list as native code sees it: dl_buffers (two buffers of 2400 commands, native/types.h), the write cursor
 * gfx2p (a pointer into them) and the one operation every ui_* function uses, appending a command (what the ported code spelled out as
 * `_g = gfx2p; gfx2p += 8; _g->w0 = ..; _g->w1 = ..`). The audit rule for the cursor (DMA_CACHE_SEG dl_buffer_addr): a native command buffer
 * object, the finished list handed to the renderer as a slice. The original never tested the cursor against the buffer; native code does, and
 * keeps each list inside its own buffer (gfx2d_room).
 */
#ifndef NATIVE_GFX2D_H
#define NATIVE_GFX2D_H
#include "pp_rt.h"
#include "native/types.h"
#include "native/gbi.h"

#define GFX2D_BUFFER_CMDS 2400                  /* 19200 bytes / 8 */
#define GFX2D_BUFFERS 2

/* NEW (online): the buffer of a list (frontend/gfx_frame_begin.c). A wide frame (native/gfx3d.h) keeps its 2D lists in its wide blocks
 * (FrameDlWide.cmds_2d), the original's frames in dl_buffers. gfx2d_list_buffer: the buffer list `index` of this frame starts in;
 * gfx2d_list_first: the first command of the buffer that holds `slot`, NULL when none does. */
GfxCmd *gfx2d_list_buffer(s32 index);
GfxCmd *gfx2d_list_first(const GfxCmd *slot);

static inline GfxCmd *gfx2d_cursor(void)
{
    GfxCmd *g = (GfxCmd *)gfx2p;
    if (gfx2d_list_first(g) == NULL)
        pp_fault("2D display list cursor outside the command buffers", 0);
    return g;
}

/* NEW (online): the bound of a list. The last command of a buffer is the list's end (ui_dl_end's G_ENDDL, gfx2d_close); the commands before it
 * take what fits. A list that has no room left gets G_ENDDL at its cursor and drops every later command until the next list (ui_dl_begin:
 * gfx2d_list_open), logged once per run (frontend/gfx_frame_begin.c). Several commands that the RDP reads as one (a texture rectangle and its
 * two follow-up words) ask for their room together, so a list never ends inside one. */
void gfx2d_list_open(void);
int gfx2d_list_takes(GfxCmd *slot, u32 count);   /* 1 when `count` more commands fit at `slot` */

/* 1 when `count` more commands fit in the open list */
static inline int gfx2d_room(u32 count)
{
    return gfx2d_list_takes(gfx2d_cursor(), count);
}

/* append one command */
static inline void gfx2d_emit(u32 w0, u32 w1)
{
    GfxCmd *g;

    if (!gfx2d_room(1))
        return;
    g = (GfxCmd *)gfx2p;
    g->w0 = w0;
    g->w1 = w1;
    gfx2p = g + 1;
}

/* append one command whose second word is the address of an object (an image or palette the RDP loads from) */
static inline void gfx2d_emit_ptr(u32 w0, const void *target)
{
    gfx2d_emit(w0, gfx_address_of(target));
}

/* the list's last command, G_ENDDL (ui_dl_end): always in, the buffer keeps its last slot for it */
static inline void gfx2d_close(void)
{
    GfxCmd *g = gfx2d_cursor();

    g->w0 = 0xDF000000u;
    g->w1 = 0;
    gfx2p = g + 1;
}

/* the start of command buffer `index` */
static inline GfxCmd *gfx2d_buffer(s32 index)
{
    if (index < 0 || index >= GFX2D_BUFFERS)
        pp_fault("2D display list buffer index", (u32)index);
    return dl_buffers + index * GFX2D_BUFFER_CMDS;
}
#endif
