/*
 * online_demo — the demo provider of the ONLINE screens (NEW, not original behaviour): made-up rooms and players,
 * no network. It serves the contract of online_link.h on the game's thread (its pump runs once per screen frame),
 * so the screens work offline and in the headless runner exactly as they do against a lobby.
 *
 * Behaviour: a fixed room list (one private room, found only by its code); joining seats the player after the room's
 * made-up humans; READY (or START in a room the player created) runs a 3 s countdown in VI fields and then publishes
 * made-up results; the host actions (kick, hand over host, settings) change the room as a lobby would.
 *
 * ROM: none (C helper)
 */
#include "online_link.h"
#include <stdio.h>
#include <string.h>

unsigned int boot_os_field(void);              /* boot_os.c: VI retraces since power-on */

typedef struct {
    const char *name;
    int mode, track, players, ping, phase, region, is_private;
} DemoRoom;

static const DemoRoom demo_rooms[] = {
    { "SKYLINE CLUB",  ONLINE_MODE_RACE,    2,  9,  32, ONLINE_PHASE_LOBBY,  0, 0 },
    { "TURBO TINAS",   ONLINE_MODE_CIRCUIT, 1, 16,  48, ONLINE_PHASE_LOBBY,  0, 0 },
    { "NIGHT RUN",     ONLINE_MODE_RACE,    4, 12,  41, ONLINE_PHASE_RACING, 1, 0 },
    { "BATTLE BOX",    ONLINE_MODE_BATTLE,  0,  6,  55, ONLINE_PHASE_LOBBY,  0, 0 },
    { "STUNT JAM",     ONLINE_MODE_STUNT,   1,  3,  87, ONLINE_PHASE_LOBBY,  2, 0 },
    { "ROOKIES ONLY",  ONLINE_MODE_RACE,    0,  2,  29, ONLINE_PHASE_LOBBY,  0, 0 },
    { "MIDNIGHT 2049", ONLINE_MODE_RACE,    5, 14,  63, ONLINE_PHASE_RACING, 1, 0 },
    { "DRIFT KINGS",   ONLINE_MODE_CIRCUIT, 2,  7, 120, ONLINE_PHASE_LOBBY,  3, 0 },
    { "FOG RACERS",    ONLINE_MODE_RACE,    3,  5,  38, ONLINE_PHASE_LOBBY,  0, 0 },
    { "WINGS UP",      ONLINE_MODE_STUNT,   0,  7,  95, ONLINE_PHASE_LOBBY,  2, 0 },
    { "OVERDRIVE",     ONLINE_MODE_RACE,    1, 16,  44, ONLINE_PHASE_LOBBY,  1, 0 },
    { "LAST LAP",      ONLINE_MODE_BATTLE,  3, 10, 140, ONLINE_PHASE_RACING, 3, 0 },
    { "FRIENDS ONLY",  ONLINE_MODE_RACE,    0,  4,  35, ONLINE_PHASE_LOBBY,  0, 1 },   /* found only by its code */
    { "STUNT MOB",     ONLINE_MODE_STUNT,   2, 15,  52, ONLINE_PHASE_LOBBY,  0, 0 },   /* the player joins as the 16th: ONLINE RESULTS with 16 */
};
#define DEMO_ROOM_COUNT ((int)(sizeof demo_rooms / sizeof demo_rooms[0]))
#define DEMO_PRIVATE_ROOM 12
static const char demo_private_code[] = "K7Q2MX";
static const char *const demo_handles[] = { "SKYLINE", "RACER", "TURBO TINA", "NITRO NED", "ZIPPY", "APEX",
    "VORTEX", "BLAZE", "ROSA", "DUSTY", "QUICKSAND", "MAVERICK", "PIXEL", "JETSTREAM", "COMET", "GRIDLOCK" };
#define DEMO_COUNTDOWN_FIELDS 180u              /* 3 s of VI fields */

static OnlineState demo;
static int demo_filter_mode = -1, demo_filter_region = -1;
static unsigned int countdown_started;          /* VI field the countdown began at; 0: none */
static int race_no;

static void copy_text(char *dst, size_t n, const char *src)
{
    snprintf(dst, n, "%s", src ? src : "");
}

static void set_status(const char *s) { copy_text(demo.status, sizeof demo.status, s); }

