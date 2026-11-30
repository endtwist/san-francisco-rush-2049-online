/*
 * ui_dl_begin — starts the 2D display list of a frame.
 *
 * When no list is open (gfx2p is NULL) it resets the 2D state (draw flags, clip rectangle to the screen size, primitive depth, fill alpha), flips the
 * list buffer index ui_dl_index between 0 and 1, points the write cursor gfx2p at that buffer and writes the opening RDP words (blend colour, pipe
 * sync, texture settings). It then selects draw mode 1 and, on a screen taller than 220 lines, draw flag 0x8000.
 *
 * ROM: 0x800A4934 (400 bytes)
 */
#include "native/types.h"
#include "native/gfx2d.h"
#include "frontend/text_native.h"

void pp_ui_dl_begin(void)
{
    if (gfx2p != NULL)
        return;
    ui_draw_flags = 0;
    ui_clip_x0 = 0;
    ui_clip_y0 = 0;
    ui_clip_x1 = video.width - 1;
    ui_clip_y1 = video.height - 1;
    ui_prim_depth = 0;
    ui_fill_alpha.fill_alpha = 255;
    ui_loaded_image = 0;
    ui_loaded_tile = 0;
    ui_dl_index++;
    if (ui_dl_index >= 2)
        ui_dl_index = 0;
    gfx2p = gfx2d_list_buffer(ui_dl_index);   /* dl_buffers, or a wide frame's own (NEW, online: gfx2d.h) */
    gfx2d_list_open();   /* NEW (online): the list starts with its whole buffer (gfx2d.h) */
    ui.draw_mode = -1;
    ui_textlut_state = -1;
    ui_palette_img = NULL;
    gfx2d_emit(0xF9000000u, 0x00000010u);       /* gDPSetBlendColor */
    gfx2d_emit(0xE7000000u, 0x00000000u);       /* gDPPipeSync */
    gfx2d_emit(0xE3000C00u, 0x00000000u);
    gfx2d_emit(0xD9000000u, 0x00000000u);
    pp_ui_draw_mode_set(1);
    if (video.height >= 221)
        pp_ui_draw_flags_set(32768);
}

