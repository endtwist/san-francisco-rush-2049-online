/*
 * hw_task_submit — MusyX hardware layer: sends the frame's commands to the
 * mixer.
 *
 * If `count` is not 0, writes the audio OSTask of the hardware layer (hw.task_*, the original's task at hw + 0x2F0): type 2, flags 0, the audio
 * microcode's boot / code / data sections, the command list (data_ptr: the address of `commands`) and its block count (data_size), hands it to
 * the submit hook (snd_hook_0, which the sound hook table always sets to audio_task_submit: the task record goes to the scheduler, which runs it
 * on the RSP, here the host mixer, and sends its reply to the audio reply queue) and sets the task-pending flag hw.task_pending, which
 * hw_task_wait answers by receiving that reply. The original writes the command blocks back from the data cache first; native memory has none.
 *
 * ROM: 0x80011910 (208 bytes)
 * Native: the blocks of a command buffer are records of their own; they are gathered here into one run (task_blocks), the AudioTask the
 * scheduler's RSP start hands the host mixer (hw_task_rsp_run).
 */
#include "native/types.h"
#include "native/platform.h"
#include "musyx_native.h"
#include "musyx.h"

void audio_task_submit(void);

#define AUDIO_UCODE_BOOT 0x80027DD0u         /* origin: the boot microcode (its first instruction) */
#define AUDIO_UCODE_BOOT_END 0x80027EA0u     /* origin: the end of the boot microcode */
#define AUDIO_UCODE 0x8002A050u              /* origin: the audio microcode text */
#define AUDIO_UCODE_DATA 0x8002E210u         /* origin: the audio microcode data */

/* The blocks of a command buffer are the AudioBlock records of its heap block (2576 bytes apart in the original), which the AudioTask names as a run of
 * `blocks` AudioBlocks: the frame's blocks are handed on as one. The
 * run is taken when the task is submitted: the next frame builds into the other buffer, and the task runs before the next submission (hw_task_wait). */
#define HW_TASK_MAX_BLOCKS 16
static AudioBlock task_blocks[HW_TASK_MAX_BLOCKS];

/* NEW (online, race/view_state.h): the blocks of the view's sound */
void hw_task_blocks_region(const void **p, size_t *n)
{
    *p = task_blocks;
    *n = sizeof task_blocks;
}

void hw_task_submit(const AudioBlock *commands, u16 count)
{
    if (count != 0) {
        u32 k;

        hw.task_type = 2;
        hw.task_flags = 0;
        hw.task_ucode_boot = AUDIO_UCODE_BOOT;
        hw.task_ucode_boot_size = AUDIO_UCODE_BOOT_END - AUDIO_UCODE_BOOT;
        hw.task_ucode = AUDIO_UCODE;
        hw.task_ucode_size = 4096;
        hw.task_ucode_data = AUDIO_UCODE_DATA;
        hw.task_ucode_data_size = 2048;
        hw.task_data_ptr = commands;
        hw.task_data_size = count;
        MX_CHECK(count - 1, task_blocks);
        for (k = 0; k < count; k++)
            task_blocks[k] = commands[k];   /* the blocks of the command list the task names (the caller's hw.sfd_current: the records of the buffer) */
        audio_task_submit();
        hw.task_pending = 1;
    }
}

/* The RSP part of an audio task (osSpTaskStartGo of type 2, game/native/hw.c): the host mixer runs the command run gathered at the submission,
 * data_size blocks of it. */
void hw_task_rsp_run(const OSScTask *task)
{
    AudioTask run;

    run.commands = task_blocks;
    run.blocks = task->data_size;
    audio_task_hand_off(&run);
}