static void list_rooms(void)
{
    demo.room_count = 0;
    for (int i = 0; i < DEMO_ROOM_COUNT && demo.room_count < ONLINE_MAX_ROOMS; i++) {
        const DemoRoom *r = &demo_rooms[i];
        if (r->is_private) continue;
        if (demo_filter_mode >= 0 && r->mode != demo_filter_mode) continue;
        if (demo_filter_region >= 0 && r->region != demo_filter_region) continue;
        OnlineRoomSummary *s = &demo.rooms[demo.room_count++];
        memset(s, 0, sizeof *s);
        snprintf(s->id, sizeof s->id, "demo%02d", i);
        copy_text(s->name, sizeof s->name, r->name);
        copy_text(s->host_name, sizeof s->host_name, demo_handles[0]);
        s->mode = r->mode;
        s->track = r->track;
        s->laps = 3;
        s->ai_fill = r->mode == ONLINE_MODE_RACE || r->mode == ONLINE_MODE_CIRCUIT;
        s->region = r->region;
        s->players = r->players;
        s->max_seats = 16;
        s->phase = r->phase;
        s->ping_ms = r->ping;
    }
}

/* the open, AI and closed seats past the humans, from the settings */
static void fill_empty_seats(OnlineRoomState *room)
{
    int ai = room->settings.ai_fill && (room->settings.mode == ONLINE_MODE_RACE || room->settings.mode == ONLINE_MODE_CIRCUIT);
    room->humans = 0;
    for (int s = 0; s < ONLINE_MAX_SEATS; s++) {
        OnlineSeat *seat = &room->seats[s];
        if (seat->kind == ONLINE_SEAT_HUMAN) { room->humans++; continue; }
        memset(seat, 0, sizeof *seat);
        if (s >= room->settings.max_seats) seat->kind = ONLINE_SEAT_CLOSED;
        else if (ai) { seat->kind = ONLINE_SEAT_AI; copy_text(seat->name, sizeof seat->name, "AI DRIVER"); seat->car = (s * 7) % 12; }
        else seat->kind = ONLINE_SEAT_OPEN;
    }
}

static void seat_human(OnlineSeat *seat, const char *name, int car, int ready, int you)
{
    memset(seat, 0, sizeof *seat);
    seat->kind = ONLINE_SEAT_HUMAN;
    copy_text(seat->name, sizeof seat->name, name);
    snprintf(seat->player_id, sizeof seat->player_id, "demo-%s", name);
    seat->car = car;
    seat->ready = ready;
    seat->is_you = you;
    seat->team = -1;
}

static void enter_demo_room(int index)
{
    const DemoRoom *r = &demo_rooms[index];
    OnlineRoomState *room = &demo.room;
    memset(room, 0, sizeof *room);
    room->in_room = 1;
    snprintf(room->id, sizeof room->id, "demo%02d", index);
    copy_text(room->code, sizeof room->code, r->is_private ? demo_private_code : "");
    copy_text(room->name, sizeof room->name, r->name);
    room->is_private = r->is_private;
    room->region = r->region;
    online_settings_default(&room->settings);
    room->settings.mode = r->mode;
    room->settings.track = r->track;
    room->settings.ai_fill = r->mode == ONLINE_MODE_RACE || r->mode == ONLINE_MODE_CIRCUIT;
    int humans = r->players + 1 > ONLINE_MAX_SEATS ? ONLINE_MAX_SEATS : r->players + 1;   /* the room's players and the one joining */
    for (int s = 0; s < humans; s++) {
        int you = s == 1;
        seat_human(&room->seats[s], you ? demo.player_name : demo_handles[s], you ? 2 : (s * 5 + 3) % 12, !you && s % 3 != 2, you);
    }
    room->seats[0].is_host = 1;
    room->your_seat = 1;
    fill_empty_seats(room);
}

static void enter_created_room(const OnlineAction *a)
{
    OnlineRoomState *room = &demo.room;
    memset(room, 0, sizeof *room);
    room->in_room = 1;
    copy_text(room->id, sizeof room->id, "demo-own");
    copy_text(room->code, sizeof room->code, demo_private_code);
    copy_text(room->name, sizeof room->name, a->text[0] ? a->text : "RACER ROOM");
    room->is_private = a->is_private;
    room->region = a->region;
    room->settings = a->settings;
    seat_human(&room->seats[0], demo.player_name, 2, 0, 1);
    room->seats[0].is_host = 1;
    room->your_seat = 0;
    room->you_are_host = 1;
    fill_empty_seats(room);
}

