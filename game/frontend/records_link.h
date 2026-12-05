/*
 * records_link — the contract between the game's records screens and a host that serves the online leaderboards
 * (NEW, not original behaviour; references/front-end-screens.md "Online records").
 *
 * The screens never talk to a network. RECORDS (fe10_ptrec.c / fe10_ptpg.c, through records_online.c) and the post-race
 * top-5 table (postrace_screen_draw.c) read one RecordsState that a host publishes (the board asked for with its top
 * rows, the player's own best and rank, the posting of the last run) and post RecordsActions (show a board, race an
 * entry's ghost, run a TIME TRIAL). The host is the web page (web/online/src/records-host.ts): it fetches the lobby's boards, and for
 * RACE GHOST it starts a solo run of the board in a fresh match instance with the entry's ghost, posts the result and
 * hands the screens back the outcome.
 *
 * With no host (records_link_has_host() == 0) the screens are the original ones: they read nothing from here and show
 * only the Controller Pak's records. The ONLINE screens' mailbox (boot/online_link.h) is the model: one mutex, whole
 * records copied, plain C types (int32 fields, fixed-size char arrays) so a host in any language can fill them.
 *
 * ROM: none (C helper)
 */
#ifndef GC_RECORDS_LINK_H
#define GC_RECORDS_LINK_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define RECORDS_ROWS        10   /* the top rows of a board the screens show */
#define RECORDS_NAME_LEN    16   /* player names 1-12 characters, the game's character set */
#define RECORDS_RUN_ID_LEN  24   /* the lobby's run ids ("run" + 16 hex) */
#define RECORDS_MESSAGE_LEN 48
#define RECORDS_RACE_TRACKS 6
#define RECORDS_STUNT_ARENAS 4

/* what a board ranks (the lobby's boards, online/lib/leaderboards/boards.ts) */
typedef enum { RECORDS_METRIC_TIME, RECORDS_METRIC_LAP, RECORDS_METRIC_STUNT, RECORDS_METRIC_COUNT } RecordsMetric;
typedef enum { RECORDS_DIR_FORWARD, RECORDS_DIR_MIRROR, RECORDS_DIR_BACKWARD, RECORDS_DIR_COUNT } RecordsDirection;
typedef enum {
    RECORDS_BOARD_NONE,       /* nothing asked yet */
    RECORDS_BOARD_LOADING,    /* the host is fetching `key` */
    RECORDS_BOARD_READY,
    RECORDS_BOARD_ERROR       /* message says why */
} RecordsBoardStatus;
typedef enum {
    RECORDS_POST_NONE,
    RECORDS_POST_POSTING,     /* the run is being verified by the lobby */
    RECORDS_POST_POSTED,      /* value, rank, improved, best */
    RECORDS_POST_FAILED,      /* message says why */
    RECORDS_POST_NOT_RANKED   /* the run did not finish (or was quit): nothing posted */
} RecordsPostState;
typedef enum { RECORDS_LINK_OFFLINE, RECORDS_LINK_CONNECTED, RECORDS_LINK_ERROR } RecordsConnection;

/* one board: race time or best lap of a race track (0-5) in a direction, or the stunt score of an arena (0-3) */
typedef struct {
    int32_t metric;           /* RecordsMetric */
    int32_t track;
    int32_t direction;        /* RecordsDirection; FORWARD for a stunt arena */
} RecordsBoardKey;

typedef struct {
    int32_t rank;             /* 1: first */
    char    name[RECORDS_NAME_LEN];
    int32_t value;            /* a time in ms, or a stunt score */
    int32_t car;              /* 0-12, the game's car list order */
    int32_t ghost;            /* 1: the entry's ghost replays on this build (its run is valid for it) */
    char    run_id[RECORDS_RUN_ID_LEN];
} RecordsEntry;

