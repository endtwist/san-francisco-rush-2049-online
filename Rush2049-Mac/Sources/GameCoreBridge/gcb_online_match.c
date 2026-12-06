/* GameCoreBridge/gcb_online_match.c -- HOST: the online match between the ONLINE screens and the race (gcb_online.h "the match").
 * The match request becomes the match start (gcb_match_config_from_online, then gcb_match_begin) and the finished race its results
 * (gcb_match_results); the hand-over between the screens and the host is gcb_online_handoff.c. */
#include "gcb.h"
#include "gcb_online.h"
#include "native/view_pass.h"   /* host queries read as a view pass does */

#include <string.h>

/* The online match's start is the direct start (gcb.h GcbMatchConfig.direct, game/race/match_start.h) for every mode:
 *   the human seats in seat order are the players 0, 1, ...: player h plays on port h (0..3 the controllers, 4..15 the seat pads) with the
 *   seat's car and colour (OnlineSeat.colour: the paint of the car's three paint slots; -1 the car's own);
 *   race and circuit: the AI seats are the drones (cars = humans + AI seats, at most 16); battle and stunt have no drones (up to 16
 *   humans: lane seats16's tables);
 *   battle: each player's team is online_battle_team's (online_link.h: TEAMS on, the player's TEAM pick; off, a team of his own); the win rule
 *   is points when points is set, else minutes;
 *   circuit: OnlineMatch.track is the circuit (0-3); a series is one match per race: OnlineMatch.circuit_race is the race, standings each
 *   seat's points so far (the car of a seat: the humans in seat order, then the AI seats in seat order: the drones);
 *   every peer has one view (local_views 1), on its own seat: OnlineMatch.your_seat becomes this machine's view seat (gcb_set_view_seat), which
 *   the simulation never reads (game/race/view_state.h).
 * The room's settings offer no mirror or backward track, so those stay off. */
int gcb_match_config_from_online(const OnlineMatch *m, GcbMatchConfig *out)
{
    memset(out, 0, sizeof *out);
    if (!m || !m->valid) return -1;
    int humans = 0, ai = 0;
    for (int s = 0; s < ONLINE_MAX_SEATS && s < m->seat_count; s++)
        if (m->seats[s].kind == ONLINE_SEAT_HUMAN) humans++;
    for (int s = 0, h = 0; s < ONLINE_MAX_SEATS && s < m->seat_count; s++) {   /* the series' points of each seat's car */
        int row = m->seats[s].kind == ONLINE_SEAT_HUMAN ? h++ : m->seats[s].kind == ONLINE_SEAT_AI ? humans + ai++ : -1;
        if (row >= 0 && row < GCB_MATCH_SEATS) out->circuit_points[row] = m->standings[s];
    }
    humans = 0;
    ai = 0;
    for (int s = 0; s < ONLINE_MAX_SEATS && s < m->seat_count; s++) {
        const OnlineSeat *seat = &m->seats[s];
        if (seat->kind == ONLINE_SEAT_AI) { ai++; continue; }
        if (seat->kind != ONLINE_SEAT_HUMAN) continue;
        out->seat_port[s] = 1 + humans;
        out->seat_car[humans].car = seat->car >= 0 && seat->car <= 12 ? seat->car : 2;
        out->seat_car[humans].paint = seat->colour >= 0 ? seat->colour : -1;
        out->seat_car[humans].team = online_battle_team(m->seats, m->seat_count, m->teams, s);
        memcpy(out->seat_car[humans].name, seat->name, sizeof out->seat_car[humans].name - 1);
        humans++;
    }
    if (humans < 1) return -1;
    gcb_set_view_seat(m->your_seat);   /* this machine watches its own seat (-1: not seated, the game's own view) */
    out->direct = 1;
    out->online = 1;
    out->car = out->seat_car[0].car;
    out->humans = humans;
    out->players = humans;
    out->local_views = 1;
    out->seed = m->seed;
    out->laps = m->laps;
    out->ai_level = m->ai_level;
    out->catch_up = m->catch_up;
    /* tick 0 is ten fields (1/6 s) after the race's first frame: the game's countdown (3.5 s from the race's first frame, race_state.c pre_go:
     * the intro camera, "3", "2", "1" with their calls, then GO) runs in the ticks every peer draws and mixes, "3" from the first frame and
     * its call at tick 20. At 60 (one second in) the start state held its first second: the "3" and its call never played and the "3"
     * showed half a second. Ten, not 1: the race clock (-3.5 s at the race's first frame) then stands where it stood on every tick at 60,
     * modulo the 10 fields in which the frames drawn every other field and the blink's 24 steps a second (render/ghost_car.h GHOSTING_BLINK)
     * repeat; at 1 or 2 a grace period's blink put a body on screen for a single field (online_e2e's short runs, 4 of 5 races) */
    out->start_after = 10;
    out->hash_interval = 30;
    switch (m->mode) {
    case ONLINE_MODE_RACE:
        if (m->track < 0 || m->track > 5) return -1;
        out->mode = GCB_MODE_RACE;
        out->venue = m->track;
        out->cars = humans + ai > GCB_MATCH_SEATS ? GCB_MATCH_SEATS : humans + ai;
        break;
    case ONLINE_MODE_CIRCUIT:
        if (m->track < 0 || m->track > 3) return -1;
        out->mode = GCB_MODE_CIRCUIT;
        out->circuit = m->track;
        out->circuit_race = m->circuit_race;
        out->cars = humans + ai > GCB_MATCH_SEATS ? GCB_MATCH_SEATS : humans + ai;
        break;
    case ONLINE_MODE_BATTLE:
        if (m->track < 0 || m->track > 7 || humans < 2) return -1;
        out->mode = GCB_MODE_BATTLE;
        out->venue = 6 + m->track;
        out->cars = humans;
        out->laps = 0;
        out->battle_win = m->points > 0 ? 0 : 1;
        out->points = m->points;
        out->minutes = m->minutes;
        break;
    case ONLINE_MODE_STUNT:
        if (m->track < 0 || m->track > 3) return -1;
        out->mode = GCB_MODE_STUNT;
        out->venue = 14 + m->track;
        out->cars = humans;
        out->laps = 0;
        out->minutes = m->minutes;
        break;
    default:
        return -1;
    }
    return 0;
}

