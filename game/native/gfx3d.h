/*
 * gfx3d.h -- the 3D display list of a frame as native code sees it (the counterpart of gfx2d.h for the 2D list).
 *
 * The game keeps two frame blocks (taskrec[0].commands = and taskrec[1].commands =, 72128 bytes each, set by game_late_init): a head of
 * 40128 bytes (matrices: the matrix area starts at +1728, the look-at records at +640) and a command area of 32000 bytes, 4000 commands, that gfx_frame_begin opens
 * and the scene walk fills through the cursor gfxp. A frame block is a native object (FrameDl, two of them), the cursor a GfxCmd pointer into its command area;
 * the finished list reaches the RSP as the block's N64 address (taskrec[i].commands) and the command count. The display list is output to the GPU, not game state:
 * a block is not part of the serialized model. The original never tested the cursor against the block; native code does (gfx3d_list_takes).
 */
#ifndef NATIVE_GFX3D_H
#define NATIVE_GFX3D_H
#include "pp_rt.h"
#include "native/types.h"
#include "native/gu_types.h"
#include "native/gbi.h"

#define GFX3D_MTX_OFFSET 1728u                  /* the matrix area inside a frame block */
#define GFX3D_CMD_OFFSET 40128u                 /* the command area inside a frame block */
#define GFX3D_CMDS 4000                         /* commands of the area: 32000 bytes / 8 */

/* the head of a frame block as the renderer lays it out (the byte layout of the N64 block, no padding): one viewport, one vertex (the view's light
 * direction), the projection and the look-at matrix of each of the four views, the look-at records of the nodes that face the camera, the identity matrix,
 * and the matrices of the scene walk (gfx_frame.mtx_cursor runs through them) */
typedef struct FrameVp { s16 scale[4]; s16 translate[4]; } FrameVp;
typedef struct FrameVtx { s16 ob[3]; u16 flag; s16 tc[2]; u8 color[4]; } FrameVtx;
typedef struct FrameHead {
    FrameVp vp[4];                                  /* +0 */
    FrameVtx vtx[4];                                /* +64 */
    GuMtx proj[4];                                  /* +128 */
    GuMtx look[4];                                  /* +384 */
    GuLookAt la[32];                                /* +640 */
    GuMtx ident;                                    /* +1664 */
    u8 mtx[GFX3D_CMD_OFFSET - GFX3D_MTX_OFFSET];    /* +1728 */
} FrameHead;
_Static_assert(sizeof(FrameVp) == 16 && sizeof(FrameVtx) == 16 && sizeof(FrameHead) == GFX3D_CMD_OFFSET, "frame head layout");

typedef struct FrameDl {
    u8 head[GFX3D_CMD_OFFSET];
    GfxCmd cmds[GFX3D_CMDS];
} FrameDl;

extern FrameDl frame_dl[2];

/* the vertex buffer of each frame (the poly list of render_view writes 16-byte vertices through vtx_cursor; 51200 bytes + 51200 * frame index) */
#define GFX3D_VTX_COUNT 3200
#define GFX3D_VTX_BYTES 51200u
extern VtxRec vtx_buffer[2][GFX3D_VTX_COUNT];

/* NEW (online): the wide frame blocks. The original's blocks hold the frames of the races the original sets up; a host's match (16 cars, up to four local
 * views) and the high-quality view detail (render/view_detail.h: longer LOD switch and draw distances) draw more than they hold. Those frames are built in
 * a wide block instead: an original block (the same head, the first 4000 commands at the same offsets), the command area going on past it, then more
 * matrices, look-at records, a vertex buffer and a 2D list of its own. The wide blocks have no place in the console's 8 MB: their address words lie above it (res_typed.c), where the
 * renderer's page store reaches (render/rdl.h RDL_MEM_SPACE). The sizes are the peaks a frame reached (tools/rollback/dl_peak.c over every venue with
 * 16 cars, 4 views and the high-quality detail), with headroom. */
/* peak of a frame over every venue, 1 to 4 views, 16 cars, the ROM's and the high-quality detail, 1800 fields each (the peaks of the tools'
 * table): 8174 commands (the obstacle course, 4 views, high quality), 834 matrices, 64 look-at records, 992 vertices, 2023 2D commands; each area
 * holds about twice that or more */
