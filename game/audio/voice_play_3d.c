/*
 * voice_play_3d — starts a positioned (3D) voice and returns its handle.
 *
 * Returns -1 if the voice-manager buffer is not set up or no voice entity is free. Otherwise, under the sound command lock: takes an entity
 * (voice_entity_alloc) and stores the position (3 floats at pos), the volume and two pan values clamped to 0..1; takes a command from the pool
 * (kind 2, carrying value) and a sound node (snd_node_alloc; index, other, mode, looped from sound_looped_flags, snd_looped.h); links node and entity; the
 * node's tag is the handle returned and also stored in the entity. After unlocking, posts the command to the sound thread queue, then locks
 * again and inserts the entity into the active list if it was not already active. The a1 and a3 arguments are not used.
 *
 * ROM: 0x800AED64 (636 bytes)
 */
#include "pp_rt.h"
#include "native/types.h"
#include "audio/snd_looped.h"
#include "native/mutexes.h"
#include "native/layout.h"
#include "native/host.h"
#include "native/array_bounds.h"
#include "native/sndnode.h"
#include "native/snd.h"
#include <string.h>

VoiceEntity *voice_entity_alloc(void);   /* audio/voice_entity_alloc.c */
SndCmdSlot *snd_cmd_alloc(void);         /* audio/snd_cmd_alloc.c */

s32 voice_play_3d(const f32 *pos, u32 a1, f32 volume, f32 a3, f32 x, f32 y, u32 index, u32 other, u32 value, u8 mode)
{
    VoiceEntity *cam;
    SndCmdSlot *object;
    SndNode *node;
    u32 result;

    (void)a1;
    (void)a3;
    if (snd_start_trace != NULL)
        snd_start_trace(index, other, SND_TRACE_VOICE);
    if (snd_buffers.voice_manager == 0)
        return -1;
    snd_mutex_take();
    cam = voice_entity_alloc();
    if (cam == NULL) {
        snd_mutex_give();
        return -1;
    }
    cam->x = pos[0];
    cam->y = pos[1];
    cam->z = pos[2];
    cam->volume = volume;
    cam->gain_near = x < 0.0f ? 0.0f : (1.0f < x ? 1.0f : x);
    cam->gain_far = y < 0.0f ? 0.0f : (1.0f < y ? 1.0f : y);
    cam->f36 = 1.0f;
    object = snd_cmd_alloc();
    node = object != NULL ? snd_node_alloc() : NULL;
    if (node == NULL) {   /* NEW (online): no command block or sound source: the entity back to its free list, no voice */
        if (object != NULL)
            object->used = 0;
        pp_list_insert_before((HostList *)&voice_entity_free_list, cam, voice_entity_free_list.head);
        cam->active = 1;
        snd_mutex_give();
        return -1;
    }
    object->kind = 2;
    object->value = value;
    object->node = node;
    node->mode = 1;
    node->sound_index = index;
    node->owner_slot = other;
    node->base_priority = mode;
    node->state_s32 = 1;
    node->paused_u8 = 0;
    node->msg_count = 1;
    node->looped = snd_looped_flag(index);
    object->f8 = 0.0f;
    object->f12 = 0.0f;
    object->f16 = -2.0f;
    node->camera = cam;
    result = cam->tag = node->tag;
    snd_mutex_give();
    snd_cmd_send(object);
    snd_mutex_take();
    if (cam->active == 0) {
        pp_list_insert_before((HostList *)&voice_entity_active_list, cam, voice_entity_active_list.head);
        cam->queued = 1;
    }
    snd_mutex_give();
    return (s32)result;
}
