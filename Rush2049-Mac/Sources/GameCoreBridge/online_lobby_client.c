/* GameCoreBridge/online_lobby_client.c -- a lobby client for the native development bridge (NEW, not original
 * behaviour; online_lobby_client.h). HOST code: plain HTTP/1.1 over a blocking TCP socket, a small JSON reader, and
 * the mapping from the lobby's rooms and match requests (online/lib/server/rooms.ts) to the screens' OnlineState. */
#include "online_lobby_client.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define LOBBY_HAVE_SOCKETS 1
#endif

/* the build hash a room checks (peers in one room run one build): the native development builds share this one; the
 * seed bots of online/dev/seed-lobby.ts use it too */
#define LOBBY_BUILD_HASH "20490001"
/* the peer protocol's version (online/lib/protocol/types.ts PROTOCOL_VERSION): the lobby lets only its own version into the rooms */
#define ONLINE_PROTOCOL_VERSION 3   /* 3: spectators (WATCH / SNAPSHOT); this client does not serve or take them */

double lobby_client_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

/* ---- JSON: a reader over one response body ------------------------------------------------------------------------
 * The body is parsed into a flat array of nodes; objects and arrays know their first child and every node its next
 * sibling. Strings are decoded in place (escapes resolved, NUL-terminated). */
enum { J_NULL, J_FALSE, J_TRUE, J_NUMBER, J_STRING, J_ARRAY, J_OBJECT };
typedef struct { int type; const char *key; const char *str; double num; int child, next; } JsonNode;
typedef struct { JsonNode *nodes; int count, cap; char *at; int failed; } JsonDoc;

static int json_new(JsonDoc *d, int type)
{
    if (d->count == d->cap) {
        int cap = d->cap ? d->cap * 2 : 256;
        JsonNode *n = realloc(d->nodes, (size_t)cap * sizeof *n);
        if (!n) { d->failed = 1; return -1; }
        d->nodes = n;
        d->cap = cap;
    }
    JsonNode *n = &d->nodes[d->count];
    memset(n, 0, sizeof *n);
    n->type = type;
    n->child = n->next = -1;
    return d->count++;
}
static void json_space(JsonDoc *d) { while (*d->at && isspace((unsigned char)*d->at)) d->at++; }
static char *json_string(JsonDoc *d)
{
    char *out = ++d->at, *w = out;                 /* past the opening quote; decoded in place */
    while (*d->at && *d->at != '"') {
        char c = *d->at++;
        if (c != '\\') { *w++ = c; continue; }
        c = *d->at++;
        switch (c) {
        case 'n': *w++ = '\n'; break;
        case 't': *w++ = '\t'; break;
        case 'r': *w++ = '\r'; break;
        case 'b': *w++ = '\b'; break;
        case 'f': *w++ = '\f'; break;
        case 'u': {                                 /* the lobby sends ASCII; anything else becomes '?' */
            unsigned v = 0;
            for (int i = 0; i < 4 && isxdigit((unsigned char)*d->at); i++, d->at++)
                v = v * 16 + (unsigned)(isdigit((unsigned char)*d->at) ? *d->at - '0' : (tolower((unsigned char)*d->at) - 'a' + 10));
            *w++ = v < 0x80 ? (char)v : '?';
            break; }
        case 0: d->failed = 1; return out;
        default: *w++ = c; break;
        }
    }
    if (*d->at != '"') { d->failed = 1; return out; }
    d->at++;
    *w = 0;
    return out;
}
static int json_value(JsonDoc *d, int depth)
{
    json_space(d);
    if (depth > 32) { d->failed = 1; return -1; }
    char c = *d->at;
    int id;
    if (c == '{' || c == '[') {
        int object = c == '{';
        id = json_new(d, object ? J_OBJECT : J_ARRAY);
        if (id < 0) return -1;
        d->at++;
        int last = -1;
        for (;;) {
            json_space(d);
            if (*d->at == (object ? '}' : ']')) { d->at++; break; }
            const char *key = NULL;
            if (object) {
                if (*d->at != '"') { d->failed = 1; return -1; }
                key = json_string(d);
                json_space(d);
                if (*d->at != ':') { d->failed = 1; return -1; }
                d->at++;
            }
            int child = json_value(d, depth + 1);
            if (child < 0) return -1;
            d->nodes[child].key = key;
            if (last < 0) d->nodes[id].child = child; else d->nodes[last].next = child;
            last = child;
            json_space(d);
            if (*d->at == ',') { d->at++; continue; }
            if (*d->at == (object ? '}' : ']')) { d->at++; break; }
            d->failed = 1;
            return -1;
        }
        return id;
    }
    if (c == '"') {
        id = json_new(d, J_STRING);
        if (id < 0) return -1;
        const char *s = json_string(d);
        d->nodes[id].str = s;
        return id;
    }
    if (!strncmp(d->at, "true", 4)) { d->at += 4; return json_new(d, J_TRUE); }
    if (!strncmp(d->at, "false", 5)) { d->at += 5; return json_new(d, J_FALSE); }
    if (!strncmp(d->at, "null", 4)) { d->at += 4; return json_new(d, J_NULL); }
    char *end;
    double v = strtod(d->at, &end);
    if (end == d->at) { d->failed = 1; return -1; }
    d->at = end;
    id = json_new(d, J_NUMBER);
    if (id >= 0) d->nodes[id].num = v;
    return id;
}
static int json_parse(JsonDoc *d, char *text)
{
    memset(d, 0, sizeof *d);
    d->at = text;
    int root = json_value(d, 0);
    return d->failed ? -1 : root;
}
static void json_free(JsonDoc *d) { free(d->nodes); d->nodes = NULL; }
static int json_get(const JsonDoc *d, int obj, const char *key)
{
    if (obj < 0 || d->nodes[obj].type != J_OBJECT) return -1;
    for (int c = d->nodes[obj].child; c >= 0; c = d->nodes[c].next)
        if (d->nodes[c].key && !strcmp(d->nodes[c].key, key)) return c;
    return -1;
}
static double json_num(const JsonDoc *d, int obj, const char *key, double fallback)
{
    int n = json_get(d, obj, key);
    return n >= 0 && d->nodes[n].type == J_NUMBER ? d->nodes[n].num : fallback;
}
static int json_bool(const JsonDoc *d, int obj, const char *key)
{
    int n = json_get(d, obj, key);
    return n >= 0 && d->nodes[n].type == J_TRUE;
}
static const char *json_str(const JsonDoc *d, int obj, const char *key)
{
    int n = json_get(d, obj, key);
    return n >= 0 && d->nodes[n].type == J_STRING ? d->nodes[n].str : "";
}