#define GFX3D_WIDE_CMDS 16000                   /* commands of a wide block's command area (the original block's 4000 first) */
#define GFX3D_WIDE_MORE_MTX 1400                /* matrices past the head's GFX3D_HEAD_MTX: 2000 in all */
#define GFX3D_WIDE_MORE_LOOKAT 96               /* look-at records past the head's GFX3D_HEAD_LOOKAT (the nodes that face the camera): 128 in all */
#define GFX3D_WIDE_VTX 4096                     /* vertices of a wide block's own vertex buffer */
#define GFX2D_WIDE_CMDS 4800                    /* commands of a wide frame's 2D (HUD) list, which the original keeps in dl_buffers (2400 each) */
#define GFX3D_HEAD_LOOKAT 32                    /* the look-at records of a head (FrameHead.la) */
#define GFX3D_HEAD_MTX ((GFX3D_CMD_OFFSET - GFX3D_MTX_OFFSET) / 64u)   /* the matrices of a head's matrix area (600) */

typedef struct FrameDlWide {
    FrameDl base;                                       /* laid out as an original block */
    GfxCmd more_cmds[GFX3D_WIDE_CMDS - GFX3D_CMDS];     /* the command area goes on from base.cmds */
    GuMtx more_mtx[GFX3D_WIDE_MORE_MTX];                /* the scene walk's matrices once the head's area is full */
    GuLookAt more_la[GFX3D_WIDE_MORE_LOOKAT];           /* the look-at records once the head's are taken */
    VtxRec vtx[GFX3D_WIDE_VTX];                         /* the frame's vertex buffer (vtx_buffer[frame] of an original block) */
    GfxCmd cmds_2d[GFX2D_WIDE_CMDS];                    /* 2D list ui_dl_index of a wide frame (gfx2d.h gfx2d_list_buffer) */
} FrameDlWide;
_Static_assert(__builtin_offsetof(FrameDlWide, more_cmds) == sizeof(FrameDl), "a wide block's command area is one run of commands");

extern FrameDlWide frame_dl_wide[2];

/* The frame being built (frontend/gfx_frame_begin.c), from the block gfx_frame.block names: its command area, the matrix slot for the next matrix
 * of the scene walk and its vertex buffer. The commands stop short of the area's end (GFX3D_TAIL_CMDS: the closing commands frame_task_submit
 * appends, gfx3d_close); a list that reaches that point gets G_ENDDL there and every later command of the frame is dropped (logged once per run).
 * A full matrix area gives NULL (the scene walk skips the node), so do full look-at records (the node is not drawn), and a full vertex buffer a
 * poly record that is not drawn. */
#define GFX3D_TAIL_CMDS 3
/* whether the frame's list takes a command at `slot` (a cursor into a frame block's command area): 1 when it does, 0 when the list is full (the
 * command is dropped); a cursor outside every frame block faults */
int gfx3d_list_takes(GfxCmd *slot);
/* one of the closing commands of the frame (frame_task_submit: the 2D list's call, the full sync, the end), which may use the tail */
void gfx3d_close(GfxCmd **cursor, u32 w0, u32 w1);
/* the matrix the scene walk fills next (gfx_frame.mtx_cursor, moved on into a wide block's more_mtx), NULL when the frame has none left */
GuMtx *gfx3d_matrix_slot(void);
/* the look-at record of the frame's next node that faces the camera (track_render.lookat_count of them are taken), NULL when none is left */
GuLookAt *gfx3d_lookat_slot(void);
/* the frame's vertex buffer (vtx_cursor starts there), and whether `count` more vertices fit at vtx_cursor */
VtxRec *gfx3d_frame_vertices(void);
int gfx3d_vertex_room(s32 count);

#include "native/frame_peaks.h"   /* the areas' peaks (gfx_frame_peaks) */

/* append one command at the cursor */
static inline void gfx3d_emit(u32 w0, u32 w1)
{
    gfx_emit(&gfxp, w0, w1);
}

/* append one command whose second word is the address of an object (NULL: 0): a matrix, a viewport, a sub-list */
static inline void gfx3d_emit_ptr(u32 w0, const void *target)
{
    gfx3d_emit(w0, gfx_address_of(target));
}
#endif
