/*
 * sync_entry_register — queues a sync-entry sound command.
 *
 * Takes the sound lock, allocates a type-0 sound command that holds
 * arg0 and the byte arg1, and posts it to the sound command queue.
 *
 * ROM: 0x800C9194 (124 bytes)
 */
#include "native/mutexes.h"
SndCmdSlot * snd_cmd_alloc(void);

void pp_sync_entry_register(s32 arg0, s32 arg1);

void pp_sync_entry_register(s32 arg0, s32 arg1)
{
    SndCmdSlot *cmd;

    mutex_take(MUTEX_SOUND);
    cmd = snd_cmd_alloc();
    if (cmd == NULL) {   /* NEW (online): the command pool is full: nothing is posted */
        mutex_give(MUTEX_SOUND);
        return;
    }
    cmd->kind = 0;
    cmd->value = (u32)arg0;
    cmd->arg_word = (cmd->arg_word & 0x00FFFFFFu) | ((u32)(u8)arg1 << 24);    /* a byte store: the high byte of the big-endian word */
    mutex_give(MUTEX_SOUND);
    snd_cmd_send(cmd);
}
