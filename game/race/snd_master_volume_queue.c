/*
 * snd_master_volume_queue — queues a sound command that sets blend and amount.
 *
 * Takes the sound lock, allocates a type-10 sound command with blend
 * (clamped to 0 to 1) and amount (floored at 0) and the two small ids first and
 * second, and posts it to the sound command queue. The race state's music
 * fade calls it with blend 0.0 and amount 3.0.
 *
 * ROM: 0x800C9210 (204 bytes)
 */
#include "native/mutexes.h"
SndCmdSlot * snd_cmd_alloc(void);

void pp_snd_master_volume_queue(f32 blend, f32 amount, s32 first, s32 second);

static u32 f32_bits(f32 v)
{
    u32 b;
    memcpy(&b, &v, sizeof b);
    return b;
}

void pp_snd_master_volume_queue(f32 blend, f32 amount, s32 first, s32 second)
{
    SndCmdSlot *cmd;

    mutex_take(MUTEX_SOUND);
    cmd = snd_cmd_alloc();
    if (cmd == NULL) {   /* NEW (online): the command pool is full: nothing is posted */
        mutex_give(MUTEX_SOUND);
        return;
    }
    cmd->kind = 10;
    if (blend < 0.0f)
        cmd->value = f32_bits(0.0f);
    else
        cmd->value = f32_bits(blend > 1.0f ? 1.0f : blend);
    cmd->arg_word = f32_bits(amount < 0.0f ? 0.0f : amount);
    cmd->arg_first = (s8)first;
    cmd->arg_second = (s8)second;
    mutex_give(MUTEX_SOUND);
    snd_cmd_send(cmd);
}
