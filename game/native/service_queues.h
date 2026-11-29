/*
 * service_queues.h -- the message queues and threads of the game's own services, as typed platform handles.
 *
 * The audio, sound command, DMA list, controller and rumble threads, the display and loader hand-off queues and the scheduler's
 * clients used to be named by N64 address (osCreateMesgQueue, osCreateThread).
 * Here every queue is an OSMesgQueue with its own slot buffer and every thread an OSThread of platform.h; the code passes the
 * handle by pointer (service_queue(QUEUE_...), service_thread(THREAD_...)) and a thread starts from a function pointer.
 *
 * Messages are pointers. The scheduler's retrace and pre-NMI messages are SchedMsg records (the kind in the first s16), a sound
 * command is a SndCmdSlot (its first s16, id, is -1), the display request is a FrameMsg; a queue whose message carries nothing
 * holds NULL.
 *
 * Scheduler clients: sched_add_client links an OSScClient (next client, the client's queue) at the head of the scheduler's client
 * list (osScAddClient on the scheduler record `sched`); sched_clients is the head, which the scheduler walks to send its retrace message to
 * every client's queue.
 */
#ifndef NATIVE_SERVICE_QUEUES_H
#define NATIVE_SERVICE_QUEUES_H

#include <stdint.h>
#include "native/types.h"
#include "native/platform.h"

typedef enum ServiceQueueId {
    SERVICE_QUEUE_AUDIO_REPLY,      /* reply queue of the audio scheduler task (1 slot) */
    SERVICE_QUEUE_AUDIO_CLIENT,     /* the audio thread's scheduler client queue (8) */
    SERVICE_QUEUE_AI_EVENT,         /* OS_EVENT_AI of the audio interface thread (4) */
    SERVICE_QUEUE_DMA,              /* completion queue of the DMA list thread (1) */
    SERVICE_QUEUE_SND_CMD,          /* the sound command thread's queue: scheduler retrace messages and sound commands (128) */
    SERVICE_QUEUE_SI_EVENT,         /* OS_EVENT_SI and the controller calls (8) */
    SERVICE_QUEUE_RUMBLE,           /* the rumble thread's scheduler client queue (1) */
    SERVICE_QUEUE_FRAME_REQUEST,    /* the display thread's queue: scheduler messages and frame requests (60) */
    SERVICE_QUEUE_FRAME_REPLY,      /* the display thread's frame-done replies (8) */
    SERVICE_QUEUE_LOADER_LOCK,      /* the resource loader's lock / completion queue (1) */
    SERVICE_QUEUE_LOADER_REQUEST,   /* the resource loader thread's request queue (1) */
    SERVICE_QUEUE_COUNT
} ServiceQueueId;

typedef enum ServiceThreadId {
    SERVICE_THREAD_DMA,              /* DMA list thread (id 3, priority 10) */
    SERVICE_THREAD_AUDIO,            /* audio thread (id 9, priority 9) */
    SERVICE_THREAD_AI,               /* audio interface thread (id 0, priority 122) */
    SERVICE_THREAD_SND_CMD,          /* sound command thread (id 10, priority 10) */
    SERVICE_THREAD_PAK,              /* Controller Pak / rumble thread (id 2, priority 6) */
    SERVICE_THREAD_COUNT
} ServiceThreadId;

OSMesgQueue *service_queue(ServiceQueueId id);
void service_queues_bss_clear(void);   /* a reset's .bss clear: the queues and threads of the table the boot .bss holds to zero */
void service_queue_create(ServiceQueueId id);
/* NEW (online, race/view_state.h): the bytes of a queue's record and of its slot buffer */
void service_queue_region(ServiceQueueId id, const void **p, size_t *n);
void service_queue_slots_region(ServiceQueueId id, const void **p, size_t *n);               /* osCreateMesgQueue on the queue's own slot buffer */
OSThread *service_thread(ServiceThreadId id);

/* the records the queues carry */
typedef struct SchedMsg { int16_t type; } SchedMsg;           /* first s16: the kind */
#define SCHED_MSG_RETRACE 1
#define SCHED_MSG_PRENMI 4
typedef struct FrameMsg { int16_t type; } FrameMsg;           /* the display request: 2750 */
#define FRAME_MSG_REQUEST 2750
/* the display request that frame_submit_and_poll_inputs posts (the original's is a record in its stack frame, sp - 0x28 at entry, that lives while the
 * game thread waits for the reply): one record, posted by the game thread only. The display thread reads its type (frame_event_dispatch, and the main
 * thread's wait for the first frame) */
FrameMsg *frame_request_msg(void);

/* the sound command thread's queue: a command is posted with snd_cmd_send (mutexes.h); a host that steps the thread itself sets
 * the hook, which runs after every post */
extern void (*snd_cmd_posted_hook)(void);

/* the scheduler's clients: the client list of the scheduler record (boot_sched.c, osScAddClient); the scheduler sends its own record
 * (first s16: the retrace message kind) to every client's queue at a retrace */
void sched_add_client(OSScClient *client, OSMesgQueue *queue);
OSScClient *sched_clients(void);

#endif
