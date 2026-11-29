/* GameCoreBridge/gcb_online_handoff.c -- HOST: the hand-over between the ONLINE screens and the online match (gcb_online.h "the match").
 * The screens' countdown ends in boot_online_match_start (game/boot/boot_online.c): the installed hook only keeps the request, on the
 * game's thread, and the host takes it between fields (gcb_online_match_pending) to start the match instance. When the race is over the
 * host hands the results back (gcb_online_match_done): the screens' host publishes them for ONLINE RESULTS (gcb_online_results_take;
 * the lobby bridge does) and the lobby hears ONLINE_ACT_MATCH_DONE. Plain data only: the runner's lobby bridge links it without the
 * rest of the bridge. */
#include "gcb_online.h"

#include <string.h>

extern void (*boot_online_match_start)(const OnlineMatch *match);   /* game/boot/boot_online.c */

static OnlineMatch g_request;
static int g_request_pending;
static OnlineResults g_results;
static int g_results_pending;

static void keep_request(const OnlineMatch *match)
{
    g_request = *match;
    g_request_pending = 1;
}

void gcb_online_match_install(void) { boot_online_match_start = keep_request; }

int gcb_online_match_pending(OnlineMatch *out)
{
    if (!g_request_pending) return 0;
    g_request_pending = 0;
    *out = g_request;
    return 1;
}

void gcb_online_match_done(const OnlineResults *results)
{
    if (results) { g_results = *results; g_results_pending = 1; }
    OnlineAction a;
    memset(&a, 0, sizeof a);
    a.kind = ONLINE_ACT_MATCH_DONE;
    online_link_post(&a);
}

int gcb_online_results_take(OnlineResults *out)
{
    if (!g_results_pending) return 0;
    g_results_pending = 0;
    *out = g_results;
    return 1;
}

/* the request and results this machine keeps (the request names its seat): view regions (gcb_view_regions) */
void gcb_online_handoff_regions(void (*add)(void *user, const void *p, size_t n), void *user)
{
    add(user, &g_request, sizeof g_request);
    add(user, &g_request_pending, sizeof g_request_pending);
    add(user, &g_results, sizeof g_results);
    add(user, &g_results_pending, sizeof g_results_pending);
}
