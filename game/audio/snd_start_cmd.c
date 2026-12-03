/*
 * snd_start_cmd — starts a sound effect with explicit parameters and returns its handle.
 *
 * Same as snd_play except for the start parameters: x is clamped to 0..1 (volume), y and z to -1..1 (y is the pan); the sound thread copies x,
 * y and z to the node's parameters. Under the sound command lock it allocates a node and a command block with opcode 2, fills them (see
 * snd_play: sound_index and owner_slot keys, base_priority, value, state, looped from sound_looped_flags, snd_looped.h), sends the block to the sound
 * thread's queue and returns the node's handle.
 *
 * NEW (the online version): with no free command block or sound source the sound is not played: the handle is -1, the original's "no sound",
 * which the sound calls on a handle (snd_free, snd_params_set, ...) pass over. The original wrote through the NULL. Nor while snd_quiet is
 * set (another player's car's own sounds, native/snd.h).
 *
 * ROM: 0x800D5C90 (468 bytes)
 */
#include "pp_rt.h"
#include "native/types.h"
#include "audio/snd_looped.h"
#include "native/mutexes.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/bits.h"
#include "native/sndnode.h"
#include "native/snd.h"
#include <string.h>
SndCmdSlot * snd_cmd_alloc(void);

u32 snd_start_cmd(u32 index, u32 other, u32 value, u8 mode, f32 x, f32 y, f32 z)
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
    object->f8 = lib_clampf(x, 0.0f, 1.0f);
    object->f12 = lib_clampf(y, -1.0f, 1.0f);
    object->f16 = lib_clampf(z, -1.0f, 1.0f);
    result = node->tag;
    mutex_give(MUTEX_SOUND);
    snd_cmd_send(object);
    return result;
}
