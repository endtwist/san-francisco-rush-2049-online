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
 * NEW (online): a host's match or the high-quality view detail builds the frame in the wide block of the frame instead (gfx3d.h frame_dl_wide); the
 * bounds of the frame's areas (gfx3d_list_takes, gfx3d_matrix_slot, gfx3d_vertex_room) and their peaks are kept here.
 */
#include <stdio.h>
#include <string.h>
#include "native/array_idx.h"
#include "native/gfx2d.h"
#include "native/gfx3d.h"
#include "native/hw.h"
#include "native/gbi.h"
#include "race/race_seats.h"
#include "render/view_detail.h"
#include "native/view_pass.h"   /* view_pass_isolation */

static FrameDl *frame_block_open(s32 frame);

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
    block = frame_block_open(frame);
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
/* NEW (online): the wide blocks of the two frames (gfx3d.h) */
FrameDlWide frame_dl_wide[2];
/* the entry's .bss clear on a reset (boot/boot_spine.c bsp_entry): the two frame blocks (the original's 0x800586D0 / 0x8006A090) to zero */
void frame_dl_bss_clear(void) { memset(frame_dl, 0, sizeof frame_dl); }

/* NEW (online, race/view_state.h): the frames' display lists */
void frame_display_lists_region(const void **p, size_t *n)
{
    *p = frame_dl;
    *n = sizeof frame_dl;
}

/* NEW (online, race/view_state.h): the wide blocks */
void frame_wide_blocks_region(const void **p, size_t *n)
{
    *p = frame_dl_wide;
    *n = sizeof frame_dl_wide;
}

/* ---- NEW (online): the frame's areas and their bounds (gfx3d.h) ---- */

/* tools (frame_peaks.h frame_blocks_force_original): every frame in the original's blocks, to check the bounds on frames that outgrow them */
static int force_original_blocks;

void frame_blocks_force_original(int on)
{
    force_original_blocks = on != 0;
}

/* the original's blocks hold the races the original sets up; a host's match (race_seats.h) or a view detail other than the ROM's draws more.
 * The block a frame takes is the simulation's state (the task record and the cursors point into it), and the view detail is each machine's
 * own (peers differ): a match whose views are isolated (view_pass_isolation, an online or board run from its start on) always takes the wide
 * block, so the view detail never reaches its state */
static int frame_needs_wide_block(void)
{
    const ViewDetail *detail = view_detail();

    if (force_original_blocks)
        return 0;
    if (view_pass_isolation)
        return 1;
    return seat_match.cars > 0 || seat_match.humans > 0 || seat_match.local > 0 || detail->lod_distance_scale != 1.0f
        || detail->draw_distance_scale != 1.0f;
}

/* a command area of the frame blocks: the original blocks' two, then the wide blocks' two */
enum { FRAME_AREAS = 4 };
/* what can run out (a log line each, once per run) */
enum { RAN_OUT_COMMANDS, RAN_OUT_MATRICES, RAN_OUT_LOOKATS, RAN_OUT_VERTICES, RAN_OUT_2D, RAN_OUT_KINDS };

/* The bounds' state and the peaks: written by the view side (each machine draws its own views), so a view region (frame_bounds_region: out of
 * the sim hash and the snapshots; the flags start over at each frame and list). */
static struct FrameBounds {
    u8 area_full[FRAME_AREAS];      /* the area's list of this frame ran out: its later commands are dropped */
    u8 out_of[RAN_OUT_KINDS];       /* this frame (this 2D list) ran out of the kind */
    u8 logged[RAN_OUT_KINDS];
    GfxFramePeaks peaks;
} frame_bounds;

void frame_bounds_region(const void **p, size_t *n)
{
    *p = &frame_bounds;
    *n = sizeof frame_bounds;
}

void frame_blocks_force_original_region(const void **p, size_t *n)
{
    *p = &force_original_blocks;
    *n = sizeof force_original_blocks;
}

static GfxCmd *area_first(int area) { return area < 2 ? frame_dl[area].cmds : frame_dl_wide[area - 2].base.cmds; }
static u32 area_commands(int area) { return area < 2 ? GFX3D_CMDS : GFX3D_WIDE_CMDS; }

/* the area holding `slot`, -1 when none does */
static int area_of(const GfxCmd *slot)
{
    int area;

    for (area = 0; area < FRAME_AREAS; area++)
        if (slot >= area_first(area) && slot < area_first(area) + area_commands(area))
            return area;
    return -1;
}

