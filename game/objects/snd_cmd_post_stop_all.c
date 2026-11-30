/*
 * snd_cmd_post_stop_all — queues a type 7 sound command.
 *
 * Waits on the sound queue lock, allocates a command (snd_cmd_alloc),
 * sets its type byte to 7, releases the queue and posts the command to the
 * sound command queue.
 *
 * ROM: 0x800C878C (104 bytes)
 */
#include "native/mutexes.h"
SndCmdSlot *snd_cmd_alloc(void);

void pp_snd_cmd_post_stop_all(void);

void pp_snd_cmd_post_stop_all(void)
{
    SndCmdSlot *cmd;

    mutex_take(MUTEX_SOUND);
    cmd = snd_cmd_alloc();
    /* snd_cmd_alloc returns 0 when all 128 blocks are busy; the original then stores at address 2, which is no member (and snd_cmd_send posts nothing) */
    if (cmd != NULL)
        cmd->kind = 7;
    mutex_give(MUTEX_SOUND);
    snd_cmd_send(cmd);
}