/* ---- JSON writing (request bodies: only the lobby's names and numbers go in, from the game's character set) ---------- */
typedef struct { char buf[1024]; int len; } JsonOut;
static void out_raw(JsonOut *o, const char *s)
{
    int n = (int)strlen(s);
    if (o->len + n < (int)sizeof o->buf) { memcpy(o->buf + o->len, s, (size_t)n); o->len += n; o->buf[o->len] = 0; }
}
static void out_key(JsonOut *o, const char *key)
{
    if (o->len > 1) out_raw(o, ",");
    out_raw(o, "\"");
    out_raw(o, key);
    out_raw(o, "\":");
}
static void out_str(JsonOut *o, const char *key, const char *value)
{
    char esc[96];
    int n = 0;
    for (const char *p = value; *p && n < (int)sizeof esc - 3; p++) {
        if (*p == '"' || *p == '\\') esc[n++] = '\\';
        esc[n++] = (unsigned char)*p < 0x20 ? ' ' : *p;
    }
    esc[n] = 0;
    out_key(o, key);
    out_raw(o, "\"");
    out_raw(o, esc);
    out_raw(o, "\"");
}
static void out_int(JsonOut *o, const char *key, int value)
{
    char b[24];
    snprintf(b, sizeof b, "%d", value);
    out_key(o, key);
    out_raw(o, b);
}
static void out_bool(JsonOut *o, const char *key, int value) { out_key(o, key); out_raw(o, value ? "true" : "false"); }
static void out_open(JsonOut *o) { o->len = 0; o->buf[0] = 0; out_raw(o, "{"); }
static void out_close(JsonOut *o) { out_raw(o, "}"); }

/* ---- HTTP -------------------------------------------------------------------------------------------------------- */
typedef struct { int status; char *body; } HttpReply;     /* status 0: no connection; body malloc'd, NUL-terminated */

