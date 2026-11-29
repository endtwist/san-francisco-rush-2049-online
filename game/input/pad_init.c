/*
 * pad_init — starts the controller interface.
 *
 * Creates the controller message queue (SERVICE_QUEUE_SI_EVENT), registers it for the SI event with the message 5 (a query finished), takes
 * the pak lock, calls osContInit (type, status and errnum in cont_status, bit pattern in bitpattern), releases the lock and clears the connected flag
 * of the four pads. Never called in the 22 recorded sessions (it runs before them).
 *
 * ROM: 0x800E7710 (248 bytes)
 */
#include "native/array_idx.h"
#include "native/mutexes.h"
#include "race/race_seats.h"


void pad_init(void);

static void pad_pak_lock(void)
{
    pak_mutex_take(0);   /* makes the Controller Pak lock on its first use */
}

static void pad_pak_unlock(void)
{
    pak_mutex_release();
}

static s16 si_message = 5;                        /* the message of the SI event: a query finished (the pad read compares the s16 it points at) */

/* the SI event's message for a serializer (native/kernel_view.h) */
const void *pad_si_event_message(void) { return &si_message; }

void pad_init(void)
{
    static OSContStatus status[MAXCONTROLLERS];   /* filled by osContInit */
    s32 i;
    service_queue_create(SERVICE_QUEUE_SI_EVENT);
    unlock_frames[4].frame[0] = 0;   /* si_message = 5 (big-endian s16) */
    unlock_frames[4].frame[1] = 5;
    osSetEventMesg(OS_EVENT_SI, service_queue(SERVICE_QUEUE_SI_EVENT), &si_message);
    pad_pak_lock();
    osContInit(service_queue(SERVICE_QUEUE_SI_EVENT), &bitpattern, status);
    for (i = 0; i < MAXCONTROLLERS; i++) {   /* the status records as osContInit fills the original's cont_status: type, status, errnum */
        cont_status[i].type = status[i].type;
        cont_status[i].status = status[i].status;
        cont_status[i].errnum = status[i].errnum;
    }
    pad_pak_unlock();
    for (i = 0; i < 4; i++) {
        pads[ARRAY_IDX(i, RACE_SEATS)].connected = 0;
    }
}