/* one result row per car in the order of the mode's results screen (game/frontend/results_sort.c): a race or circuit by race place (times in
 * ms, -1: a human's seat that did not finish, its player gone; a drone's row has its AI seat, and a time though it may still be racing:
 * projected_time_ms); battle by kills, then the team's kills (score: the kills); stunt by stunt score (score:
 * the points). A circuit race's score is the series points of its place (gcb_circuit_points). In battle and stunt every car is a human's. */
typedef struct { int car, seat, key, key2; } ResultRow;

static int row_before(const ResultRow *a, const ResultRow *b, int by_place)
{
    if (by_place) return a->key < b->key;
    if (a->key != b->key) return a->key > b->key;
    return a->key2 > b->key2;
}

/* NEW (online only): the time a car still racing when the race ends (its last human finished) is given, projected from its own pace. The
 * original never times such a car: its race results table lists the human players only (game/frontend/fe10_ptres.c: num_humans rows,
 * "DNF" for one short of the laps), and the race ends once every human has finished and slowed (race_all_finished_check), the drones
 * still on the road. Online the results list every car, so each drone still racing finishes at the race time now (T, race_clock: 0 at GO,
 * the clock the finish times are on) times the race's length over the distance it has covered (D / d: its average speed so far, kept to the
 * line). Read at the race's end tick, which is canonical (online-match-run.ts: the results are taken from that tick's state), so every peer
 * projects the same times. All the cars still racing share T, so the times fall in the order of their distances (the order of their
 * places), and each is later than T, so later than every real finish; a car that has covered no distance has no time (-1). */
static int32_t projected_time_ms(const GcbCar *car)
{
    float t = gcb_race_time(), length = gcb_race_length(), d = car->raceDist;
    if (!(t > 0.0f) || !(length > 0.0f) || !(d > 0.0f)) return -1;
    float at = d < length ? t * (length / d) : t;
    return (int32_t)(at * 1000.0f + 0.5f);
}

