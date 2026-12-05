/*
 * online_link — the contract between the ONLINE screens (boot_online.c) and the host that serves them
 * (NEW, not original behaviour; references/front-end-screens.md "ONLINE screens").
 *
 * The screens never talk to a network. They read one OnlineState that a host publishes (the room list, the room the
 * player is in with its 16 seats, the race results, the match request, a status line) and post OnlineActions
 * (create, join, join by code, quick match, ready, leave, change car, kick, hand over host, settings, start, rematch,
 * name). The host is whatever program runs the game:
 *   - the demo provider (online_demo.c): offline, made-up rooms; the default;
 *   - the native development bridge (Rush2049-Mac/Sources/GameCoreBridge/gcb_online_lobby.c): a local lobby over HTTP;
 *   - the web host (TypeScript, web/online): the lobby, WebRTC and the protocol library, through the gcb exports.
 *
 * Threads: the screens run on the game's thread; a host may publish and take actions from any thread. Both sides go
 * through one mutex, and every call copies whole records, so neither side ever sees a half-written state.
 * A host that runs on the game's thread (the demo provider, the bridge in its field-stepped mode) registers a pump,
 * which the screens call once per frame before they read the state.
 *
 * Plain C types only (fixed-size char arrays, int32 fields), so a host in any language can fill them.
 *
 * ROM: none (C helper)
 */
#ifndef GC_ONLINE_LINK_H
#define GC_ONLINE_LINK_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define ONLINE_MAX_SEATS     16
#define ONLINE_MAX_ROOMS     32
#define ONLINE_ID_LEN        24   /* room and player ids (the backend's are 12-16 characters) */
#define ONLINE_CODE_LEN      8    /* room codes are 6 characters */
#define ONLINE_PLAYER_NAME   16   /* player names 1-12 characters, the game's character set */
#define ONLINE_ROOM_NAME     24   /* room names 1-20 characters */
#define ONLINE_ROOM_NAME_MAX 20
#define ONLINE_STATUS_LEN    48

typedef enum { ONLINE_MODE_RACE, ONLINE_MODE_CIRCUIT, ONLINE_MODE_BATTLE, ONLINE_MODE_STUNT, ONLINE_MODE_COUNT } OnlineMode;
typedef enum { ONLINE_REGION_US_EAST, ONLINE_REGION_US_WEST, ONLINE_REGION_EUROPE, ONLINE_REGION_ASIA, ONLINE_REGION_COUNT } OnlineRegion;
typedef enum { ONLINE_PHASE_LOBBY, ONLINE_PHASE_RACING } OnlinePhase;
typedef enum { ONLINE_SEAT_OPEN, ONLINE_SEAT_HUMAN, ONLINE_SEAT_AI, ONLINE_SEAT_CLOSED } OnlineSeatKind;
typedef enum {
    ONLINE_LINK_OFFLINE,      /* no host: the screens say so and post nothing */
    ONLINE_LINK_CONNECTING,
    ONLINE_LINK_CONNECTED,
    ONLINE_LINK_ERROR         /* the lobby cannot be reached; status says why */
} OnlineConnection;

/* the room settings (the backend's RoomSettings, online/lib/server/rooms.ts) */
typedef struct {
    int32_t mode;             /* OnlineMode */
    int32_t track;            /* race 0-5, circuit 0-3, battle 0-7, stunt 0-3 */
    int32_t laps;             /* 1-8, race */
    int32_t max_seats;        /* 2-16 */
    int32_t ai_fill;          /* race / circuit only */
    int32_t ai_level;         /* 0 NORMAL, 1 ADVANCED, 2 EXTREME */
    int32_t catch_up;
    int32_t teams;            /* battle */
    int32_t points;           /* battle score limit 1-50 */
    int32_t minutes;          /* battle / stunt time limit 1-15 */
} OnlineSettings;

/* one row of the room browser */
typedef struct {
    char    id[ONLINE_ID_LEN];
    char    name[ONLINE_ROOM_NAME];
    char    host_name[ONLINE_PLAYER_NAME];
    int32_t mode, track, laps, ai_fill;
    int32_t region;           /* OnlineRegion */
    int32_t players, max_seats;
    int32_t phase;            /* OnlinePhase */
    int32_t ping_ms;          /* -1: unknown */
} OnlineRoomSummary;

typedef struct {
    int32_t kind;             /* OnlineSeatKind */
    char    player_id[ONLINE_ID_LEN];
    char    name[ONLINE_PLAYER_NAME];
    int32_t car;              /* 0-12, the game's car list order */
    int32_t colour;
    int32_t ready;
    int32_t is_host;
    int32_t is_you;
    int32_t team;             /* NEW: battle: the team the player picked in CHANGE CAR's TEAM row (0 BLUE, 1 RED, 2 YELLOW, 3 GREEN), -1 none */
} OnlineSeat;

