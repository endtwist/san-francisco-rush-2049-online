/*
 * snd_cmd_music_fade_post — posts sound command 11 with a one-byte argument.
 *
 * Takes the sound command lock (blocking), allocates a command block, sets opcode 11 and stores (s8)arg0 as the block's byte argument, gives
 * the lock back and sends the block to the sound thread's queue. The callers are the audio option handlers.
 *
 * ROM: 0x800D6E00 (116 bytes)
 */
#include "native/types.h"
#include "native/mutexes.h"
SndCmdSlot * snd_cmd_alloc(void);

void snd_cmd_music_fade_post(s32 arg0)
{
    SndCmdSlot *slot;
    mutex_take(MUTEX_SOUND);
    slot = snd_cmd_alloc();
    if (slot == NULL) {   /* NEW (online): the command pool is full: nothing is posted */
        mutex_give(MUTEX_SOUND);
        return;
    }
    slot->kind = 11;
    /* the byte argument is the high byte of the block's first payload word */
    slot->value = (slot->value & 0x00FFFFFFu) | ((u32)(u8)arg0 << 24);
    mutex_give(MUTEX_SOUND);
    snd_cmd_send(slot);
}
