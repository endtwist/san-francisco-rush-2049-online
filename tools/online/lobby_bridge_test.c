/* tools/online/lobby_bridge_test.c -- end-to-end test of the native development bridge's lobby client
 * (Rush2049-Mac/Sources/GameCoreBridge/online_lobby_client.c) against a real local lobby (online/dev/server.ts).
 *   lobby_bridge_test http://127.0.0.1:PORT
 * For N in 2, 4, 8, 16: N clients, each with its own session and X-Forwarded-For address, go through the screens'
 * actions (OnlineAction, game/boot/online_link.h): client 0 creates a public room, the others browse and find it in
 * their room list, join it, and READY; client 0 STARTs. Every client must then hold the same match request (the same
 * id, seed, seat count, host seat and seats, its own seat where the room put it), and the raw match JSON of
 * GET /api/rooms/:id/match must be byte-identical across clients. Exit 0 when every case passes. */
#include "online_lobby_client.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { if (failures++ < 20) { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); } } } while (0)

static OnlineAction action(int kind)
{
    OnlineAction a;
    memset(&a, 0, sizeof a);
    a.kind = kind;
    a.filter_mode = a.filter_region = -1;
    return a;
}

static int run_case(const char *url, int n, int round)
{
    int before = failures;
    OnlineLobbyClient *c = calloc((size_t)n, sizeof *c);
    char room_name[ONLINE_ROOM_NAME];
    snprintf(room_name, sizeof room_name, "BRIDGE %d %d", n, round);
    for (int i = 0; i < n; i++) {
        char name[16];
        snprintf(name, sizeof name, "BOT %d", i + 1);
        CHECK(lobby_client_init(&c[i], url, name) == 0, "init %s", url);
        snprintf(c[i].forwarded_for, sizeof c[i].forwarded_for, "10.%d.%d.%d", 30 + round, n, i + 1);
        CHECK(lobby_client_connect(&c[i]) == 0, "client %d: connect (%s)", i, c[i].last_error);
    }
    /* client 0 creates a public race room with every seat open */
    OnlineAction create = action(ONLINE_ACT_CREATE);
    online_settings_default(&create.settings);
    create.settings.max_seats = n;
    create.settings.mode = ONLINE_MODE_RACE;
    create.settings.track = 3;
    create.settings.laps = 4;
    snprintf(create.text, sizeof create.text, "%s", room_name);
    lobby_client_handle(&c[0], &create);
    CHECK(c[0].state.room.in_room && c[0].state.room.you_are_host, "n=%d: create (%s)", n, c[0].state.status);
    /* the others find it in the browser and join it by its id */
    for (int i = 1; i < n; i++) {
        /* the lobby's list is cached for about 1.5 s: a new room shows up within that, so browse again until it does */
        int found = -1;
        for (int attempt = 0; attempt < 30 && found < 0; attempt++) {
            if (attempt) usleep(100 * 1000);
            OnlineAction browse = action(ONLINE_ACT_BROWSE);
            browse.filter_mode = ONLINE_MODE_RACE;
            lobby_client_handle(&c[i], &browse);
            for (int r = 0; r < c[i].state.room_count; r++)
                if (!strcmp(c[i].state.rooms[r].id, c[0].state.room.id)) found = r;
        }
        CHECK(found >= 0, "n=%d client %d: room %s not in the list of %d", n, i, c[0].state.room.id, c[i].state.room_count);
        if (found < 0) continue;
        CHECK(!strcmp(c[i].state.rooms[found].name, room_name), "n=%d: listed name %s", n, c[i].state.rooms[found].name);
        OnlineAction join = action(ONLINE_ACT_JOIN);
        snprintf(join.room_id, sizeof join.room_id, "%s", c[i].state.rooms[found].id);
        lobby_client_handle(&c[i], &join);
        CHECK(c[i].state.room.in_room && c[i].state.room.your_seat == i, "n=%d client %d: join seat %d (%s)", n, i, c[i].state.room.your_seat,
              c[i].state.status);
        OnlineAction ready = action(ONLINE_ACT_READY);
        ready.value = 1;
        lobby_client_handle(&c[i], &ready);
        CHECK(c[i].state.room.seats[i].ready, "n=%d client %d: ready", n, i);
    }
    /* the host sees everyone and starts */
    lobby_client_refresh(&c[0]);
    CHECK(c[0].state.room.humans == n, "n=%d: host sees %d humans", n, c[0].state.room.humans);
    OnlineAction start = action(ONLINE_ACT_START);
    lobby_client_handle(&c[0], &start);
    CHECK(c[0].state.match.valid, "n=%d: start (%s)", n, c[0].state.status);
    char *first_json = NULL;
    for (int i = 0; i < n; i++) {
        if (i > 0) lobby_client_refresh(&c[i]);
        const OnlineMatch *m = &c[i].state.match, *m0 = &c[0].state.match;
        CHECK(m->valid, "n=%d client %d: no match", n, i);
        CHECK(!strcmp(m->match_id, m0->match_id) && m->seed == m0->seed && m->seat_count == m0->seat_count &&
              m->host_seat == m0->host_seat && m->mode == ONLINE_MODE_RACE && m->track == 3 && m->laps == 4,
              "n=%d client %d: match %s seed %u differs from %s seed %u", n, i, m->match_id, m->seed, m0->match_id, m0->seed);
        CHECK(m->your_seat == i, "n=%d client %d: your_seat %d", n, i, m->your_seat);
        for (int s = 0; s < ONLINE_MAX_SEATS; s++)
            CHECK(m->seats[s].kind == m0->seats[s].kind && !strcmp(m->seats[s].player_id, m0->seats[s].player_id) &&
                  m->seats[s].car == m0->seats[s].car, "n=%d client %d: seat %d differs", n, i, s);
        char json[16384];
        int len = lobby_client_match_json(&c[i], json, sizeof json);
        CHECK(len > 0, "n=%d client %d: match json", n, i);
        if (len <= 0) continue;
        if (!first_json) first_json = strdup(json);
        else CHECK(!strcmp(first_json, json), "n=%d client %d: match json differs", n, i);
    }
    printf("n=%2d room %s match %s seed %u seats %d: %s\n", n, c[0].state.room.id, c[0].state.match.match_id, c[0].state.match.seed,
           c[0].state.match.seat_count, failures == before ? "ok" : "FAILED");
    for (int i = 0; i < n; i++) { OnlineAction leave = action(ONLINE_ACT_LEAVE); lobby_client_handle(&c[i], &leave); }
    free(first_json);
    free(c);
    return failures == before;
}

int main(int argc, char **argv)
{
    const char *url = argc > 1 ? argv[1] : "http://127.0.0.1:8787";
    static const int sizes[] = { 2, 4, 8, 16 };
    int passed = 0;
    for (int k = 0; k < 4; k++) passed += run_case(url, sizes[k], k);
    printf("lobby bridge e2e: %d of 4 cases passed, %d failed checks\n", passed, failures);
    return failures ? 1 : 0;
}
