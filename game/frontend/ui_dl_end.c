/*
 * ui_dl_end — closes the 2D display list.
 *
 * Appends the end-of-list word, clears the write cursor (gfx2p) and returns the start of the finished list, the buffer of the current list index
 * (gfx2d_buffer(ui_dl_index)). Returns NULL when no list was open.
 *
 * ROM: 0x800A48C8 (108 bytes)
 */
#include "native/types.h"
#include "native/gfx2d.h"
#include "native/gfx3d.h"

GfxCmd *pp_ui_dl_end(void)
{
    GfxCmd *first;

    if (gfx2p == NULL)
        return NULL;
    gfx2d_close();                              /* gSPEndDisplayList */
    first = gfx2d_list_first((GfxCmd *)gfx2p - 1);   /* the list's buffer (NEW, online: dl_buffers or a wide frame's, gfx2d.h) */
    gfx_frame_peaks_note_2d((u32)((GfxCmd *)gfx2p - first));   /* NEW (online): the list's use (gfx3d.h) */
    gfx2p = NULL;
    return first;
}
