/*
 * gfx_frame_begin — sets up the command buffers and the display list of a frame.
 *
 * Picks the frame record taskrec[frameidx], points the command, matrix and 2D list areas into its buffer, and writes the opening RDP and RSP commands (framebuffer, Z buffer
 * and viewport setup with physical addresses from osVirtualToPhysical), clears the screen, then reads the video mode and sets the VI special features. It starts the 2D list with
 * ui_dl_begin and renders the wheels (split_views_setup_2p_narrow) and world triggers.
 *
 * ROM: 0x800EDDC0 (2076 bytes)
 *
 * Native: the frame's display-list block is a native object (gfx3d.h: frame_dl, the head of 40128 bytes and the command area of 4000 commands), the cursor gfxp a pointer
 * into it, and a command is appended with gfx3d_emit. The command words that hold an address are made at the GPU boundary (gbi.h): the physical
 * addresses of the frame buffers (gfx_physical) and the two fixed setup lists (rsp_init_dl, rdp_init_dl). The matrix cursor gfx_frame.mtx_cursor points at the matrix area of the block.
 */
#include <string.h>
#include "native/array_idx.h"
#include "native/gfx3d.h"
#include "native/hw.h"
#include "native/gbi.h"

s32 split_views_setup_2p_narrow(s32 players);
void text_style_reset(void);
void pp_ui_dl_begin(void);

void pp_gfx_frame_begin(void)
{
    s32 frame;
    u32 color;
    s32 layout;
    FrameDl *block;

    frame = ARRAY_IDX(frameidx, 2);
    block = &frame_dl[frame];
    gfx_frame.block = block->head;
    gfx_frame.mtx_cursor = (GuMtx *)&block->head[GFX3D_MTX_OFFSET];
    gfxp = block->cmds;
    gfx3d_emit(3674603520u, 0);
    gfx3d_emit_ptr(3724541952u, rsp_init_dl);   /* gSPDisplayList: the RSP setup list */
    gfx3d_emit_ptr(3724541952u, rdp_init_dl);   /* gSPDisplayList: the RDP setup list */
    gfx3d_emit(4261412864u, gfx_physical(gfx.dl_buffer));
    gfx3d_emit(3875536896u, 0);
    gfx3d_emit(3808430593u, 3145728);
    gfx3d_emit(4279238656u | (u32)((video.width - 1) & 4095), gfx_physical(gfx.dl_buffer));
    gfx3d_emit(4143972352u, 4294770684u);
    gfx3d_emit(4127195136u | (u32)(((video.width - 1) & 1023) << 14) | (u32)(((video.height - 1) & 1023) << 2), ((0 & 1023) << 14) | ((0 & 1023) << 2));
    gfx3d_emit(3657433087u, 1);
    color = clear_fill.fill_color_word;
    gfx3d_emit(3875536896u, 0);
    gfx3d_emit(4279238656u | (u32)((video.width - 1) & 4095), gfx_physical(taskrec[frame].next_framebuffer));
    gfx3d_emit(4143972352u, color);
    gfx3d_emit(4127195136u | (u32)(((video.width - 1) & 1023) << 14) | (u32)(((video.height - 1) & 1023) << 2), ((0 & 1023) << 14) | ((0 & 1023) << 2));
    layout = split_views_setup_2p_narrow(0);
    if (layout == 1) {
        gfx3d_emit(3875536896u, 0);
        gfx3d_emit(4143972352u, 65537);
        gfx3d_emit(4127195136u | (u32)(((video.width - 1) & 1023) << 14) | (u32)(((video.height - 1) & 1023) << 2), (u32)(((pp_div_s32(video.width * 3, 4) & 1023) << 14) | ((0 & 1023) << 2)));
        gfx3d_emit(3875536896u, 0);
        gfx3d_emit(4127195136u | (u32)(((video.width - 1) & 1023) << 14) | (u32)((pp_div_s32(video.height, 2) & 1023) << 2), (u32)(((0 & 1023) << 14) | (((pp_div_s32(video.height, 2) - 1) & 1023) << 2)));
        gfx3d_emit(3875536896u, 0);
        gfx3d_emit(4127195136u | ((1 & 1023) << 14) | (u32)(((video.height - 1) & 1023) << 2), ((0 & 1023) << 14) | ((0 & 1023) << 2));
    } else if (layout == 2) {
        if (nplayers == 3) {
            gfx3d_emit(3875536896u, 0);
            gfx3d_emit(4143972352u, 65537);
            gfx3d_emit(4127195136u | (u32)(((video.width - 1) & 1023) << 14) | (u32)(((video.height - 1) & 1023) << 2), (u32)(((pp_div_s32(video.width, 2) & 1023) << 14) | ((pp_div_s32(video.height, 2) & 1023) << 2)));
        }
        gfx3d_emit(3875536896u, 0);
        gfx3d_emit(4143972352u, 65537);
        gfx3d_emit(4127195136u | (u32)((pp_div_s32(video.width, 2) & 1023) << 14) | (u32)(((video.height - 1) & 1023) << 2), (u32)((((pp_div_s32(video.width, 2) - 1) & 1023) << 14) | ((0 & 1023) << 2)));
        gfx3d_emit(3875536896u, 0);
        gfx3d_emit(4127195136u | (u32)(((video.width - 1) & 1023) << 14) | (u32)((pp_div_s32(video.height, 2) & 1023) << 2), (u32)(((0 & 1023) << 14) | (((pp_div_s32(video.height, 2) - 1) & 1023) << 2)));
    }
    gfx3d_emit(3875536896u, 0);
    switch (video_tex_filter) {
    case 0:
        gfx3d_emit(3808432641u, 8192);
        break;
    case 1:
        gfx3d_emit(3808432641u, 12288);
        break;
    case 2:
        gfx3d_emit(3808432641u, 0);
        break;
    }
    switch (video_rgb_dither) {
    case 0:
        gfx3d_emit(3808434177u, 192);
        break;
    case 1:
        gfx3d_emit(3808434177u, 64);
        break;
    case 2:
        gfx3d_emit(3808434177u, 0);
        break;
    case 3:
        gfx3d_emit(3808434177u, 128);
        break;
    }
    switch (video_dither_filter) {
    case 0:
        osViSetSpecialFeatures(128);
        break;
    case 1:
        osViSetSpecialFeatures(64);
        break;
    }
    if (video_divot)
        osViSetSpecialFeatures(16);
    else
        osViSetSpecialFeatures(32);
    pp_ui_dl_begin();
    text_style_reset();
}

/* the display-list blocks of the two frames */
FrameDl frame_dl[2];
/* the entry's .bss clear on a reset (boot/boot_spine.c bsp_entry): the two frame blocks (the original's 0x800586D0 / 0x8006A090) to zero */
void frame_dl_bss_clear(void) { memset(frame_dl, 0, sizeof frame_dl); }

/* NEW (online, race/view_state.h): the frames' display lists */
void frame_display_lists_region(const void **p, size_t *n)
{
    *p = frame_dl;
    *n = sizeof frame_dl;
}