/* the room the player is in */
typedef struct {
    int32_t in_room;
    char    id[ONLINE_ID_LEN];
    char    code[ONLINE_CODE_LEN];
    char    name[ONLINE_ROOM_NAME];
    int32_t is_private;
    int32_t region;
    int32_t phase;            /* OnlinePhase */
    int32_t race_no;
    OnlineSettings settings;
    OnlineSeat seats[ONLINE_MAX_SEATS];
    int32_t your_seat;        /* -1: not seated */
    int32_t you_are_host;
    int32_t humans;           /* human seats taken */
    /* NEW: while the room races, which seats are in the running race (bit s: seat s; a player who joined during it waits for the
     * next) and the race's time so far when published (ms since its tick 0); 0 and -1 in the lobby, or when the host does not know */
    int32_t race_seats;
    int32_t race_ms;
} OnlineRoomState;

/* the match request of the room's current race (the backend's MatchRequest, reduced to what the game needs) */
typedef struct {
    int32_t valid;
    char    match_id[ONLINE_ID_LEN];
    int32_t race_no;
    int32_t mode, track, laps, ai_level, catch_up, teams, points, minutes;
    uint32_t seed;
    int32_t seat_count;
    int32_t host_seat;
    int32_t your_seat;
    int32_t input_delay;
    int32_t start_in_ms;      /* time left until tick 0 when the host published it (0: now) */
    OnlineSeat seats[ONLINE_MAX_SEATS];
    int32_t circuit_race;     /* circuit: the race of the series (0: the first; one match per race) */
    int32_t standings[ONLINE_MAX_SEATS];   /* circuit: each seat's series points before this race */
} OnlineMatch;

/* the results of the last race, in finishing order */
typedef struct {
    int32_t valid;
    int32_t race_no;
    int32_t count;
    struct {
        int32_t seat;
        int32_t kind;         /* OnlineSeatKind of the seat */
        char    name[ONLINE_PLAYER_NAME];
        int32_t time_ms;      /* -1: did not finish */
        int32_t score;        /* battle / stunt: the score; circuit: the race's series points */
    } places[ONLINE_MAX_SEATS];
    int32_t circuit_races;    /* circuit: the races of the series */
} OnlineResults;

/* everything the screens show */
typedef struct {
    uint32_t serial;          /* bumped by every publish */
    int32_t connection;       /* OnlineConnection */
    char    player_name[ONLINE_PLAYER_NAME];
    char    region_name[16];  /* the player's region as shown on the ONLINE screen */
    char    status[ONLINE_STATUS_LEN];   /* the last message ("ROOM IS FULL"), empty when none */
    int32_t busy;             /* a request is in flight */
    int32_t room_count;
    OnlineRoomSummary rooms[ONLINE_MAX_ROOMS];
    OnlineRoomState room;
    OnlineMatch match;
    OnlineResults results;
} OnlineState;

typedef enum {
    ONLINE_ACT_NONE,
    ONLINE_ACT_SET_NAME,      /* text: the player name */
    ONLINE_ACT_BROWSE,        /* filter_mode / filter_region (-1: all): refresh the room list */
    ONLINE_ACT_CREATE,        /* text: room name, is_private, region, settings */
    ONLINE_ACT_JOIN,          /* room_id */
    ONLINE_ACT_JOIN_CODE,     /* text: the code */
    ONLINE_ACT_QUICK,         /* filter_mode / filter_region (-1: any) */
    ONLINE_ACT_READY,         /* value: 1 ready, 0 not ready */
    ONLINE_ACT_LEAVE,
    ONLINE_ACT_CHANGE_CAR,    /* value: car, value2: colour, team: the TEAM row's team (0-3; -1 none) */
    ONLINE_ACT_KICK,          /* value: seat */
    ONLINE_ACT_HAND_HOST,     /* value: seat */
    ONLINE_ACT_SETTINGS,      /* settings, text: room name, is_private (host, in the lobby) */
    ONLINE_ACT_START,         /* host: start the race (every other player ready) */
    ONLINE_ACT_REMATCH,       /* vote for the next race with the same settings */
    ONLINE_ACT_MATCH_DONE,    /* the game left the race of the current match: back to the lobby */
    ONLINE_ACT_WATCH,         /* NEW: watch the race the room is running (a player who joined during it): the host shows it */
    ONLINE_ACT_COUNT
} OnlineActionKind;

typedef struct {
    int32_t kind;             /* OnlineActionKind */
    int32_t value, value2;
    int32_t filter_mode, filter_region;
    int32_t is_private, region;
    OnlineSettings settings;
    char    text[ONLINE_ROOM_NAME];
    char    room_id[ONLINE_ID_LEN];
    int32_t team;             /* NEW: CHANGE_CAR's team */
} OnlineAction;

