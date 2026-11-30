/*
 * snd_node_alloc — takes a sound node from the free list and activates it.
 *
 * Removes the first node of the free list (snd_free_list) and gives it a new tag (the sound handle): the running counter
 * snd_serials.source_serial shifted left by snd_handle.serial_shift, or'ed with the node's old index bits (snd_handle.index_mask). The counter
 * wraps back to 1 when it reaches the largest value that still fits. The node's fields are reset (camera NULL, position 0.0, start -1.0, pos_w
 * 1.0), it is moved to the head of the waiting list (snd_wait_list), and it is returned. An empty free list gives NULL and changes nothing.
 * NEW (the online version): the sources in use go into the pool peaks, and an empty free list is counted and logged once (native/pool_peaks.h).
 *
 * ROM: 0x80092278 (232 bytes)
 */
#include "native/types.h"
#include "native/sndnode.h"
#include "native/pool_peaks.h"

SndNode *snd_node_alloc(void)
{
    SndNode *node = snd_free_list.head;
    u32 capacity = pool_limited(POOL_SOUND_SOURCES, (u32)snd_sources.capacity);

    if (node == NULL || (u32)(snd_sources.capacity - snd_free_list.count) >= capacity) {
        pool_ran_out(POOL_SOUND_SOURCES, capacity);
        return NULL;
    }
    node->tag = ((u32)snd_serials.source_serial << ((u32)snd_handle.serial_shift & 31)) | (node->tag & (u32)snd_handle.index_mask);
    if (snd_serials.source_serial >= (~(u32)snd_handle.index_mask >> (((u32)snd_handle.serial_shift + 1) & 31)))
        snd_serials.source_serial = 1;
    else
        snd_serials.source_serial = snd_serials.source_serial + 1;
    node->camera = NULL;
    node->pos_x = 0.0f;
    node->pos_y = 0.0f;
    node->pos_z = 0.0f;
    node->start = -1.0f;
    node->pos_w = 1.0f;
    pp_list_remove((HostList *)&snd_free_list, node);
    pp_list_insert_before((HostList *)&snd_wait_list, node, snd_wait_list.head);
    node->owner_list = &snd_wait_list;
    pool_peaks_note(POOL_SOUND_SOURCES, (u32)(snd_sources.capacity - snd_free_list.count), (u32)snd_sources.capacity);
    return node;
}