/* the posting of the last run of the boards */
typedef struct {
    int32_t state;            /* RecordsPostState */
    RecordsBoardKey key;      /* the board it ranks on first (a race: its race time board) */
    int32_t value;            /* the run's result on that board */
    int32_t rank;             /* 1: first; 0 when unknown */
    int32_t improved;         /* a new personal best */
    int32_t best;             /* the player's best on that board after the post */
    char    message[RECORDS_MESSAGE_LEN];
    int32_t has_ghost;        /* the run raced a ghost: its name and its result on `key` */
    char    ghost_name[RECORDS_NAME_LEN];
    int32_t ghost_value;
} RecordsPost;

/* everything the screens show */
typedef struct {
    uint32_t serial;          /* bumped by every publish */
    int32_t connection;       /* RecordsConnection */
    char    player_name[RECORDS_NAME_LEN];
    RecordsBoardKey key;      /* the board below */
    int32_t status;           /* RecordsBoardStatus */
    char    message[RECORDS_MESSAGE_LEN];
    int32_t total;            /* entries on the board */
    int32_t count;            /* rows in entries (<= RECORDS_ROWS) */
    RecordsEntry entries[RECORDS_ROWS];
    int32_t has_you;          /* the player has an entry on the board */
    RecordsEntry you;
    int32_t board_run;        /* this instance is racing a run of the boards: the post-race table shows `post` */
    RecordsPost post;
    int32_t trials;           /* the host runs TIME TRIAL (RECORDS_ACT_TRIAL): the MAIN MENU offers it */
} RecordsState;

typedef enum {
    RECORDS_ACT_NONE,
    RECORDS_ACT_SHOW_BOARD,   /* key: fetch and publish this board */
    RECORDS_ACT_RACE_GHOST,   /* key, run_id, value (the entry's car): a solo run on the board with that entry's ghost */
    RECORDS_ACT_TRIAL,        /* key (a race time board or a stunt board), value (the car), paint, run_id (the ghost's run; "" none):
                               * TIME TRIAL, a solo run on the board, posted at its end */
    RECORDS_ACT_COUNT
} RecordsActionKind;

typedef struct {
    int32_t kind;             /* RecordsActionKind */
    RecordsBoardKey key;
    int32_t value;
    char    run_id[RECORDS_RUN_ID_LEN];
    int32_t paint;            /* TRIAL: -1 the car's own, 0-2 */
} RecordsAction;

/* ---- the host side ---------------------------------------------------------------------------------------------- */
/* publish the whole state (copied; serial is set by the link). The first publish installs the online source. */
void records_link_publish(const RecordsState *state);
/* take the oldest posted action: 1, or 0 when none is waiting */
int  records_link_take_action(RecordsAction *out);
/* 1 once a host has published: the records screens then offer the online boards */
int  records_link_has_host(void);
/* a host that runs on the game's thread: pump(user) is called by the screens before they read the state (NULL: none) */
void records_link_set_pump(void (*pump)(void *user), void *user);

/* ---- the screen side -------------------------------------------------------------------------------------------- */
/* copy the latest state: 1 when it changed since `last_serial` */
int  records_link_read(RecordsState *out, uint32_t last_serial);
/* queue an action (a full queue drops the oldest); returns the queue length */
int  records_link_post(const RecordsAction *action);
/* forget everything (state, queue, host) */
void records_link_reset(void);
/* the mailbox's statics: this machine's own view (gcb_view_regions: out of an online match's snapshots and sim hash) */
void records_link_view_regions(void (*add)(void *user, const void *p, size_t n), void *user);

/* a board's value as the screens print it: a time "01:23.456" (ms), or a stunt score */
void records_value_text(char *out, size_t size, int32_t metric, int32_t value);
/* the posting's run against the ghost it raced, one line ("" when it raced none or has no result yet) */
void records_vs_ghost_text(char *out, size_t size, const RecordsPost *post);

/* where the records screens' online view is, for hosts that drive them unattended (the web host's end-to-end test):
 * -1 not shown; else 0 the board's two header rows, 1 + i the board's entry i, + 16 while the RACE GHOST prompt is open */
int  records_online_where(void);
/* the online view's statics (records_online.c): view regions as above */
void records_online_view_regions(void (*add)(void *user, const void *p, size_t n), void *user);

#ifdef __cplusplus
}
#endif
#endif
