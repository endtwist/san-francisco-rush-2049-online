/* GameCoreBridge/online_lobby_client.h -- one lobby client of the native development bridge (NEW, not original
 * behaviour). It speaks the lobby's HTTP JSON API (online/README.md "Endpoints") and keeps an OnlineState
 * (game/boot/online_link.h) for the ONLINE screens. HOST code, not game code: the web build has its own client in
 * TypeScript (web/online). Several clients can live in one process (tools/online/lobby_bridge_test.c runs 16).
 * Plain blocking HTTP/1.1 over TCP, one request per connection, http:// only. */
#ifndef ONLINE_LOBBY_CLIENT_H
#define ONLINE_LOBBY_CLIENT_H
#include "../../../game/boot/online_link.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct OnlineLobbyClient {
    char host[64];
    int  port;
    char forwarded_for[48];   /* sent as X-Forwarded-For when set (a test simulating many clients from one machine) */
    int  timeout_ms;
    char token[64];
    char player_id[ONLINE_ID_LEN];
    char name[ONLINE_PLAYER_NAME];
    double server_offset_ms;  /* server clock - local clock, from /api/health */
    int  browse_mode, browse_region;   /* the last BROWSE filter (-1: all) */
    int  rematch_voted_race;
    OnlineState state;
    char last_error[32];      /* the lobby's error code of the last failed call */
    long requests;
} OnlineLobbyClient;

/* parse base_url ("http://host:port"); 0 or -1 */
int  lobby_client_init(OnlineLobbyClient *c, const char *base_url, const char *player_name);
/* open the session (health + POST /api/session) when there is none: 0 when connected */
int  lobby_client_connect(OnlineLobbyClient *c);
/* one action of the screens: the lobby calls, then the state is brought up to date */
void lobby_client_handle(OnlineLobbyClient *c, const OnlineAction *action);
/* re-read the room the player is in (with its match request), or the room list */
void lobby_client_refresh(OnlineLobbyClient *c);
/* the raw JSON of GET /api/rooms/:id/match (for tests); length or -1 */
int  lobby_client_match_json(OnlineLobbyClient *c, char *out, int cap);
double lobby_client_now_ms(void);

#ifdef __cplusplus
}
#endif
#endif
