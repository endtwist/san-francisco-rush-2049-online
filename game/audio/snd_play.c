/*
 * snd_play — starts a sound effect and returns its handle.
 *
 * Under the sound command lock it allocates a sound node (snd_node_alloc) and a command block with opcode 2 (start sound), then fills in the
 * node: sound_index and owner_slot are the two keys used to find a duplicate, base_priority (the `mode` argument) is what snd_priority_calc uses
 * as the base priority, the state is 1, and looped is copied from sound_looped_flags[index] (snd_looped.h). The command carries `value`; the sound thread uses it
 * to decide what happens if a sound with the same index and owner is already playing: 0 starts regardless, 1 stops the old one first, 2 drops
 * the new request. Volume is 1.0 and the second and third parameters 0.0 and -2.0. The block is sent to the sound thread's queue and the
 * node's handle (its tag) is returned.
 *
 * NEW (the online version): with no free command block or sound source the sound is not played: the handle is -1, the original's "no sound",
 * which the sound calls on a handle (snd_free, snd_params_set, ...) pass over. The original wrote through the NULL. Nor while snd_quiet is
 * set (another player's car's own sounds, native/snd.h).
 *
 * ROM: 0x80092360 (292 bytes)
 */
#include "pp_rt.h"
#include "native/types.h"
#include "audio/snd_looped.h"
#include "native/mutexes.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/sndnode.h"
#include "native/snd.h"
#include <string.h>
SndCmdSlot * snd_cmd_alloc(void);

s32 snd_quiet;
void (*snd_start_trace)(u32 index, u32 owner, s32 how);

void snd_start_trace_region(const void **p, size_t *n)
{
    *p = &snd_start_trace;
    *n = sizeof snd_start_trace;
}

u32 snd_play(u32 index, u32 other, u32 value, u8 mode)
{
    SndCmdSlot *object;
    SndNode *node;
    u32 result;
    if (snd_start_trace != NULL)
        snd_start_trace(index, other, snd_quiet ? SND_TRACE_QUIET : SND_TRACE_PLAY);
    if (snd_quiet)   /* NEW (online): another player's car's own sound (native/snd.h) */
        return SND_NO_SOUND;
    mutex_take(MUTEX_SOUND);
    object = snd_cmd_alloc();
    if (object == NULL) {
        mutex_give(MUTEX_SOUND);
        return SND_NO_SOUND;
    }
    node = snd_node_alloc();
    if (node == NULL) {
        object->used = 0;   /* the block back to the pool, unposted */
        mutex_give(MUTEX_SOUND);
        return SND_NO_SOUND;
    }
    object->kind = 2;
    object->value = value;
    object->node = node;
    node->mode = 0;
    node->sound_index = index;
    node->owner_slot = other;
    node->base_priority = mode;
    node->state_s32 = 1;
    node->paused_u8 = 0;
    node->msg_count = 1;
    node->looped = snd_looped_flag(index);
    object->f8 = 1.0f;
    object->f12 = 0.0f;
    object->f16 = -2.0f;
    result = node->tag;
    mutex_give(MUTEX_SOUND);
    snd_cmd_send(object);
    return result;
}
