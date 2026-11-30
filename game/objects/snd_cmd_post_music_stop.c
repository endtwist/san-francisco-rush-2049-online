/*
 * snd_cmd_post_music_stop — queues a type 1 sound command.
 *
 * Same as snd_cmd_post_stop_all with type 1: waits on the sound queue lock,
 * allocates a command, sets its type byte to 1, releases the queue and
 * posts the command to the sound command queue.
 *
 * ROM: 0x800C87F4 (104 bytes)
 */
#include "native/mutexes.h"
SndCmdSlot *snd_cmd_alloc(void);

void pp_snd_cmd_post_music_stop(void);

void pp_snd_cmd_post_music_stop(void)
{
    SndCmdSlot *cmd;

    mutex_take(MUTEX_SOUND);
    cmd = snd_cmd_alloc();
    /* snd_cmd_alloc returns 0 when all 128 blocks are busy; the original then stores at address 2, which is no member (and snd_cmd_send posts nothing) */
    if (cmd != NULL)
        cmd->kind = 1;
    mutex_give(MUTEX_SOUND);
    snd_cmd_send(cmd);
}