#ifdef LOBBY_HAVE_SOCKETS
static int connect_to(const OnlineLobbyClient *c)
{
    char port[8];
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port, sizeof port, "%d", c->port);
    if (getaddrinfo(c->host, port, &hints, &res) != 0 || !res) return -1;
    int fd = -1;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        struct timeval tv = { c->timeout_ms / 1000, (c->timeout_ms % 1000) * 1000 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#ifdef SO_NOSIGPIPE
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}
static int send_all(int fd, const char *p, size_t n)
{
    while (n > 0) {
#ifdef MSG_NOSIGNAL
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
#else
        ssize_t w = send(fd, p, n, 0);
#endif
        if (w <= 0) return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}
/* a chunked body decoded in place */
static void dechunk(char *body)
{
    char *r = body, *w = body;
    for (;;) {
        long n = strtol(r, &r, 16);
        r = strstr(r, "\r\n");
        if (!r || n <= 0) break;
        r += 2;
        memmove(w, r, (size_t)n);
        w += n;
        r += n;
        if (!strncmp(r, "\r\n", 2)) r += 2;
    }
    *w = 0;
}
static HttpReply http_call(OnlineLobbyClient *c, const char *method, const char *path, const char *body)
{
    HttpReply reply = { 0, NULL };
    int fd = connect_to(c);
    c->requests++;
    if (fd < 0) return reply;
    char head[1024];
    int blen = body ? (int)strlen(body) : 0;
    int n = snprintf(head, sizeof head, "%s %s HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\nAccept: application/json\r\n",
                     method, path, c->host, c->port);
    if (c->token[0]) n += snprintf(head + n, sizeof head - (size_t)n, "Authorization: Bearer %s\r\n", c->token);
    if (c->forwarded_for[0]) n += snprintf(head + n, sizeof head - (size_t)n, "X-Forwarded-For: %s\r\n", c->forwarded_for);
    /* the lobby turns a client of another peer protocol away from the rooms (online/lib/server/router.ts checkProtocol) */
    n += snprintf(head + n, sizeof head - (size_t)n, "X-Rush-Protocol: %d\r\n", ONLINE_PROTOCOL_VERSION);
    if (body) n += snprintf(head + n, sizeof head - (size_t)n, "Content-Type: application/json\r\nContent-Length: %d\r\n", blen);
    n += snprintf(head + n, sizeof head - (size_t)n, "\r\n");
    if (send_all(fd, head, (size_t)n) || (body && send_all(fd, body, (size_t)blen))) { close(fd); return reply; }
    size_t cap = 8192, len = 0;
    char *buf = malloc(cap);
    for (;;) {
        if (len + 4096 + 1 > cap) { cap *= 2; char *nb = realloc(buf, cap); if (!nb) break; buf = nb; }
        ssize_t r = recv(fd, buf + len, cap - len - 1, 0);
        if (r <= 0) break;
        len += (size_t)r;
    }
    close(fd);
    buf[len] = 0;
    char *sep = strstr(buf, "\r\n\r\n");
    if (strncmp(buf, "HTTP/1.", 7) != 0 || !sep) { free(buf); return reply; }
    reply.status = atoi(buf + 9);
    *sep = 0;
    int chunked = 0;
    for (char *h = buf; *h; h++) {
        if (*h == '\n' && !strncasecmp(h + 1, "transfer-encoding:", 18) && strstr(h, "chunked")) chunked = 1;
    }
    char *content = sep + 4;
    memmove(buf, content, strlen(content) + 1);
    if (chunked) dechunk(buf);
    reply.body = buf;
    return reply;
}
#else
static HttpReply http_call(OnlineLobbyClient *c, const char *method, const char *path, const char *body)
{
    (void)c; (void)method; (void)path; (void)body;
    HttpReply reply = { 0, NULL };
    return reply;                                   /* no sockets in this build: the lobby is unreachable */
}
#endif

/* one call; on success the parsed body in *doc (root returned), else -1 with the status line set */
static int lobby_call(OnlineLobbyClient *c, const char *method, const char *path, const char *body, JsonDoc *doc, HttpReply *keep)
{
    HttpReply r = http_call(c, method, path, body);
    memset(doc, 0, sizeof *doc);
    *keep = r;
    if (r.status == 0) {
        c->state.connection = ONLINE_LINK_ERROR;
        snprintf(c->state.status, sizeof c->state.status, "LOBBY UNREACHABLE");
        snprintf(c->last_error, sizeof c->last_error, "unreachable");
        return -1;
    }
    int root = r.body ? json_parse(doc, r.body) : -1;
    if (r.status >= 200 && r.status < 300 && root >= 0) { c->last_error[0] = 0; return root; }
    const char *code = root >= 0 ? json_str(doc, root, "error") : "";
    snprintf(c->last_error, sizeof c->last_error, "%s", code[0] ? code : "http");
    static const struct { const char *code, *text; } texts[] = {
        { "room_full", "ROOM IS FULL" }, { "room_not_found", "ROOM CLOSED" }, { "code_not_found", "NO ROOM WITH THAT CODE" },
        { "bad_code", "CODES HAVE 6 CHARACTERS" }, { "private_room", "PRIVATE ROOM - JOIN BY CODE" }, { "kicked", "YOU WERE KICKED" },
        { "not_ready", "NOT EVERYONE IS READY" }, { "not_enough_players", "NOT ENOUGH PLAYERS" }, { "not_host", "ONLY THE HOST CAN" },
        { "race_in_progress", "RACE IN PROGRESS" }, { "build_mismatch", "DIFFERENT GAME BUILD" }, { "rate_limited", "TOO FAST - WAIT A MOMENT" },
        { "unauthorized", "SESSION EXPIRED" }, { "bad_name", "NAME NOT ALLOWED" }, { "name_blocked", "NAME NOT ALLOWED" },
        { "busy", "LOBBY BUSY" },
    };
    const char *text = NULL;
    for (size_t i = 0; i < sizeof texts / sizeof texts[0]; i++) if (!strcmp(texts[i].code, code)) text = texts[i].text;
    if (text) snprintf(c->state.status, sizeof c->state.status, "%s", text);
    else {
        snprintf(c->state.status, sizeof c->state.status, "LOBBY ERROR %s", code[0] ? code : "");
        for (char *p = c->state.status; *p; p++) *p = (char)toupper((unsigned char)*p);
    }
    if (!strcmp(code, "unauthorized")) c->token[0] = 0;   /* a new session on the next connect */
    return -1;
}
static void lobby_done(JsonDoc *doc, HttpReply *r) { json_free(doc); free(r->body); r->body = NULL; }

/* ---- the lobby's records -> the screens' state ---------------------------------------------------------------- */
static int mode_of(const char *id)
{
    for (int m = 0; m < ONLINE_MODE_COUNT; m++) if (!strcmp(online_mode_id(m), id)) return m;
    return ONLINE_MODE_RACE;
}
static int region_of(const char *id)
{
    for (int r = 0; r < ONLINE_REGION_COUNT; r++) if (!strcmp(online_region_id(r), id)) return r;
    return ONLINE_REGION_US_EAST;
}
static void copy_upper(char *dst, size_t n, const char *src)
{
    size_t i = 0;
    for (; src[i] && i + 1 < n; i++) dst[i] = (char)toupper((unsigned char)src[i]);
    dst[i] = 0;
}
static void read_settings(const JsonDoc *d, int s, OnlineSettings *out)
{
    online_settings_default(out);
    if (s < 0) return;
    out->mode = mode_of(json_str(d, s, "mode"));
    out->track = (int)json_num(d, s, "track", out->track);
    out->laps = (int)json_num(d, s, "laps", out->laps);
    out->max_seats = (int)json_num(d, s, "maxSeats", out->max_seats);
    out->ai_fill = json_bool(d, s, "aiFill");
    out->ai_level = (int)json_num(d, s, "aiLevel", out->ai_level);
    out->catch_up = json_bool(d, s, "catchUp");
    out->teams = json_bool(d, s, "teams");
    out->points = (int)json_num(d, s, "points", out->points);
    out->minutes = (int)json_num(d, s, "minutes", out->minutes);
}
static void read_match(OnlineLobbyClient *c, const JsonDoc *d, int m)
{
    OnlineMatch *out = &c->state.match;
    memset(out, 0, sizeof *out);
    if (m < 0 || d->nodes[m].type != J_OBJECT) return;
    out->valid = 1;
    snprintf(out->match_id, sizeof out->match_id, "%s", json_str(d, m, "matchId"));
    out->race_no = (int)json_num(d, m, "raceNo", 0);
    out->mode = mode_of(json_str(d, m, "mode"));
    out->track = (int)json_num(d, m, "track", 0);
    out->laps = (int)json_num(d, m, "laps", 3);
    out->ai_level = (int)json_num(d, m, "aiLevel", 0);
    out->catch_up = json_bool(d, m, "catchUp");
    out->teams = json_bool(d, m, "teams");
    out->points = (int)json_num(d, m, "points", 5);
    out->minutes = (int)json_num(d, m, "minutes", 3);
    out->seed = (uint32_t)json_num(d, m, "seed", 0);
    out->seat_count = (int)json_num(d, m, "seatCount", 0);
    out->host_seat = (int)json_num(d, m, "hostSeat", 0);
    out->input_delay = (int)json_num(d, m, "inputDelay", 2);
    out->circuit_race = (int)json_num(d, m, "circuitRace", 0);
    int standings = json_get(d, m, "standings");   /* a circuit series: each seat's points so far */
    int k = 0;
    for (int p = standings >= 0 && d->nodes[standings].type == J_ARRAY ? d->nodes[standings].child : -1; p >= 0 && k < ONLINE_MAX_SEATS; p = d->nodes[p].next, k++)
        out->standings[k] = d->nodes[p].type == J_NUMBER ? (int)d->nodes[p].num : 0;
    double left = json_num(d, m, "startAt", 0) - (lobby_client_now_ms() + c->server_offset_ms);
    out->start_in_ms = left > 0 ? (int32_t)left : 0;
    out->your_seat = -1;
    int seats = json_get(d, m, "seats");
    for (int s = seats >= 0 ? d->nodes[seats].child : -1; s >= 0; s = d->nodes[s].next) {
        int i = (int)json_num(d, s, "seat", -1);
        if (i < 0 || i >= ONLINE_MAX_SEATS) continue;
        OnlineSeat *seat = &out->seats[i];
        const char *kind = json_str(d, s, "kind");
        seat->kind = !strcmp(kind, "human") ? ONLINE_SEAT_HUMAN : !strcmp(kind, "ai") ? ONLINE_SEAT_AI : ONLINE_SEAT_OPEN;
        snprintf(seat->player_id, sizeof seat->player_id, "%s", json_str(d, s, "playerId"));
        copy_upper(seat->name, sizeof seat->name, json_str(d, s, "name"));
        seat->car = (int)json_num(d, s, "car", 0);
        seat->colour = (int)json_num(d, s, "colour", 0);
        seat->is_host = i == out->host_seat;
        seat->is_you = seat->kind == ONLINE_SEAT_HUMAN && !strcmp(seat->player_id, c->player_id);
        if (seat->is_you) out->your_seat = i;
    }
}
static void read_room(OnlineLobbyClient *c, const JsonDoc *d, int r)
{
    OnlineRoomState *out = &c->state.room;
    memset(out, 0, sizeof *out);
    out->your_seat = -1;
    if (r < 0 || d->nodes[r].type != J_OBJECT) { memset(&c->state.match, 0, sizeof c->state.match); return; }
    out->in_room = 1;
    snprintf(out->id, sizeof out->id, "%s", json_str(d, r, "id"));
    snprintf(out->code, sizeof out->code, "%s", json_str(d, r, "code"));
    copy_upper(out->name, sizeof out->name, json_str(d, r, "name"));
    out->is_private = !strcmp(json_str(d, r, "visibility"), "private");
    out->region = region_of(json_str(d, r, "region"));
    out->phase = !strcmp(json_str(d, r, "phase"), "racing") ? ONLINE_PHASE_RACING : ONLINE_PHASE_LOBBY;
    out->race_no = (int)json_num(d, r, "raceNo", 0);
    read_settings(d, json_get(d, r, "settings"), &out->settings);
    const char *host = json_str(d, r, "hostId");
    int members = json_get(d, r, "members");
    for (int m = members >= 0 ? d->nodes[members].child : -1; m >= 0; m = d->nodes[m].next) {
        int i = (int)json_num(d, m, "seat", -1);
        if (i < 0 || i >= ONLINE_MAX_SEATS) continue;
        OnlineSeat *seat = &out->seats[i];
        seat->kind = ONLINE_SEAT_HUMAN;
        snprintf(seat->player_id, sizeof seat->player_id, "%s", json_str(d, m, "playerId"));
        copy_upper(seat->name, sizeof seat->name, json_str(d, m, "name"));
        seat->car = (int)json_num(d, m, "car", 0);
        seat->colour = (int)json_num(d, m, "colour", 0);
        seat->ready = json_bool(d, m, "ready");
        seat->is_host = !strcmp(seat->player_id, host);
        seat->is_you = !strcmp(seat->player_id, c->player_id);
        if (seat->is_you) { out->your_seat = i; out->you_are_host = seat->is_host; }
        out->humans++;
    }
    int ai = out->settings.ai_fill && (out->settings.mode == ONLINE_MODE_RACE || out->settings.mode == ONLINE_MODE_CIRCUIT);
    for (int i = 0; i < ONLINE_MAX_SEATS; i++) {
        OnlineSeat *seat = &out->seats[i];
        if (seat->kind == ONLINE_SEAT_HUMAN) continue;
        if (i >= out->settings.max_seats) seat->kind = ONLINE_SEAT_CLOSED;
        else if (ai) { seat->kind = ONLINE_SEAT_AI; snprintf(seat->name, sizeof seat->name, "AI DRIVER"); seat->car = (i * 7) % 12; }
        else seat->kind = ONLINE_SEAT_OPEN;
    }
    read_match(c, d, json_get(d, r, "match"));
    /* NEW: while racing, the room seats in the running race (a player who joined during it waits) and the race's time so far */
    out->race_ms = -1;
    if (out->phase == ONLINE_PHASE_RACING && c->state.match.valid) {
        const OnlineMatch *m = &c->state.match;
        for (int i = 0; i < ONLINE_MAX_SEATS; i++) {
            if (out->seats[i].kind != ONLINE_SEAT_HUMAN) continue;
            for (int k = 0; k < ONLINE_MAX_SEATS; k++)
                if (m->seats[k].kind == ONLINE_SEAT_HUMAN && !strcmp(m->seats[k].player_id, out->seats[i].player_id)) out->race_seats |= 1 << i;
        }
        double ago = (lobby_client_now_ms() + c->server_offset_ms) - json_num(d, json_get(d, r, "match"), "startAt", 0);
        out->race_ms = ago > 0 ? (int32_t)ago : 0;
    }
}
static void read_room_list(OnlineLobbyClient *c, const JsonDoc *d, int root)
{
    c->state.room_count = 0;
    int rooms = json_get(d, root, "rooms");
    for (int r = rooms >= 0 ? d->nodes[rooms].child : -1; r >= 0 && c->state.room_count < ONLINE_MAX_ROOMS; r = d->nodes[r].next) {
        OnlineRoomSummary *s = &c->state.rooms[c->state.room_count++];
        memset(s, 0, sizeof *s);
        snprintf(s->id, sizeof s->id, "%s", json_str(d, r, "id"));
        copy_upper(s->name, sizeof s->name, json_str(d, r, "name"));
        copy_upper(s->host_name, sizeof s->host_name, json_str(d, r, "hostName"));
        s->mode = mode_of(json_str(d, r, "mode"));
        s->track = (int)json_num(d, r, "track", 0);
        s->laps = (int)json_num(d, r, "laps", 3);
        s->ai_fill = json_bool(d, r, "aiFill");
        s->region = region_of(json_str(d, r, "region"));
        s->players = (int)json_num(d, r, "players", 0);
        s->max_seats = (int)json_num(d, r, "maxSeats", 16);
        s->phase = !strcmp(json_str(d, r, "phase"), "racing") ? ONLINE_PHASE_RACING : ONLINE_PHASE_LOBBY;
        s->ping_ms = -1;                              /* the lobby does not measure it; WebRTC will */
    }
}
/* a call whose reply is {room}: the room is read into the state */
static int room_call(OnlineLobbyClient *c, const char *method, const char *path, const char *body)
{
    JsonDoc doc;
    HttpReply r;
    int root = lobby_call(c, method, path, body, &doc, &r);
    if (root >= 0) read_room(c, &doc, json_get(&doc, root, "room"));
    lobby_done(&doc, &r);
    return root >= 0 ? 0 : -1;
}

/* ---- the client ------------------------------------------------------------------------------------------------- */
int lobby_client_init(OnlineLobbyClient *c, const char *base_url, const char *player_name)
{
    memset(c, 0, sizeof *c);
    const char *p = base_url && !strncmp(base_url, "http://", 7) ? base_url + 7 : NULL;
    if (!p) return -1;
    size_t n = strcspn(p, ":/");
    if (n == 0 || n >= sizeof c->host) return -1;
    memcpy(c->host, p, n);
    c->port = p[n] == ':' ? atoi(p + n + 1) : 80;
    if (c->port <= 0 || c->port > 65535) return -1;
    c->timeout_ms = 1500;
    copy_upper(c->name, sizeof c->name, player_name && player_name[0] ? player_name : "RACER");
    c->browse_mode = c->browse_region = -1;
    c->rematch_voted_race = -1;
    c->state.connection = ONLINE_LINK_CONNECTING;
    snprintf(c->state.player_name, sizeof c->state.player_name, "%s", c->name);
    snprintf(c->state.region_name, sizeof c->state.region_name, "%s", online_region_name(ONLINE_REGION_US_EAST));
    c->state.room.your_seat = -1;
    return 0;
}

int lobby_client_connect(OnlineLobbyClient *c)
{
    if (c->token[0]) return 0;
    JsonDoc doc;
    HttpReply r;
    double t0 = lobby_client_now_ms();
    int root = lobby_call(c, "GET", "/api/health", NULL, &doc, &r);
    if (root >= 0) c->server_offset_ms = json_num(&doc, root, "time", t0) - (t0 + lobby_client_now_ms()) / 2.0;
    lobby_done(&doc, &r);
    if (root < 0) return -1;
    JsonOut body;
    out_open(&body);
    out_str(&body, "name", c->name);
    out_str(&body, "buildHash", LOBBY_BUILD_HASH);
    out_close(&body);
    root = lobby_call(c, "POST", "/api/session", body.buf, &doc, &r);
    if (root >= 0) {
        snprintf(c->token, sizeof c->token, "%s", json_str(&doc, root, "token"));
        snprintf(c->player_id, sizeof c->player_id, "%s", json_str(&doc, root, "playerId"));
        copy_upper(c->name, sizeof c->name, json_str(&doc, root, "name"));
        snprintf(c->state.player_name, sizeof c->state.player_name, "%s", c->name);
        c->state.connection = ONLINE_LINK_CONNECTED;
        c->state.status[0] = 0;
    }
    lobby_done(&doc, &r);
    return root >= 0 ? 0 : -1;
}

static void list_rooms(OnlineLobbyClient *c)
{
    char path[160];
    int n = snprintf(path, sizeof path, "/api/rooms?limit=%d", ONLINE_MAX_ROOMS);
    if (c->browse_mode >= 0) n += snprintf(path + n, sizeof path - (size_t)n, "&mode=%s", online_mode_id(c->browse_mode));
    if (c->browse_region >= 0) snprintf(path + n, sizeof path - (size_t)n, "&region=%s", online_region_id(c->browse_region));
    JsonDoc doc;
    HttpReply r;
    int root = lobby_call(c, "GET", path, NULL, &doc, &r);
    if (root >= 0) read_room_list(c, &doc, root);
    lobby_done(&doc, &r);
}

static void settings_body(JsonOut *o, const OnlineSettings *s)
{
    out_str(o, "mode", online_mode_id(s->mode));
    out_int(o, "track", s->track);
    out_int(o, "laps", s->laps);
    out_int(o, "maxSeats", s->max_seats);
    out_bool(o, "aiFill", s->ai_fill);
    out_int(o, "aiLevel", s->ai_level);
    out_bool(o, "catchUp", s->catch_up);
    out_bool(o, "teams", s->teams);
    out_int(o, "points", s->points);
    out_int(o, "minutes", s->minutes);
}

static const char *seat_player(const OnlineLobbyClient *c, int seat)
{
    if (seat < 0 || seat >= ONLINE_MAX_SEATS || c->state.room.seats[seat].kind != ONLINE_SEAT_HUMAN) return NULL;
    return c->state.room.seats[seat].player_id;
}

/* the finish report: "results": { raceNo, circuitRaces, places: [ { seat, timeMs, score } ] } (the finishing order) */
static void results_body(JsonOut *o, const OnlineResults *r)
{
    out_key(o, "results");
    JsonOut inner;
    out_open(&inner);
    out_int(&inner, "raceNo", r->race_no);
    out_int(&inner, "circuitRaces", r->circuit_races);
    out_key(&inner, "places");
    out_raw(&inner, "[");
    for (int k = 0; k < r->count && k < ONLINE_MAX_SEATS; k++) {
        JsonOut place;
        out_open(&place);
        out_int(&place, "seat", r->places[k].seat);
        out_int(&place, "timeMs", r->places[k].time_ms);
        out_int(&place, "score", r->places[k].score);
        out_close(&place);
        if (k) out_raw(&inner, ",");
        out_raw(&inner, place.buf);
    }
    out_raw(&inner, "]");
    out_close(&inner);
    out_raw(o, inner.buf);
}

void lobby_client_handle(OnlineLobbyClient *c, const OnlineAction *a)
{
    char path[160];
    JsonOut body;
    const char *room = c->state.room.id;
    c->state.status[0] = 0;
    if (lobby_client_connect(c) != 0) return;
    out_open(&body);
    switch (a->kind) {
    case ONLINE_ACT_SET_NAME: {
        JsonDoc doc;
        HttpReply r;
        out_str(&body, "name", a->text);
        out_close(&body);
        int root = lobby_call(c, "PUT", "/api/session", body.buf, &doc, &r);
        if (root >= 0) {
            copy_upper(c->name, sizeof c->name, json_str(&doc, root, "name"));
            snprintf(c->state.player_name, sizeof c->state.player_name, "%s", c->name);
        }
        lobby_done(&doc, &r);
        break; }
    case ONLINE_ACT_BROWSE:
        c->browse_mode = a->filter_mode;
        c->browse_region = a->filter_region;
        list_rooms(c);
        return;
    case ONLINE_ACT_CREATE:
        if (a->text[0]) out_str(&body, "name", a->text);
        out_str(&body, "visibility", a->is_private ? "private" : "public");
        out_str(&body, "region", online_region_id(a->region));
        out_key(&body, "settings");
        out_raw(&body, "{");
        { JsonOut inner; out_open(&inner); settings_body(&inner, &a->settings); out_close(&inner); out_raw(&body, inner.buf + 1); }
        out_close(&body);
        room_call(c, "POST", "/api/rooms", body.buf);
        break;
    case ONLINE_ACT_JOIN:
        out_close(&body);
        snprintf(path, sizeof path, "/api/rooms/%s/join", a->room_id);
        room_call(c, "POST", path, body.buf);
        break;
    case ONLINE_ACT_JOIN_CODE:
        out_str(&body, "code", a->text);
        out_close(&body);
        room_call(c, "POST", "/api/rooms/join", body.buf);
        break;
    case ONLINE_ACT_QUICK:
        if (a->filter_mode >= 0) out_str(&body, "mode", online_mode_id(a->filter_mode));
        if (a->filter_region >= 0) out_str(&body, "region", online_region_id(a->filter_region));
        out_close(&body);
        room_call(c, "POST", "/api/rooms/quick", body.buf);
        break;
    case ONLINE_ACT_READY:
        out_bool(&body, "ready", a->value);
        out_close(&body);
        snprintf(path, sizeof path, "/api/rooms/%s/ready", room);
        room_call(c, "POST", path, body.buf);
        break;
    case ONLINE_ACT_CHANGE_CAR: {
        /* the ready endpoint takes the car; its ready flag defaults to true, so the current one goes with it */
        int s = c->state.room.your_seat;
        out_bool(&body, "ready", s >= 0 && s < ONLINE_MAX_SEATS && c->state.room.seats[s].ready);
        out_int(&body, "car", a->value);
        out_int(&body, "colour", a->value2 < 0 ? 0 : a->value2 > 15 ? 15 : a->value2);
        out_close(&body);
        snprintf(path, sizeof path, "/api/rooms/%s/ready", room);
        room_call(c, "POST", path, body.buf);
        break; }
    case ONLINE_ACT_LEAVE: {
        JsonDoc doc;
        HttpReply r;
        out_close(&body);
        snprintf(path, sizeof path, "/api/rooms/%s/leave", room);
        lobby_call(c, "POST", path, body.buf, &doc, &r);
        lobby_done(&doc, &r);
        read_room(c, NULL, -1);
        break; }
    case ONLINE_ACT_KICK:
    case ONLINE_ACT_HAND_HOST: {
        const char *player = seat_player(c, a->value);
        if (!player) return;
        out_str(&body, "playerId", player);
        out_close(&body);
        snprintf(path, sizeof path, "/api/rooms/%s/%s", room, a->kind == ONLINE_ACT_KICK ? "kick" : "host");
        room_call(c, "POST", path, body.buf);
        break; }
    case ONLINE_ACT_SETTINGS:
        if (a->text[0]) out_str(&body, "name", a->text);
        out_str(&body, "visibility", a->is_private ? "private" : "public");
        settings_body(&body, &a->settings);
        out_close(&body);
        snprintf(path, sizeof path, "/api/rooms/%s/settings", room);
        room_call(c, "POST", path, body.buf);
        break;
    case ONLINE_ACT_START:
        out_close(&body);
        snprintf(path, sizeof path, "/api/rooms/%s/start", room);
        room_call(c, "POST", path, body.buf);
        break;
    case ONLINE_ACT_REMATCH:
        out_close(&body);
        snprintf(path, sizeof path, "/api/rooms/%s/rematch", room);
        room_call(c, "POST", path, body.buf);
        break;
    case ONLINE_ACT_MATCH_DONE:
        if (c->state.results.valid) results_body(&body, &c->state.results);   /* the lobby keeps a circuit series' standings */
        out_close(&body);
        if (c->state.room.you_are_host) {
            snprintf(path, sizeof path, "/api/rooms/%s/finish", room);
            room_call(c, "POST", path, body.buf);
        }
        break;
    case ONLINE_ACT_WATCH:   /* watching a race runs in the web game's online page (web/online spectator), not in this app */
        snprintf(c->state.status, sizeof c->state.status, "WATCH RACE IS IN THE WEB GAME");
        break;
    default:
        break;
    }
}

void lobby_client_refresh(OnlineLobbyClient *c)
{
    if (lobby_client_connect(c) != 0) return;
    if (c->state.room.in_room) {
        char path[96];
        char keep[ONLINE_STATUS_LEN];
        snprintf(keep, sizeof keep, "%s", c->state.status);
        snprintf(path, sizeof path, "/api/rooms/%s", c->state.room.id);
        if (room_call(c, "GET", path, NULL) != 0) {
            if (!strcmp(c->last_error, "room_not_found") || !strcmp(c->last_error, "not_member") || !strcmp(c->last_error, "kicked"))
                read_room(c, NULL, -1);                       /* the room is gone, or the player is no longer in it */
        } else snprintf(c->state.status, sizeof c->state.status, "%s", keep);
    } else list_rooms(c);
}

int lobby_client_match_json(OnlineLobbyClient *c, char *out, int cap)
{
    char path[96];
    snprintf(path, sizeof path, "/api/rooms/%s/match", c->state.room.id);
    HttpReply r = http_call(c, "GET", path, NULL);
    int n = -1;
    if (r.status == 200 && r.body) { n = snprintf(out, (size_t)cap, "%s", r.body); }
    free(r.body);
    return n;
}
