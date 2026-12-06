/*
 * frame_task_submit — closes the frame's display list and submits it to the RSP.
 *
 * Runs text_cmd_queue_replay(1), ends the display list (ui_dl_end) and appends three commands to the
 * list at gfxp. It fills the graphics task record taskrec[frameidx]: display list range from the
 * frame's block, ucode and data pointers, stack, output buffer and yield buffer, the flags (0 or 2
 * depending on frame_events_pending), the reply queue (the frame request queue) and the next frame
 * buffer. It then stops and restarts the scheduler thread, increments taskcount, posts the record to
 * the scheduler's command queue and saves the tick counter in frame_ticks.
 *
 * The record is a taskrec_t (the OSTask words of the RSP interface are the 32-bit addresses of the
 * boot code, the microcode and its buffers: they are hardware words, so they stay u32 constants). The
 * display list is the renderer's byte command buffer (output to the RSP, not state): the commands go to
 * it at the write pointer gfxp, and the range handed to the RSP is the block's address and the size in
 * bytes.
 *
 * ROM: 0x800EDACC (540 bytes)
 */
#include <string.h>
#include "native/array_idx.h"
#include "native/types.h"
#include "native/gbi.h"
#include "native/gfx3d.h"
#include "native/service_queues.h"
#include "native/hw.h"
void pp_text_cmd_queue_replay(s32 arg);
GfxCmd *pp_ui_dl_end(void);


#define DL_BLOCK_OFFSET 40128u          /* the frame's display list starts this far into the block */
/* the RSP's own addresses: the microcode and its data in the boot segment, the RSP stack and yield buffers (the task record carries them as words) */
#define UCODE_BOOT 0x80027DD0u          /* origin: the boot microcode (its first instruction) */
#define UCODE_BOOT_END 0x80027EA0u      /* origin: the end of the boot microcode */
#define UCODE 0x80028CC0u               /* origin: the graphics microcode text */
#define UCODE_DATA 0x8002DDF0u          /* origin: the graphics microcode data */
#define DRAM_STACK 0x8007BA50u          /* origin: the RSP's DRAM stack */
#define OUTPUT_BUFF 0x8007CA50u         /* origin: the RDP output buffer */
#define YIELD_DATA 0x8007BE50u          /* origin: the yield buffer */

void frame_task_submit(void);

/* the RDP output size the RSP microcode leaves for the scheduler (osDpSetNextBuffer ignores it: the RDP of the platform is never busy) */
static OSScSize rdp_output_size;
/* the record for a serializer (native/kernel_view.h): the original keeps it at 0x80084A50 */
const void *frame_task_rdp_size_object(void) { return &rdp_output_size; }
/* the entry's .bss clear on a reset (boot/boot_spine.c bsp_entry): the RDP output size record (the original's 0x80084A50) to zero */
void frame_task_bss_clear(void) { memset(&rdp_output_size, 0, sizeof rdp_output_size); }

void frame_task_submit(void)
{
    OSScTask *record;
    u32 display;
    u32 block;

    gfx_stunt_map_misc.gfxp_at_submit = gfx_address_of(gfxp);
    gfx_stunt_map_misc.gfx2p_at_submit = gfx_address_of(gfx2p);
    record = &taskrec[array_idx(frameidx, 2)];
    pp_text_cmd_queue_replay(1);
    display = gfx_address_of(pp_ui_dl_end());
    gfx_frame_peaks_note();
    gfx3d_close(&gfxp, 3724541952u, display);   /* the closing commands go in even when the frame's list ran out (gfx3d.h) */
    gfx3d_close(&gfxp, 3909091328u, 0);
    gfx3d_close(&gfxp, 3741319168u, 0);
    block = gfx_address_of(gfx_frame.block) + DL_BLOCK_OFFSET;
    record->data_ptr = block;
    record->data_size = (u32)((s32)(gfx_address_of(gfxp) - block) / 8) * 8u;
    record->task_type = 1;
    record->ucode_boot = UCODE_BOOT;
    record->ucode_boot_size = (u32)((s32)(UCODE_BOOT_END - UCODE_BOOT) / 1);
    record->ucode_data_size = 2048;
    record->dram_stack = DRAM_STACK;
    record->dram_stack_size = 1024;
    if (frame_events_pending == 0)
        record->task_flags = 0;
    else
        record->task_flags = 2;
    record->ucode_data = UCODE_DATA;
    record->ucode = UCODE;
    record->rdp_buffer = OUTPUT_BUFF;
    record->rdp_size = &rdp_output_size;
    record->yield_data_ptr = YIELD_DATA;
    record->yield_data_size = 3072;
    record->next = NULL;
    record->flags = 99;
    record->reply_queue = service_queue(SERVICE_QUEUE_FRAME_REQUEST);
    record->reply_msg = &record->reply_kind;
    record->framebuffer = record->next_framebuffer;
    if (hw_gfx_task_submitted != NULL)   /* NEW: the host may record the finished frame now (native/hw.h) */
        hw_gfx_task_submitted(record);
    osStopThread(sched.thread);
    taskcount = (s16)(taskcount + 1);
    osStartThread(sched.thread);
    osSendMesg(sched.command_queue, record, OS_MESG_BLOCK);
    frame_ticks = sched.retrace_count;
}
