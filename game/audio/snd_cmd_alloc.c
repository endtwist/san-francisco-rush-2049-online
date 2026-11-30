/*
 * snd_cmd_alloc — takes a free command block from the sound command pool.
 *
 * snd_cmd_pool holds 128 blocks; a block is free when its `used` flag is 0. The first free block is marked busy, its id is set to -1 (the
 * marker that tells the sound thread a message is a command and not a scheduler tick), and it is returned. Returns NULL when all are busy.
 * The sound thread clears the busy flag once it has executed the command.
 * NEW (the online version): the blocks in use go into the pool peaks, and a full pool is counted and logged once (native/pool_peaks.h); every
 * caller posts nothing when it gets NULL.
 *
 * ROM: 0x80091B00 (168 bytes)
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "native/pool_peaks.h"
/* length of a native array (declared in game/native/types.h) */
#define MX_COUNT(a) ((s32)(sizeof(a) / sizeof((a)[0])))

/* First free block of the command pool, marked busy; NULL when all 128 are busy. */
SndCmdSlot *snd_cmd_alloc(void)
{
    s32 i;
    s32 first_free = -1;
    s32 used = 0;
    u32 capacity = pool_limited(POOL_SOUND_CMDS, (u32)MX_COUNT(snd_cmd_pool));

    for (i = 0; i < MX_COUNT(snd_cmd_pool); i++) {
        if (ARRAY_AT(snd_cmd_pool, i).used != 0)
            used++;
        else if (first_free < 0)
            first_free = i;
    }
    if (first_free < 0 || (u32)used >= capacity) {
        pool_ran_out(POOL_SOUND_CMDS, capacity);
        return NULL;
    }
    ARRAY_AT(snd_cmd_pool, first_free).used = 1;
    ARRAY_AT(snd_cmd_pool, first_free).id = -1;
    pool_peaks_note(POOL_SOUND_CMDS, (u32)used + 1, capacity);
    return &ARRAY_AT(snd_cmd_pool, first_free);
}
