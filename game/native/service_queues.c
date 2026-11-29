/*
 * service_queues.c -- the queue and thread objects of service_queues.h: one OSMesgQueue with its slot buffer per queue, one OSThread per thread.
 */
#include <string.h>
#include "native/service_queues.h"

typedef struct QueueSlots { OSMesgQueue queue; OSMesg *slots; int32_t count; } QueueSlots;

static OSMesg slots_audio_reply[1];
static OSMesg slots_audio_client[8];
static OSMesg slots_ai_event[4];
static OSMesg slots_dma[1];
static OSMesg slots_snd_cmd[128];
static OSMesg slots_si_event[8];
static OSMesg slots_rumble[1];
static OSMesg slots_frame_request[60];
static OSMesg slots_frame_reply[8];
static OSMesg slots_loader_lock[1];
static OSMesg slots_loader_request[1];

static QueueSlots queues[SERVICE_QUEUE_COUNT] = {
    [SERVICE_QUEUE_AUDIO_REPLY] = { .slots = slots_audio_reply, .count = 1 },
    [SERVICE_QUEUE_AUDIO_CLIENT] = { .slots = slots_audio_client, .count = 8 },
    [SERVICE_QUEUE_AI_EVENT] = { .slots = slots_ai_event, .count = 4 },
    [SERVICE_QUEUE_DMA] = { .slots = slots_dma, .count = 1 },
    [SERVICE_QUEUE_SND_CMD] = { .slots = slots_snd_cmd, .count = 128 },
    [SERVICE_QUEUE_SI_EVENT] = { .slots = slots_si_event, .count = 8 },
    [SERVICE_QUEUE_RUMBLE] = { .slots = slots_rumble, .count = 1 },
    [SERVICE_QUEUE_FRAME_REQUEST] = { .slots = slots_frame_request, .count = 60 },
    [SERVICE_QUEUE_FRAME_REPLY] = { .slots = slots_frame_reply, .count = 8 },
    [SERVICE_QUEUE_LOADER_LOCK] = { .slots = slots_loader_lock, .count = 1 },
    [SERVICE_QUEUE_LOADER_REQUEST] = { .slots = slots_loader_request, .count = 1 },
};

static OSThread threads[SERVICE_THREAD_COUNT];
static FrameMsg frame_request;

void service_queue_region(ServiceQueueId id, const void **p, size_t *n)
{
    *p = &queues[id].queue;
    *n = sizeof queues[id].queue;
}

void service_queue_slots_region(ServiceQueueId id, const void **p, size_t *n)
{
    *p = queues[id].slots;
    *n = (size_t)queues[id].count * sizeof(OSMesg);
}

FrameMsg *frame_request_msg(void)
{
    return &frame_request;
}

/* the entry's .bss clear on a reset (boot/boot_spine.c bsp_entry): the queues and threads whose records the original keeps in the boot .bss
 * (original's 0x8002E8E0 .. 0x80086A50) to zero, with the slots that lie there: the frame request / reply queues (0x8002ECF8 / 0x8002ECC0, their slots after
 * them), the loader lock (original's 0x80035440, slot 0x8002F180), the SI event queue (0x80035458; its slots are in the game .bss) and the AI event queue
 * (original's 0x800381F8, slots 0x80038210); every thread of the table (0x80035260, 0x800350B0, 0x80038040, 0x80034F00, 0x800349F0). The units that own them
 * make them again. */
void service_queues_bss_clear(void)
{
    static const ServiceQueueId in_bss[] = { SERVICE_QUEUE_FRAME_REQUEST, SERVICE_QUEUE_FRAME_REPLY, SERVICE_QUEUE_LOADER_LOCK, SERVICE_QUEUE_SI_EVENT, SERVICE_QUEUE_AI_EVENT };
    for (unsigned i = 0; i < sizeof in_bss / sizeof in_bss[0]; i++) {
        service_queue_zero(&queues[in_bss[i]].queue);
        if (in_bss[i] != SERVICE_QUEUE_SI_EVENT) memset(queues[in_bss[i]].slots, 0, (size_t)queues[in_bss[i]].count * sizeof(OSMesg));
    }
    for (int t = 0; t < SERVICE_THREAD_COUNT; t++) kernel_thread_zero(&threads[t]);
}

OSMesgQueue *service_queue(ServiceQueueId id)
{
    return &queues[id].queue;
}

void service_queue_create(ServiceQueueId id)
{
    osCreateMesgQueue(&queues[id].queue, queues[id].slots, queues[id].count);
}

OSThread *service_thread(ServiceThreadId id)
{
    return &threads[id];
}

void (*snd_cmd_posted_hook)(void);

void osScAddClient(OSSched *sc, OSScClient *client, OSMesgQueue *queue);   /* boot/boot_sched.c */

void sched_add_client(OSScClient *client, OSMesgQueue *queue)
{
    osScAddClient(&sched, client, queue);
}

OSScClient *sched_clients(void)
{
    return sched.client_list;
}
