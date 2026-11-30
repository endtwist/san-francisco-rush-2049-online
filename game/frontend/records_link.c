/*
 * records_link — the mailbox between the records screens and the host of the online leaderboards (NEW, not original
 * behaviour). The contract is records_link.h. One published state, one queue of posted actions, one mutex.
 *
 * ROM: none (C helper)
 */
#include "records_link.h"
#include <pthread.h>
#include <string.h>

#define ACTION_QUEUE 16

static pthread_mutex_t link_mutex = PTHREAD_MUTEX_INITIALIZER;
static RecordsState published;
static int published_once;
static RecordsAction queue[ACTION_QUEUE];
static int queue_head, queue_len;
static void (*pump_fn)(void *user);
static void *pump_user;

void records_link_publish(const RecordsState *state)
{
    pthread_mutex_lock(&link_mutex);
    uint32_t serial = published.serial + 1;
    published = *state;
    published.serial = serial;
    published_once = 1;
    pthread_mutex_unlock(&link_mutex);
}

int records_link_take_action(RecordsAction *out)
{
    int got = 0;
    pthread_mutex_lock(&link_mutex);
    if (queue_len > 0) {
        *out = queue[queue_head];
        queue_head = (queue_head + 1) % ACTION_QUEUE;
        queue_len--;
        got = 1;
    }
    pthread_mutex_unlock(&link_mutex);
    return got;
}

int records_link_has_host(void)
{
    pthread_mutex_lock(&link_mutex);
    int has = published_once;
    pthread_mutex_unlock(&link_mutex);
    return has;
}

void records_link_set_pump(void (*pump)(void *user), void *user)
{
    pthread_mutex_lock(&link_mutex);
    pump_fn = pump;
    pump_user = user;
    pthread_mutex_unlock(&link_mutex);
}

int records_link_read(RecordsState *out, uint32_t last_serial)
{
    pthread_mutex_lock(&link_mutex);
    void (*pump)(void *) = pump_fn;
    void *user = pump_user;
    pthread_mutex_unlock(&link_mutex);
    if (pump != NULL) pump(user);              /* outside the lock: the pump publishes and takes actions itself */
    pthread_mutex_lock(&link_mutex);
    int changed = published_once && published.serial != last_serial;
    if (changed) *out = published;
    pthread_mutex_unlock(&link_mutex);
    return changed;
}

int records_link_post(const RecordsAction *action)
{
    pthread_mutex_lock(&link_mutex);
    if (queue_len == ACTION_QUEUE) {            /* full: the oldest goes */
        queue_head = (queue_head + 1) % ACTION_QUEUE;
        queue_len--;
    }
    queue[(queue_head + queue_len) % ACTION_QUEUE] = *action;
    queue_len++;
    int n = queue_len;
    pthread_mutex_unlock(&link_mutex);
    return n;
}

void records_link_reset(void)
{
    pthread_mutex_lock(&link_mutex);
    memset(&published, 0, sizeof published);
    published_once = 0;
    queue_head = queue_len = 0;
    pump_fn = NULL;
    pump_user = NULL;
    pthread_mutex_unlock(&link_mutex);
}

void records_link_view_regions(void (*add)(void *user, const void *p, size_t n), void *user)
{
    add(user, &link_mutex, sizeof link_mutex);
    add(user, &published, sizeof published);
    add(user, &published_once, sizeof published_once);
    add(user, queue, sizeof queue);
    add(user, &queue_head, sizeof queue_head);
    add(user, &queue_len, sizeof queue_len);
    add(user, &pump_fn, sizeof pump_fn);
    add(user, &pump_user, sizeof pump_user);
}
