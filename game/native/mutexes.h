/*
 * mutexes.h -- the two OS mutexes the frontend and the text code take, and the sound command queue, as functions.
 *
 * The font mutex is a one-message OS queue every text user takes around a font change: font_mutex_take / font_mutex_release, and
 * font_set_guarded for the take / text_font_set / release sequence all of them share. The sound command lock guards the pool the
 * sound commands are allocated from; the filled command is posted to the sound thread's queue (SERVICE_QUEUE_SND_CMD) with snd_cmd_send.
 * The Controller Pak lock (created on first use: siq_created) is taken with pak_mutex_take, whose operand is the address of the word the
 * message is received into, and released with pak_mutex_release.
 * The font mutex, the sound command lock and the Controller Pak lock are the host queues of host.c (text_mutex, snd_mutex, si_mutex_queue),
 * one object each for every caller; the sound thread's command queue is the platform queue SERVICE_QUEUE_SND_CMD (service_queues.h). The locks by id (mutex_ids.h) are included here.
 */
#ifndef NATIVE_MUTEXES_H
#define NATIVE_MUTEXES_H
#include "pp_rt.h"
#include "native/types.h"
#include "native/layout.h"
#include "native/mutex_ids.h"
#include "native/service_queues.h"

s32 pp_text_font_set(s32 selection);    /* frontend/text_font_set.c */

static inline void font_mutex_take(void) { mutex_take(MUTEX_FONT); }       /* the font mutex is the text display lock of host.h */

static inline void font_mutex_release(void) { mutex_give(MUTEX_FONT); }

/* selects font `font` under the font mutex; returns the previous font */
static inline s32 font_set_guarded(s32 font)
{
    s32 previous;

    font_mutex_take();
    previous = pp_text_font_set(font);
    font_mutex_release();
    return previous;
}

/* the sound command lock */
#ifndef NATIVE_HOST_H     /* the same function as host.h's: whichever header comes first defines it */
static inline void snd_mutex_take(void) { mutex_take(MUTEX_SOUND); }
#endif
static inline void snd_mutex_release(void) { mutex_give(MUTEX_SOUND); }

/* posts a filled sound command to the sound thread. NEW (the online version): NULL (the command pool was full, snd_cmd_alloc) posts nothing;
 * the original posted the message word 0. */
static inline void snd_cmd_send(const SndCmdSlot *cmd)
{
    if (cmd == NULL)
        return;
    if (osSendMesg(service_queue(SERVICE_QUEUE_SND_CMD), (OSMesg)cmd, OS_MESG_NOBLOCK) == 0 && snd_cmd_posted_hook != NULL)
        snd_cmd_posted_hook();
}

/* takes the Controller Pak lock (the serial interface queue of host.h, made on first use); `message_addr` is not used */
static inline void pak_mutex_take(u32 message_addr)
{
    (void)message_addr;
    if (siq_created == 0) {
        siq_created = 1;
        mutex_create(MUTEX_PAK);
    }
    mutex_take(MUTEX_PAK);
}

static inline void pak_mutex_release(void) { mutex_give(MUTEX_PAK); }

#endif
