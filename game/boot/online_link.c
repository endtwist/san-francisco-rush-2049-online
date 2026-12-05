/*
 * online_link — the mailbox between the ONLINE screens and their host (NEW, not original behaviour).
 * The contract is online_link.h. One published state, one queue of posted actions, one mutex.
 *
 * ROM: none (C helper)
 */
#include "online_link.h"
#include <pthread.h>
#include <string.h>

#define ACTION_QUEUE 32

static pthread_mutex_t link_mutex = PTHREAD_MUTEX_INITIALIZER;
static OnlineState published;
static int published_once;
static OnlineAction queue[ACTION_QUEUE];
static int queue_head, queue_len;
static void (*pump_fn)(void *user);
static void *pump_user;
static int open_requested;   /* NEW: the host asked for the ONLINE screens (online_link_request_open) */

void online_link_publish(const OnlineState *state)
{
    pthread_mutex_lock(&link_mutex);
    uint32_t serial = published.serial + 1;
    published = *state;
    published.serial = serial;
    published_once = 1;
    pthread_mutex_unlock(&link_mutex);
}

int online_link_take_action(OnlineAction *out)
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

void online_link_set_pump(void (*pump)(void *user), void *user)
{
    pthread_mutex_lock(&link_mutex);
    pump_fn = pump;
    pump_user = user;
    pthread_mutex_unlock(&link_mutex);
}

int online_link_has_host(void)
{
    pthread_mutex_lock(&link_mutex);
    int has = published_once;
    pthread_mutex_unlock(&link_mutex);
    return has;
}

int online_link_read(OnlineState *out, uint32_t last_serial)
{
    pthread_mutex_lock(&link_mutex);
    void (*pump)(void *) = pump_fn;
    void *user = pump_user;
    pthread_mutex_unlock(&link_mutex);
    if (pump != NULL) pump(user);              /* outside the lock: the pump publishes and takes actions itself */
    pthread_mutex_lock(&link_mutex);
    int changed = published.serial != last_serial;
    if (changed) *out = published;
    pthread_mutex_unlock(&link_mutex);
    return changed;
}

int online_link_post(const OnlineAction *action)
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

void online_link_request_open(void)
{
    pthread_mutex_lock(&link_mutex);
    open_requested = 1;
    pthread_mutex_unlock(&link_mutex);
}

int online_link_open_requested(void)
{
    pthread_mutex_lock(&link_mutex);
    int r = open_requested;
    pthread_mutex_unlock(&link_mutex);
    return r;
}

int online_link_take_open(void)
{
    pthread_mutex_lock(&link_mutex);
    int r = open_requested;
    open_requested = 0;
    pthread_mutex_unlock(&link_mutex);
    return r;
}

void online_link_reset(void)
{
    pthread_mutex_lock(&link_mutex);
    memset(&published, 0, sizeof published);
    published_once = 0;
    open_requested = 0;
    queue_head = queue_len = 0;
    pump_fn = NULL;
    pump_user = NULL;
    pthread_mutex_unlock(&link_mutex);
}

/* ---- shared names ------------------------------------------------------------------------------------------------ */
static const char *const mode_names[ONLINE_MODE_COUNT] = { "RACE", "CIRCUIT", "BATTLE", "STUNT" };
static const char *const mode_ids[ONLINE_MODE_COUNT] = { "race", "circuit", "battle", "stunt" };
static const int32_t mode_tracks[ONLINE_MODE_COUNT] = { 6, 4, 8, 4 };
static const char *const region_names[ONLINE_REGION_COUNT] = { "US EAST", "US WEST", "EUROPE", "ASIA" };
static const char *const region_ids[ONLINE_REGION_COUNT] = { "us-east", "us-west", "europe", "asia" };

const char *online_mode_name(int32_t mode) { return mode >= 0 && mode < ONLINE_MODE_COUNT ? mode_names[mode] : "?"; }
const char *online_mode_id(int32_t mode) { return mode >= 0 && mode < ONLINE_MODE_COUNT ? mode_ids[mode] : "race"; }
int32_t online_track_count(int32_t mode) { return mode >= 0 && mode < ONLINE_MODE_COUNT ? mode_tracks[mode] : 1; }
const char *online_region_name(int32_t region) { return region >= 0 && region < ONLINE_REGION_COUNT ? region_names[region] : "?"; }
const char *online_region_id(int32_t region) { return region >= 0 && region < ONLINE_REGION_COUNT ? region_ids[region] : "us-east"; }

/* the backend's DEFAULT_SETTINGS (online/lib/server/rooms.ts) */
void online_settings_default(OnlineSettings *s)
{
    memset(s, 0, sizeof *s);
    s->mode = ONLINE_MODE_RACE;
    s->track = 2;
    s->laps = 3;
    s->max_seats = 8;   /* 2 humans and 6 drones by default (a room can still pick up to 16) */
    s->ai_fill = 1;
    s->ai_level = 0;
    s->catch_up = 1;
    s->teams = 0;
    s->points = 5;
    s->minutes = 3;
}

/* this machine's mailbox (the published state names its player, its room and its seat): a view region of an online match (gcb_view_regions) */
void online_link_view_regions(void (*add)(void *user, const void *p, size_t n), void *user)
{
    add(user, &link_mutex, sizeof link_mutex);
    add(user, &published, sizeof published);
    add(user, &published_once, sizeof published_once);
    add(user, queue, sizeof queue);
    add(user, &queue_head, sizeof queue_head);
    add(user, &queue_len, sizeof queue_len);
    add(user, &pump_fn, sizeof pump_fn);
    add(user, &pump_user, sizeof pump_user);
    add(user, &open_requested, sizeof open_requested);
}

int online_battle_team(const OnlineSeat *seats, int count, int teams, int seat)
{
    if (count > ONLINE_MAX_SEATS) count = ONLINE_MAX_SEATS;
    if (seat < 0 || seat >= count || seats[seat].kind != ONLINE_SEAT_HUMAN) return -1;
    int order = 0, human = 0, first = -1, one_team = 1;
    for (int s = 0; s < count; s++) {
        if (seats[s].kind != ONLINE_SEAT_HUMAN) continue;
        if (s == seat) order = human;
        int t = seats[s].team >= 0 && seats[s].team < ONLINE_TEAMS ? seats[s].team : human % 2;
        if (first < 0) first = t;
        else if (t != first) one_team = 0;
        human++;
    }
    if (!teams) return order % ONLINE_TEAMS;
    if (one_team && human > 1) return order % 2;
    return seats[seat].team >= 0 && seats[seat].team < ONLINE_TEAMS ? seats[seat].team : order % 2;
}