/* ---- the host side ---------------------------------------------------------------------------------------------- */
/* publish the whole state (copied; serial is set by the link) */
void online_link_publish(const OnlineState *state);
/* take the oldest posted action: 1, or 0 when none is waiting */
int  online_link_take_action(OnlineAction *out);
/* a host that runs on the game's thread: pump(user) is called by the screens once per frame, before they read the
 * state (NULL: none). A provider that runs its own thread leaves it NULL. */
void online_link_set_pump(void (*pump)(void *user), void *user);
/* 1 when some host has published at least once (else the screens use the demo provider) */
int  online_link_has_host(void);
/* NEW: open the ONLINE screens from wherever the front end is (a room link, web/online browser/online-page.ts): the title, the
 * after-title screen and the attract mode leave for the MAIN MENU as their START does, the MAIN MENU takes its ONLINE row, and the
 * screens open on the room lobby when the published state has the player in a room, else on ONLINE (its status line says why).
 * Publish the state first. A request made elsewhere (another menu screen, a race) waits until the MAIN MENU. */
void online_link_request_open(void);

/* ---- the screen side -------------------------------------------------------------------------------------------- */
/* run the pump (if any), then copy the latest state: 1 when it changed since `last_serial` */
int  online_link_read(OnlineState *out, uint32_t last_serial);
/* queue an action (a full queue drops the oldest); returns the queue length */
int  online_link_post(const OnlineAction *action);
/* NEW: the host's open request (online_link_request_open) is pending; take it (1 once) */
int  online_link_open_requested(void);
int  online_link_take_open(void);
/* forget everything (state, queue, pump, open request): a new boot */
void online_link_reset(void);
/* where the ONLINE screens are, for hosts that drive them unattended (the web host's end-to-end test): the screen
 * (0 ONLINE, 1 CREATE ROOM, 2 BROWSE ROOMS, 3 the room lobby, 4 RESULTS) * 16 + the selected row, + 256 while a name
 * entry is open; 512 + the selected row on the MAIN MENU; -1 elsewhere (boot_online.c) */
int  online_screens_where(void);
/* the place (0 = first) ONLINE RESULTS gives this player in the last results ("YOU FINISHED ..."); -1 when none */
int  online_screens_your_place(void);
/* NEW: the game's car select (CHANGE CAR) for the web host's end-to-end test: the kind of the row under player 1's cursor
 * (frontend/fe10_carfns1.c fe_car_row_ok: 10 the battle's TEAM), -1 while the car select is not on screen; the team player 1 has (0-3) */
int  online_screens_car_row_kind(void);
int  online_screens_car_team(void);
/* the settings the CREATE ROOM / ROOM SETTINGS screen shows now */
void online_screens_create_settings(OnlineSettings *out);

/* NEW: the battle team of the human seat `seat` of seats[0..count) (a room's or a match's: the same answer from either, from the
 * seats alone, so every peer builds the same match). TEAMS on (teams 1): the team the seat's player picked (OnlineSeat.team); a player
 * with no pick takes the two-team default by human order (0, 1, 0, ..); when every player is on one team that default holds for all (a
 * battle of teams needs two). TEAMS off: every player on a team of his own by human order (0, 1, 2, 3, 0, ..), the pick not counted.
 * -1 for a seat that is not human. online_link.c */
#define ONLINE_TEAMS 4
int  online_battle_team(const OnlineSeat *seats, int count, int teams, int seat);

/* the demo provider (online_demo.c): made-up rooms and players, no network. online_demo_install() publishes its
 * first state and registers its pump. */
void online_demo_install(void);

/* NEW (the online version): the statics of the screens, their mailbox and the demo: this machine's own (its player, room, seat and the fields
 * it saw things at). They are view regions of an online match (gcb_view_regions): out of its snapshots and the sim hash. */
#include <stddef.h>
void boot_online_view_regions(void (*add)(void *user, const void *p, size_t n), void *user);
void online_link_view_regions(void (*add)(void *user, const void *p, size_t n), void *user);
void online_demo_view_regions(void (*add)(void *user, const void *p, size_t n), void *user);

/* names of the enums the screens and hosts share (upper case, the game's character set) */
const char *online_mode_name(int32_t mode);
const char *online_region_name(int32_t region);
const char *online_region_id(int32_t region);        /* the backend's id: "us-east" .. */
const char *online_mode_id(int32_t mode);            /* the backend's id: "race" .. */
int32_t     online_track_count(int32_t mode);
void        online_settings_default(OnlineSettings *s);

#ifdef __cplusplus
}
#endif
#endif