static OnlineSeat *your_seat(void)
{
    int s = demo.room.your_seat;
    return demo.room.in_room && s >= 0 && s < ONLINE_MAX_SEATS ? &demo.room.seats[s] : NULL;
}

/* made-up results: a fixed finishing order over the room's seats, times that grow with the place; a stunt or battle room's carry a
 * score that falls with the place and no time, as a match of those modes reports them */
static void publish_results(void)
{
    static const int order[ONLINE_MAX_SEATS] = { 2, 0, 1, 5, 3, 7, 4, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    OnlineResults *res = &demo.results;
    memset(res, 0, sizeof *res);
    res->valid = 1;
    res->race_no = ++race_no;
    for (int p = 0; p < ONLINE_MAX_SEATS; p++) {
        const OnlineSeat *seat = &demo.room.seats[order[p]];
        if (seat->kind != ONLINE_SEAT_HUMAN && seat->kind != ONLINE_SEAT_AI) continue;
        int n = res->count++;
        res->places[n].seat = order[p];
        res->places[n].kind = seat->kind;
        copy_text(res->places[n].name, sizeof res->places[n].name, seat->name);
        float t = 151.372f + (float)n * 1.917f + (float)(n * n) * 0.113f;
        res->places[n].time_ms = (int)(t * 1000.0f);
        if (demo.room.settings.mode == ONLINE_MODE_STUNT || demo.room.settings.mode == ONLINE_MODE_BATTLE) {
            res->places[n].time_ms = -1;
            res->places[n].score = demo.room.settings.mode == ONLINE_MODE_STUNT ? 48250 - n * 2600 - n * n * 40 : 12 - (n < 12 ? n : 11);
        }
    }
    demo.room.race_no = race_no;
    for (int s = 0; s < ONLINE_MAX_SEATS; s++) demo.room.seats[s].ready = 0;
}

/* the match of a countdown: what a lobby's START produces, from the room */
static void publish_match(int on)
{
    OnlineMatch *m = &demo.match;
    memset(m, 0, sizeof *m);
    if (!on) return;
    m->valid = 1;
    snprintf(m->match_id, sizeof m->match_id, "demo-match-%d", race_no + 1);
    m->race_no = race_no + 1;
    m->mode = demo.room.settings.mode;
    m->track = demo.room.settings.track;
    m->laps = demo.room.settings.laps;
    m->ai_level = demo.room.settings.ai_level;
    m->catch_up = demo.room.settings.catch_up;
    m->teams = demo.room.settings.teams;
    m->points = demo.room.settings.points;
    m->minutes = demo.room.settings.minutes;
    m->seed = 0x2049u + (uint32_t)race_no;
    m->seat_count = demo.room.settings.max_seats;
    for (int s = 0; s < ONLINE_MAX_SEATS; s++) {
        m->seats[s] = demo.room.seats[s];
        if (m->seats[s].is_host) m->host_seat = s;
    }
    m->your_seat = demo.room.your_seat;
    m->input_delay = 2;
    m->start_in_ms = (int32_t)(DEMO_COUNTDOWN_FIELDS * 1000u / 60u);
}

static void handle(const OnlineAction *a)
{
    OnlineSeat *you = your_seat();
    set_status("");
    switch (a->kind) {
    case ONLINE_ACT_SET_NAME:
        copy_text(demo.player_name, sizeof demo.player_name, a->text);
        if (you) copy_text(you->name, sizeof you->name, a->text);
        break;
    case ONLINE_ACT_BROWSE:
        demo_filter_mode = a->filter_mode;
        demo_filter_region = a->filter_region;
        list_rooms();
        break;
    case ONLINE_ACT_CREATE:
        enter_created_room(a);
        break;
    case ONLINE_ACT_JOIN:
        for (int i = 0; i < DEMO_ROOM_COUNT; i++) {
            char id[ONLINE_ID_LEN];
            snprintf(id, sizeof id, "demo%02d", i);
            if (strcmp(id, a->room_id) != 0) continue;
            if (demo_rooms[i].players >= 16) { set_status("ROOM IS FULL"); return; }
            enter_demo_room(i);
            return;
        }
        set_status("ROOM CLOSED");
        break;
    case ONLINE_ACT_JOIN_CODE:
        if (strlen(a->text) != 6) { set_status("CODES HAVE 6 CHARACTERS"); break; }
        enter_demo_room(DEMO_PRIVATE_ROOM);
        break;
    case ONLINE_ACT_QUICK:
        enter_demo_room(0);
        break;
    case ONLINE_ACT_READY:
        if (!you) break;
        you->ready = a->value != 0;
        countdown_started = you->ready ? boot_os_field() | 1u : 0;
        publish_match(you->ready);
        break;
    case ONLINE_ACT_START:
        if (demo.room.you_are_host) { countdown_started = boot_os_field() | 1u; publish_match(1); }
        break;
    case ONLINE_ACT_LEAVE:
        memset(&demo.room, 0, sizeof demo.room);
        demo.room.your_seat = -1;
        countdown_started = 0;
        publish_match(0);
        break;
    case ONLINE_ACT_CHANGE_CAR:
        if (you) { you->car = a->value; you->colour = a->value2; you->team = a->team; }
        break;
    case ONLINE_ACT_KICK:
        if (demo.room.you_are_host && a->value >= 0 && a->value < ONLINE_MAX_SEATS && a->value != demo.room.your_seat) {
            demo.room.seats[a->value].kind = ONLINE_SEAT_OPEN;
            fill_empty_seats(&demo.room);
        }
        break;
    case ONLINE_ACT_HAND_HOST:
        if (demo.room.you_are_host && a->value >= 0 && a->value < ONLINE_MAX_SEATS &&
            demo.room.seats[a->value].kind == ONLINE_SEAT_HUMAN && a->value != demo.room.your_seat) {
            for (int s = 0; s < ONLINE_MAX_SEATS; s++) demo.room.seats[s].is_host = s == a->value;
            demo.room.you_are_host = 0;
        }
        break;
    case ONLINE_ACT_SETTINGS:
        if (demo.room.you_are_host) {
            demo.room.settings = a->settings;
            if (a->text[0]) copy_text(demo.room.name, sizeof demo.room.name, a->text);
            demo.room.is_private = a->is_private;
            for (int s = 0; s < ONLINE_MAX_SEATS; s++)
                if (demo.room.seats[s].kind == ONLINE_SEAT_HUMAN && s >= demo.room.settings.max_seats && s != demo.room.your_seat)
                    demo.room.seats[s].kind = ONLINE_SEAT_OPEN;
            fill_empty_seats(&demo.room);
        }
        break;
    case ONLINE_ACT_REMATCH:
    case ONLINE_ACT_MATCH_DONE:
        demo.results.valid = 0;
        break;
    default:
        break;
    }
}

static void demo_pump(void *user)
{
    (void)user;
    OnlineAction a;
    int changed = 0;
    while (online_link_take_action(&a)) { handle(&a); changed = 1; }
    if (countdown_started && boot_os_field() - countdown_started >= DEMO_COUNTDOWN_FIELDS) {
        countdown_started = 0;
        publish_match(0);
        publish_results();
        changed = 1;
    }
    demo.busy = 0;
    if (changed) online_link_publish(&demo);
}

void online_demo_install(void)
{
    memset(&demo, 0, sizeof demo);
    demo.connection = ONLINE_LINK_CONNECTED;
    copy_text(demo.player_name, sizeof demo.player_name, "RACER");
    copy_text(demo.region_name, sizeof demo.region_name, online_region_name(ONLINE_REGION_US_EAST));
    demo.room.your_seat = -1;
    demo_filter_mode = demo_filter_region = -1;
    countdown_started = 0;
    race_no = 0;
    list_rooms();
    online_link_publish(&demo);
    online_link_set_pump(demo_pump, NULL);
}

/* the demo's made-up lobby (this machine's): a view region of an online match (gcb_view_regions) */
void online_demo_view_regions(void (*add)(void *user, const void *p, size_t n), void *user)
{
    add(user, &demo, sizeof demo);
    add(user, &demo_filter_mode, sizeof demo_filter_mode);
    add(user, &demo_filter_region, sizeof demo_filter_region);
    add(user, &countdown_started, sizeof countdown_started);
    add(user, &race_no, sizeof race_no);
}
