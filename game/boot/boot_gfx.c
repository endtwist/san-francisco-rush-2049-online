/*
 * boot_gfx — the voice manager start-up: the sound command lock, the audio start-up, the sound command thread and the source and event pools.
 *
 * voice_manager_start (the registry name; the decomp calls it hud_setup) sets up the
 * sound command lock (snd_mutex_create), the audio start-up (audio_init), the sound command thread (id 10,
 * entry sound_cmd_thread, priority 10) and the task and command pools. Its arguments are as every
 * caller passes them (game_late_init and the state change code): (32, 16, 16, 5, 64, 1.0, 200.0, 0)
 * or (8, 8, 0, 0, 0, 1.0, 200.0, 0); the first three are used as u8 and the last four go
 * on to snd_listener_voice_pools_init unchanged.
 *
 * Native: the voice limits, the command pool, the lock flag, the list headers and the counters are the model's members; the
 * pools are heap blocks made with the game's allocator as arrays of the model's records (SndNode for a source slot,
 * EventNode for an event slot: heap_alloc_records); the thread is a platform handle started from its entry function (service_queues.h).
 *
 * NEW (the online version): a race of more cars than the original's 6, or any online match (view_pass_isolation, set before the boot), has
 * more sound sources (sound_source_capacity): the original's pool runs out with 16 cars, and a sound the pool cannot hold is not played
 * (snd_play). Every peer of a match makes the same pool at the same point of its boot. A local game of the original's cars has the original's pool.
 *
 * ROM: 0x800C8B8C  voice_manager_start
 */
#include "native/service_queues.h"
#include "native/event.h"
#include "native/heap.h"
#include "native/view_pass.h"
#include "race/race_seats.h"
void heap_block_use_count_adjust(void *payload, s32 decrement);
void audio_init(u32 a0, u32 a1, u32 a2);
void pp_snd_listener_voice_pools_init(s32 numA, s32 numB, f32 arg2, f32 arg3, s32 arg4);
s32 pp_highest_set_bit(s32 arg0);
void voice_manager_shutdown(void);
void sound_cmd_thread(void *arg);       /* audio/sound_cmd_thread.c */
s32 snd_priority_cmp(SndPriorityNode *arg0, SndPriorityNode *arg1);   /* audio/snd_priority_cmp.c: the priority tree's comparison */
void snd_mutex_create(void);   /* game/native/host.c: the sound command lock (one token) */

#define SOURCE_SIZE 0x44u          /* a sound source slot (SndNode) */
#define EVENT_SIZE 0x3Cu           /* a sound event slot (EventNode) */
#define EVENT_COUNT 6


#define PRIORITY_NODE_SIZE 12u     /* a priority tree node (SndPriorityNode) */

/* the sound sources of a race of up to 16 cars in up to 4 views (NEW, online): measured peak 91 (tools/rollback/dl_peak.c: 16 cars, every venue,
 * 1-4 views, HQ off/on; the original's 96 ran out on track 6). A power of two, so the handle's index mask names no slot past the table
 * (snd_node_slot_tag). */
#define MATCH_SOUND_SOURCES 256

/* the sound sources the voice manager makes: the original's count, or MATCH_SOUND_SOURCES for a race of more than the original's cars or an
 * online match */
static s32 sound_source_capacity(s32 original)
{
    if (!view_pass_isolation && race_car_slots() <= ORIGINAL_RACE_CARS)
        return original;
    return original > MATCH_SOUND_SOURCES ? original : MATCH_SOUND_SOURCES;
}

/* the original's count: twice the voices, at most 64, and at least the voices plus the extra sources */
static s32 original_sound_sources(s32 voices, s32 extra)
{
    s32 capacity = voices << 1;

    capacity = capacity < 0x40 ? capacity : 0x40;
    return voices + extra < capacity ? capacity : voices + extra;
}

/* the four list headers the sound system starts empty (a header is the game's list record: indirect, doubly linked, count, head, tail);
 * the model holds each header as the pieces its accessors reached */
static void free_list_init(void)
{
    snd_free_list.doubly = 1;
    snd_free_list.indirect = 0;
    snd_free_list.head = NULL;
    snd_free_list.tail = NULL;
    snd_free_list.count = 0;
}

static void playing_list_init(void)
{
    snd_playing_list.doubly = 1;
    snd_playing_list.indirect = 0;
    snd_playing_list.head = NULL;
    snd_playing_list.tail = NULL;
    snd_playing_list.count = 0;
}

