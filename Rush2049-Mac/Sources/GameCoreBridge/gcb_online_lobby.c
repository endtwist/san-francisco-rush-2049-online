/* GameCoreBridge/gcb_online_lobby.c -- the native development bridge of the ONLINE screens (NEW, not original
 * behaviour; gcb_online.h). One lobby client (online_lobby_client.c) serves the screens on the game's thread: its pump
 * runs once per screen frame, sends the posted actions to the lobby, re-reads the room (or the room list) every
 * BRIDGE_REFRESH_FRAMES frames and publishes the state. For development against `cd online && npm run dev`; the web
 * build serves the screens from TypeScript instead (web/online). HOST code, not game code. */
#include "gcb_online.h"
#include "online_lobby_client.h"
#include <stdio.h>
#include <string.h>

#define BRIDGE_REFRESH_FRAMES 30     /* about 1 s of front-end frames: the lobby's poll interval is 2-3 s per client */
#define BRIDGE_RETRY_FRAMES   120    /* a lobby that cannot be reached is tried again after this many frames */

static OnlineLobbyClient bridge;
static int bridge_frames, bridge_next_refresh, bridge_next_connect;

/* one line when what the screens show changes in kind: the room list's length, the room, its humans, the match */
static void bridge_log(void)
{
    static char last[160];
    char line[160];
    const OnlineState *st = &bridge.state;
    snprintf(line, sizeof line, "rooms=%d room=%s humans=%d you=%d host=%d match=%s status=%s", st->room_count,
             st->room.in_room ? st->room.name : "-", st->room.humans, st->room.your_seat, st->room.you_are_host,
             st->match.valid ? st->match.match_id : "-", st->status[0] ? st->status : "-");
    if (strcmp(line, last) != 0) {
        snprintf(last, sizeof last, "%s", line);
        fprintf(stderr, "[online] lobby %s\n", line);
    }
}

static void bridge_pump(void *user)
{
    (void)user;
    OnlineAction a;
    int changed = 0;
    bridge_frames++;
    if (!bridge.token[0] && bridge_frames >= bridge_next_connect) {
        if (lobby_client_connect(&bridge) != 0) bridge_next_connect = bridge_frames + BRIDGE_RETRY_FRAMES;
        else bridge_next_refresh = bridge_frames;
        changed = 1;
    }
    if (gcb_online_results_take(&bridge.state.results)) changed = 1;   /* the race's own results (gcb_online_match_done), before its MATCH_DONE */
    while (online_link_take_action(&a)) {
        lobby_client_handle(&bridge, &a);
        changed = 1;
    }
    if (bridge.token[0] && bridge_frames >= bridge_next_refresh) {
        lobby_client_refresh(&bridge);
        bridge_next_refresh = bridge_frames + BRIDGE_REFRESH_FRAMES;
        changed = 1;
    }
    if (changed) {
        online_link_publish(&bridge.state);
        bridge_log();
    }
}

int gcb_online_use_lobby(const char *base_url, const char *player_name)
{
    if (lobby_client_init(&bridge, base_url, player_name) != 0) {
        fprintf(stderr, "[online] lobby bridge: not a http://host:port URL: %s\n", base_url ? base_url : "(null)");
        return -1;
    }
    bridge_frames = bridge_next_refresh = bridge_next_connect = 0;
    online_link_publish(&bridge.state);
    online_link_set_pump(bridge_pump, NULL);
    fprintf(stderr, "[online] lobby bridge: %s:%d as %s (development; NEW, not original behaviour)\n", bridge.host, bridge.port, bridge.name);
    return 0;
}