/* the frame (the 2D list) ran out of `kind`, of which it holds `count` */
static void ran_out(int kind, u32 count)
{
    static const char *const what[RAN_OUT_KINDS] = { "3D display list's commands", "matrices", "look-at records", "vertices",
                                                     "2D display list's commands" };

    frame_bounds.out_of[kind] = 1;
    if (frame_bounds.logged[kind])
        return;
    frame_bounds.logged[kind] = 1;
    fprintf(stderr, "[gfx] a frame ran out of the %s (%u): it drops the rest (logged once per run)\n", what[kind], count);
}

/* the block of frame `frame` for this frame: the task record's commands and the cursors point into it, its areas start empty */
static FrameDl *frame_block_open(s32 frame)
{
    int wide = frame_needs_wide_block();
    FrameDl *block = wide ? &frame_dl_wide[frame].base : &frame_dl[frame];

    taskrec[frame].commands = block;
    frame_bounds.area_full[wide ? 2 + frame : frame] = 0;
    frame_bounds.out_of[RAN_OUT_COMMANDS] = 0;
    frame_bounds.out_of[RAN_OUT_MATRICES] = 0;
    frame_bounds.out_of[RAN_OUT_LOOKATS] = 0;
    frame_bounds.out_of[RAN_OUT_VERTICES] = 0;
    return block;
}

int gfx3d_list_takes(GfxCmd *slot)
{
    int area = area_of(slot);
    GfxCmd *stop;

    if (area < 0)
        pp_fault("3D display list cursor outside the frame blocks", 0);
    if (frame_bounds.area_full[area])
        return 0;
    stop = area_first(area) + area_commands(area) - GFX3D_TAIL_CMDS;
    if (slot < stop)
        return 1;
    slot->w0 = G_ENDDL << 24;       /* the list ends here; the closing commands may still follow (gfx3d_close) */
    slot->w1 = 0;
    frame_bounds.area_full[area] = 1;
    ran_out(RAN_OUT_COMMANDS, area_commands(area));
    return 0;
}

void gfx3d_close(GfxCmd **cursor, u32 w0, u32 w1)
{
    GfxCmd *g = *cursor;
    int area = area_of(g);

    if (area < 0)
        pp_fault("3D display list cursor outside the frame blocks", 0);
    if (g + 1 > area_first(area) + area_commands(area))
        pp_fault("3D display list: no room for the closing commands", (u32)area);
    g->w0 = w0;
    g->w1 = w1;
    *cursor = g + 1;
}

/* the wide block whose head gfx_frame.block names, NULL for an original block */
static FrameDlWide *frame_wide_block(void)
{
    int i;

    for (i = 0; i < 2; i++)
        if (gfx_frame.block == frame_dl_wide[i].base.head)
            return &frame_dl_wide[i];
    return NULL;
}

GuMtx *gfx3d_matrix_slot(void)
{
    GuMtx *m = gfx_frame.mtx_cursor;
    const u8 *head = gfx_frame.block;
    FrameDlWide *wide = frame_wide_block();

    if ((const u8 *)m >= head + GFX3D_MTX_OFFSET && (const u8 *)(m + 1) <= head + GFX3D_CMD_OFFSET)
        return m;
    if (wide != NULL && (const u8 *)m == head + GFX3D_CMD_OFFSET)
        return wide->more_mtx;                  /* the head's area is full: on into the wide block's */
    if (wide != NULL && m >= wide->more_mtx && m < wide->more_mtx + GFX3D_WIDE_MORE_MTX)
        return m;
    ran_out(RAN_OUT_MATRICES, wide != NULL ? GFX3D_HEAD_MTX + GFX3D_WIDE_MORE_MTX : GFX3D_HEAD_MTX);
    return NULL;
}

GuLookAt *gfx3d_lookat_slot(void)
{
    u32 taken = (u8)track_render.lookat_count;   /* past the original's 32, the s8 count goes on as a byte (GFX3D_HEAD_LOOKAT + more < 256) */
    FrameDlWide *wide = frame_wide_block();

    if (taken < GFX3D_HEAD_LOOKAT)
        return &((FrameHead *)gfx_frame.block)->la[taken];
    if (wide != NULL && taken - GFX3D_HEAD_LOOKAT < GFX3D_WIDE_MORE_LOOKAT)
        return &wide->more_la[taken - GFX3D_HEAD_LOOKAT];
    ran_out(RAN_OUT_LOOKATS, wide != NULL ? GFX3D_HEAD_LOOKAT + GFX3D_WIDE_MORE_LOOKAT : GFX3D_HEAD_LOOKAT);
    return NULL;
}
_Static_assert(GFX3D_HEAD_LOOKAT + GFX3D_WIDE_MORE_LOOKAT < 256, "the look-at count is a byte");

VtxRec *gfx3d_frame_vertices(void)
{
    FrameDlWide *wide = frame_wide_block();

    return wide != NULL ? wide->vtx : vtx_buffer[ARRAY_IDX(frameidx, 2)];
}