static void wait_list_init(void)
{
    snd_wait_list.doubly = 1;
    snd_wait_list.indirect = 0;
    snd_wait_list.head = NULL;
    snd_wait_list.tail = NULL;
    snd_wait_list.count = 0;
}

static void event_free_list_init(void)
{
    event_free_list.doubly = 1;
    event_free_list.indirect = 0;
    event_free_list.head = NULL;
    event_free_list.tail = NULL;
    event_free_list.count = 0;
}

static void event_list_init(void)
{
    event_list.doubly = 1;
    event_list.indirect = 0;
    event_list.head = NULL;
    event_list.tail = NULL;
    event_list.count = 0;
}

void voice_manager_start(u32 a0, u32 a1, u32 a2, u32 a3, u32 s4, f32 f5, f32 f6, u32 s7)
{
    u32 n1 = a1 & 0xFF, n2 = a2 & 0xFF;
    s32 was_running = 0;
    if (snd_manager.running != 0) {
        was_running = 1;
        if ((u32)snd_manager_request.voice_limit == n1 && snd_manager_request_sequenced == n2 &&
            snd_sources.capacity == sound_source_capacity(snd_sources.capacity))   /* NEW (online): a pool made before a match grew is made again */
            return;
        voice_manager_shutdown();
    }
    snd_manager_request.voice_limit = (s32)n1;
    snd_manager_request_sequenced = n2;
    for (s32 c = 0; c < 128; c++)
        snd_cmd_pool[c].used = 0;
    if (snd_lock_created == 0) {
        snd_lock_created = 1;
        snd_mutex_create();
    }
    audio_init(a0 & 0xFF, n1, n2);
    if (!was_running) {
        osCreateThread(service_thread(SERVICE_THREAD_SND_CMD), 10, sound_cmd_thread, NULL, NULL, 10);
        osStartThread(service_thread(SERVICE_THREAD_SND_CMD));
    }
    snd_sources.capacity = sound_source_capacity(original_sound_sources(snd_manager_request.voice_limit, (s32)s4));
    SndNode *pool = heap_alloc_records(NULL, SID_SndNode, (u32)snd_sources.capacity, SOURCE_SIZE);
    snd_sources.table = pool;
    heap_block_use_count_adjust(snd_sources.table, 0);
    s32 n = snd_sources.capacity;
    free_list_init();
    playing_list_init();
    wait_list_init();
    snd_priority_tree.nodes = heap_alloc_records(NULL, SID_SndPriorityNode, (u32)n, PRIORITY_NODE_SIZE);
    heap_block_use_count_adjust(snd_priority_tree.nodes, 0);
    priority_tree.cmp = snd_priority_cmp;
    priority_tree.root = NULL;
    priority_tree.count = 0;
    snd_cmds.stop_count = 0;
    snd_cmds.start_count = 0;
    s32 i = 0;
    s32 vcount = snd_sources.capacity;
    if (vcount > 0) {
        do {
            SndNode *source = &pool[i];
            source->tag = (u32)i;
            pp_list_insert_before((HostList *)&snd_free_list, source, snd_free_list.head);
            i++;
            source->owner_list = &snd_free_list;
            vcount = snd_sources.capacity;
        } while (i < vcount);
        i = 0;
    }
    s32 sh = pp_highest_set_bit(vcount);
    s32 lim = 1 << sh;
    snd_handle.serial_shift = sh;
    if (lim < snd_sources.capacity) {
        sh = sh + 1;
        lim = 1 << sh;
        snd_handle.serial_shift = sh;
    }
    snd_handle.index_mask = lim - 1;
    EventNode *pool3 = heap_alloc_records(NULL, SID_EventNode, EVENT_COUNT, EVENT_SIZE);
    events.pool = pool3;
    heap_block_use_count_adjust(events.pool, 0);
    event_free_list_init();
    event_list_init();
    for (; i != EVENT_COUNT; i++) {
        EventNode *slot = &pool3[i];
        slot->handle = (u32)i;
        slot->busy = 1;
        slot->active = 0;
        pp_list_insert_before((HostList *)&event_free_list, slot, event_free_list.head);
    }
    pp_snd_listener_voice_pools_init(a3, s4, f5, f6, s7);
    snd_manager.running = 1;
}
