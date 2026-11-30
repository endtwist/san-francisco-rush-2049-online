/*
 * snd_free — posts sound command 6 (free sound) for a sound handle.
 *
 * Under the sound command lock it looks the handle up (snd_handle_lookup); if it is live it allocates a command block with opcode 6 naming the
 * node, and increments the node's pending-command count. After releasing the lock the block is sent to the sound thread's command queue. A
 * stale or -1 handle posts nothing.
 *
 * ROM: 0x80091C04 (160 bytes)
 */
#include "native/types.h"
#include "native/mutexes.h"
#include "native/sndcmd.h"

SndNode *snd_handle_lookup(s32 h);   /* audio/snd_handle_lookup.c */
SndCmdSlot *snd_cmd_alloc(void);                /* audio/snd_cmd_alloc.c */

void snd_free(s32 h)
{
    SndCmdSlot *m = NULL;
    SndNode *node;
    mutex_take(MUTEX_SOUND);
    node = snd_handle_lookup(h);
    if (node != NULL) {
        m = snd_cmd_alloc();
        if (m != NULL) {   /* NEW (online): a full command pool posts nothing */
            m->kind = 6;
            snd_cmd_set_node(m, node);
            node->msg_count = (u8)(node->msg_count + 1);
        }
    }
    mutex_give(MUTEX_SOUND);
    if (m != NULL)
        snd_cmd_send(m);
}