int gfx3d_vertex_room(s32 count)
{
    FrameDlWide *wide = frame_wide_block();
    const VtxRec *first = wide != NULL ? wide->vtx : vtx_buffer[ARRAY_IDX(frameidx, 2)];
    s32 total = wide != NULL ? GFX3D_WIDE_VTX : GFX3D_VTX_COUNT;

    if (vtx_cursor >= first && vtx_cursor - first + count <= total)
        return 1;
    ran_out(RAN_OUT_VERTICES, (u32)total);
    return 0;
}

/* ---- the 2D list's bound (gfx2d.h) ---- */
void gfx2d_list_open(void)
{
    frame_bounds.out_of[RAN_OUT_2D] = 0;
}

GfxCmd *gfx2d_list_buffer(s32 index)
{
    return frame_wide_block() != NULL ? frame_dl_wide[ARRAY_IDX(index, 2)].cmds_2d : gfx2d_buffer(index);
}

/* the buffer holding `slot`: its first command and its size */
static GfxCmd *list_2d_of(const GfxCmd *slot, u32 *commands)
{
    int i;

    for (i = 0; i < GFX2D_BUFFERS; i++) {
        GfxCmd *first = dl_buffers + i * GFX2D_BUFFER_CMDS;

        if (slot >= first && slot < first + GFX2D_BUFFER_CMDS) {
            *commands = GFX2D_BUFFER_CMDS;
            return first;
        }
    }
    for (i = 0; i < 2; i++)
        if (slot >= frame_dl_wide[i].cmds_2d && slot < frame_dl_wide[i].cmds_2d + GFX2D_WIDE_CMDS) {
            *commands = GFX2D_WIDE_CMDS;
            return frame_dl_wide[i].cmds_2d;
        }
    return NULL;
}

GfxCmd *gfx2d_list_first(const GfxCmd *slot)
{
    u32 commands;

    return list_2d_of(slot, &commands);
}

int gfx2d_list_takes(GfxCmd *slot, u32 count)
{
    u32 commands;
    GfxCmd *first = list_2d_of(slot, &commands);

    if (first == NULL)
        pp_fault("2D display list cursor outside the command buffers", 0);
    if (frame_bounds.out_of[RAN_OUT_2D])
        return 0;
    if ((u32)(slot - first) + count <= commands - 1)
        return 1;
    slot->w0 = G_ENDDL << 24;       /* the list ends here (ui_dl_end's G_ENDDL lands on it again) */
    slot->w1 = 0;
    ran_out(RAN_OUT_2D, commands);
    return 0;
}

/* ---- the peaks (frame_peaks.h) ---- */
void gfx_frame_peaks(GfxFramePeaks *out) { *out = frame_bounds.peaks; }
void gfx_frame_peaks_reset(void) { memset(&frame_bounds.peaks, 0, sizeof frame_bounds.peaks); }

static void peak_raise(u32 *peak, u32 value) { if (value > *peak) *peak = value; }

void gfx_frame_peaks_note(void)
{
    GfxFramePeaks *peaks = &frame_bounds.peaks;
    const u8 *head = gfx_frame.block;
    FrameDlWide *wide = frame_wide_block();
    const FrameDl *block = wide != NULL ? &wide->base : (const FrameDl *)head;
    const GuMtx *m = gfx_frame.mtx_cursor;
    u32 matrices;

    peaks->frames++;
    peaks->wide_frames += wide != NULL;
    if (area_of(gfxp) >= 0)
        peak_raise(&peaks->cmds, (u32)(gfxp - block->cmds));
    if (wide != NULL && m >= wide->more_mtx)
        matrices = GFX3D_HEAD_MTX + (u32)(m - wide->more_mtx);
    else
        matrices = (u32)((const u8 *)m - (head + GFX3D_MTX_OFFSET)) / 64u;
    peak_raise(&peaks->matrices, matrices);
    peak_raise(&peaks->lookats, (u8)track_render.lookat_count);
    peak_raise(&peaks->vertices, (u32)(vtx_cursor - gfx3d_frame_vertices()));
    peaks->dropped_frames += frame_bounds.out_of[RAN_OUT_COMMANDS] || frame_bounds.out_of[RAN_OUT_MATRICES] || frame_bounds.out_of[RAN_OUT_LOOKATS]
                             || frame_bounds.out_of[RAN_OUT_VERTICES] || frame_bounds.out_of[RAN_OUT_2D];
}

void gfx_frame_peaks_note_2d(uint32_t cmds)
{
    peak_raise(&frame_bounds.peaks.cmds_2d, cmds);
}
