/*
 * snd_params_set — posts sound command 4 (update parameters) for a handle.
 *
 * x, y, z and w are the new values of the node's four float parameters (pos_x, pos_y, pos_z, pos_w). A value of -2.0 means "leave
 * unchanged", and so does a value equal to the current one. If at least one parameter really changes, a command block with opcode 4 is
 * allocated naming the node and carrying the four values (-2.0 for the unchanged ones), the node's pending-command count is incremented, and the
 * block is sent to the sound thread's queue. The callers take the command lock; a stale handle posts nothing.
 *
 * ROM: 0x80091CA4 (440 bytes)
 */
#include "native/types.h"
#include "native/snd.h"
#include "native/mutexes.h"

SndNode *snd_handle_lookup(s32 h);   /* audio/snd_handle_lookup.c */
SndCmdSlot *snd_cmd_alloc(void);     /* audio/snd_cmd_alloc.c */

void snd_params_set(s32 h, f32 x, f32 y, f32 z, f32 w)
{
    SndCmdSlot *m = NULL;
    SndNode *node = snd_handle_lookup(h);
    if (node != NULL) {
        if ((x != -2.0f && x != node->pos_x) || (y != -2.0f && y != node->pos_y) || (z != -2.0f && z != node->pos_z) ||
            (w != -2.0f && w != node->pos_w)) {
            m = snd_cmd_alloc();
            if (m == NULL) {   /* NEW (online): the command pool is full: the change is not posted */
                mutex_give(MUTEX_SOUND);
                return;
            }
            m->kind = 4;
            m->node = node;
            node->msg_count = (u8)(node->msg_count + 1);
            m->value = f32_to_bits((x != -2.0f && x != node->pos_x) ? x : -2.0f);
            m->f8 = (y != -2.0f && y != node->pos_y) ? y : -2.0f;
            m->f12 = (z != -2.0f && z != node->pos_z) ? z : -2.0f;
            m->f16 = (w != -2.0f && w != node->pos_w) ? w : -2.0f;
        }
    }
    if (m != NULL)
        snd_cmd_send(m);
}
