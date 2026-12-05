/* web/src/web_online.c — the web host's side of the ONLINE screens (gcb_online.h), for web/online's browser page
 * (web/online/src/browser/online-page.ts).
 *
 * The screens' instance of the app: the page's LobbyScreensHost publishes OnlineStates into it and takes the actions the screens
 * posted (the records are web/online's state-layout.ts, byte for byte); when the screens' countdown ends, the match request is kept
 * (gcb_online_match_install) and the page takes it (web_online_match_pending) to start the match in a second instance of the app.
 * The exports take and return 32-bit values only (web_main.c: the module is wasm64 lowered to wasm32). */
#include <SDL.h>
#include <emscripten.h>
#include <string.h>
#include "gcb.h"
#include "gcb_online.h"

/* the screens' host is the page: no demo rooms, the countdown's end is kept for the page (call before the boot) */
EMSCRIPTEN_KEEPALIVE void web_online_install(void)
{
    gcb_set_online_option(1);
    gcb_online_match_install();
}

EMSCRIPTEN_KEEPALIVE void web_online_publish(unsigned state) { gcb_online_publish((const OnlineState *)(uintptr_t)state); }

/* the oldest action the screens posted into the OnlineAction at out: 1, or 0 when none is waiting */
EMSCRIPTEN_KEEPALIVE int web_online_take_action(unsigned out) { return gcb_online_take_action((OnlineAction *)(uintptr_t)out); }

/* the match request of the countdown that ended, into the OnlineMatch at out: 1 once per request, else 0 */
EMSCRIPTEN_KEEPALIVE int web_online_match_pending(unsigned out) { return gcb_online_match_pending((OnlineMatch *)(uintptr_t)out); }

/* open the ONLINE screens from wherever the front end is (gcb_online_request_open): the page's room link, after its join */
EMSCRIPTEN_KEEPALIVE void web_online_open_screens(void) { gcb_online_request_open(); }

/* where the screens are (online_link.h online_screens_where) */
EMSCRIPTEN_KEEPALIVE int web_online_screens_where(void) { return online_screens_where(); }

/* the car select's row kind under player 1's cursor (-1: not on screen) and player 1's team (online_link.h) */
EMSCRIPTEN_KEEPALIVE int web_online_car_row_kind(void) { return online_screens_car_row_kind(); }
EMSCRIPTEN_KEEPALIVE int web_online_car_team(void) { return online_screens_car_team(); }

/* the game's state word (gcb_game_state: 0x10 the MAIN MENU, 0x10000000 the ONLINE screens), for unattended drivers of the page */
EMSCRIPTEN_KEEPALIVE unsigned web_game_state(void) { return gcb_game_state(); }

/* the place ONLINE RESULTS gives this player (online_link.h online_screens_your_place) */
EMSCRIPTEN_KEEPALIVE int web_online_your_place(void) { return online_screens_your_place(); }

/* the laps the CREATE ROOM screen shows now (online_screens_create_settings) */
EMSCRIPTEN_KEEPALIVE int web_online_create_laps(void)
{
    OnlineSettings settings;
    online_screens_create_settings(&settings);
    return settings.laps;
}

/* the MAX PLAYERS the CREATE ROOM screen shows now (OnlineSettings.max_seats, 2-16) */
EMSCRIPTEN_KEEPALIVE int web_online_create_max(void)
{
    OnlineSettings settings;
    online_screens_create_settings(&settings);
    return settings.max_seats;
}

/* the track the CREATE ROOM screen shows now (OnlineSettings.track: race 0-5, circuit 0-3, battle 0-7, stunt 0-3) */
EMSCRIPTEN_KEEPALIVE int web_online_create_track(void)
{
    OnlineSettings settings;
    online_screens_create_settings(&settings);
    return settings.track;
}

/* the MODE the CREATE ROOM screen shows now (OnlineSettings.mode: 0 race, 1 circuit, 2 battle, 3 stunt) */
EMSCRIPTEN_KEEPALIVE int web_online_create_mode(void)
{
    OnlineSettings settings;
    online_screens_create_settings(&settings);
    return settings.mode;
}

/* the MINUTES the CREATE ROOM screen shows now (OnlineSettings.minutes: a battle's or a stunt room's) */
EMSCRIPTEN_KEEPALIVE int web_online_create_minutes(void)
{
    OnlineSettings settings;
    online_screens_create_settings(&settings);
    return settings.minutes;
}

/* ---- the online records (gcb_records.h; web/online/src/records-host.ts) ----
 * The records screens' host is the page: it publishes RecordsStates (records-layout.ts, byte for byte) and takes the screens'
 * RecordsActions. The screens' instance and a board run's match instance both have one (the match instance's post-race table shows
 * the run's posting). */
EMSCRIPTEN_KEEPALIVE void web_records_publish(unsigned state) { gcb_records_publish((const RecordsState *)(uintptr_t)state); }

/* the oldest action the records screens posted into the RecordsAction at out: 1, or 0 when none is waiting */
EMSCRIPTEN_KEEPALIVE int web_records_take_action(unsigned out) { return gcb_records_take_action((RecordsAction *)(uintptr_t)out); }

/* the sizes of RecordsState (0), RecordsAction (1), RecordsEntry (2), RecordsPost (3); -1 for another */
EMSCRIPTEN_KEEPALIVE int web_records_record_size(int which)
{
    switch (which) {
    case 0: return (int)sizeof(RecordsState);
    case 1: return (int)sizeof(RecordsAction);
    case 2: return (int)sizeof(RecordsEntry);
    case 3: return (int)sizeof(RecordsPost);
    default: return -1;
    }
}

/* where the records screens' online view is (records_link.h records_online_where) */
EMSCRIPTEN_KEEPALIVE int web_records_where(void) { return records_online_where(); }
