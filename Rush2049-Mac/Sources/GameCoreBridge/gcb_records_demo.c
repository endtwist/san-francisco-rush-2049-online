/* GameCoreBridge/gcb_records_demo.c -- HOST: made-up online boards for the records screens (gcb_records.h; NEW, not original behaviour).
 * Development only (the Mac app's RUSH_RECORDS_DEMO=1): the screens' look without a lobby. It answers SHOW_BOARD with ten made-up
 * entries after a short LOADING (30 fields), and RACE GHOST with a posting message, since the app has no solo match instance (the web
 * host has: web/online/src/records-host.ts). It runs on the game's thread as the link's pump. */
#include "gcb_records.h"

#include <stdio.h>
#include <string.h>

#define DEMO_LOADING_FIELDS 30

static const char *const demo_names[RECORDS_ROWS] = { "ACE", "BLUR", "DASH", "ZOOM", "NITRO", "VIPER", "COMET", "RACER", "DRIFT", "BOLT" };

static RecordsState demo;
static int demo_loading;

static void demo_fill(void)
{
    demo.status = RECORDS_BOARD_READY;
    demo.total = 23;
    demo.count = RECORDS_ROWS;
    for (int i = 0; i < RECORDS_ROWS; i++) {
        RecordsEntry *e = &demo.entries[i];
        memset(e, 0, sizeof *e);
        e->rank = i + 1;
        snprintf(e->name, sizeof e->name, "%s", demo_names[i]);
        e->value = demo.key.metric == RECORDS_METRIC_STUNT ? 900 - 37 * i
                 : demo.key.metric == RECORDS_METRIC_LAP ? 58000 + 731 * i + 113 * demo.key.track
                 : 181000 + 2311 * i + 977 * demo.key.track;
        e->car = i % 13;
        e->ghost = i != 6;   /* one entry played on another build */
        snprintf(e->run_id, sizeof e->run_id, "run%016x", i + 1);
    }
    demo.has_you = 1;
    demo.you = demo.entries[7];
}

static void demo_pump(void *user)
{
    (void)user;
    RecordsAction a;
    int changed = 0;
    while (gcb_records_take_action(&a)) {
        if (a.kind == RECORDS_ACT_SHOW_BOARD) {
            demo.key = a.key;
            demo.status = RECORDS_BOARD_LOADING;
            demo.count = 0;
            demo_loading = DEMO_LOADING_FIELDS;
        } else if (a.kind == RECORDS_ACT_RACE_GHOST) {
            demo.post.state = RECORDS_POST_FAILED;
            demo.post.key = a.key;
            snprintf(demo.post.message, sizeof demo.post.message, "NO RUNS IN THE DEMO");
        }
        changed = 1;
    }
    if (demo_loading > 0 && --demo_loading == 0) {
        demo_fill();
        changed = 1;
    }
    if (changed) gcb_records_publish(&demo);
}

void gcb_records_use_demo(void)
{
    memset(&demo, 0, sizeof demo);
    demo.connection = RECORDS_LINK_CONNECTED;
    snprintf(demo.player_name, sizeof demo.player_name, "RACER");
    gcb_records_publish(&demo);
    records_link_set_pump(demo_pump, NULL);
}