static int match_results(const OnlineMatch *m, OnlineResults *out);
/* a host query: read as a view pass reads (gcb_autopilot_stick_car), so asking for the results never changes the simulation */
int gcb_match_results(const OnlineMatch *m, OnlineResults *out)
{
    view_pass_enter();
    int n = match_results(m, out);
    view_pass_leave();
    return n;
}

static int match_results(const OnlineMatch *m, OnlineResults *out)
{
    memset(out, 0, sizeof *out);
    int cars = gcb_num_cars(), n = 0;
    int mode = m ? m->mode : ONLINE_MODE_RACE;
    int by_place = mode == ONLINE_MODE_RACE || mode == ONLINE_MODE_CIRCUIT;
    int seat_of_car[ONLINE_MAX_SEATS], human[ONLINE_MAX_SEATS] = { 0 };
    ResultRow row[ONLINE_MAX_SEATS];
    for (int i = 0; i < ONLINE_MAX_SEATS; i++) seat_of_car[i] = -1;
    /* the human seats in seat order are the players 0, 1, ... (gcb_match_config_from_online) */
    for (int s = 0, player = 0; m && s < m->seat_count && s < ONLINE_MAX_SEATS; s++) {
        if (m->seats[s].kind != ONLINE_SEAT_HUMAN) continue;
        int c = gcb_player_car_of(player++);
        if (c >= 0 && c < cars && c < ONLINE_MAX_SEATS) seat_of_car[c] = s;
    }
    if (by_place)   /* the drones: the other cars in order are the AI seats in seat order */
        for (int s = 0, c = 0; m && s < m->seat_count && s < ONLINE_MAX_SEATS; s++) {
            if (m->seats[s].kind != ONLINE_SEAT_AI) continue;
            while (c < cars && c < ONLINE_MAX_SEATS && seat_of_car[c] >= 0) c++;
            if (c < cars && c < ONLINE_MAX_SEATS) seat_of_car[c++] = s;
        }
    for (int i = 0; i < cars && i < ONLINE_MAX_SEATS; i++) {
        GcbCar car;
        GcbCarScores sc;
        gcb_car(i, &car);
        gcb_car_scores(i, &sc);
        if (!by_place && seat_of_car[i] < 0) continue;   /* battle and stunt: the humans' cars */
        human[i] = seat_of_car[i] >= 0 && m->seats[seat_of_car[i]].kind == ONLINE_SEAT_HUMAN;
        ResultRow r = { i, seat_of_car[i], by_place ? car.place : mode == ONLINE_MODE_BATTLE ? sc.battle_kills : sc.stunt_score,
                        mode == ONLINE_MODE_BATTLE ? sc.team_kills : 0 };
        int k = n++;
        while (k > 0 && row_before(&r, &row[k - 1], by_place)) { row[k] = row[k - 1]; k--; }   /* stable: the earlier car first on a tie */
        row[k] = r;
    }
    for (int k = 0; k < n; k++) {
        GcbCar car;
        gcb_car(row[k].car, &car);
        int s = row[k].seat;
        out->places[k].seat = s;
        out->places[k].kind = human[row[k].car] ? ONLINE_SEAT_HUMAN : ONLINE_SEAT_AI;
        if (human[row[k].car]) memcpy(out->places[k].name, m->seats[s].name, sizeof out->places[k].name);
        else memcpy(out->places[k].name, "DRONE", 6);
        out->places[k].time_ms = !by_place ? -1 : car.finished ? (int32_t)(car.finishTime * 1000.0f + 0.5f) :
                                 human[row[k].car] ? -1 : projected_time_ms(&car);
        /* a projection never goes before the row above it (two cars still racing whose places and distances are a tick apart) */
        if (by_place && !car.finished && out->places[k].time_ms >= 0 && k > 0 && out->places[k].time_ms <= out->places[k - 1].time_ms)
            out->places[k].time_ms = out->places[k - 1].time_ms + 1;
        out->places[k].score = mode == ONLINE_MODE_CIRCUIT ? gcb_circuit_points(row[k].car) : by_place ? 0 : row[k].key;
    }
    out->count = n;
    out->circuit_races = mode == ONLINE_MODE_CIRCUIT ? gcb_circuit_races() : 0;
    out->race_no = m ? m->race_no : 0;
    out->valid = 1;
    return n;
}
