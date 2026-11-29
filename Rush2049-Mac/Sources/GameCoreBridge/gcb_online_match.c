/* GameCoreBridge/gcb_online_match.c -- HOST: the online match between the ONLINE screens and the race (gcb_online.h "the match").
 * The match request becomes the match start (gcb_match_config_from_online, then gcb_match_begin) and the finished race its results
 * (gcb_match_results); the hand-over between the screens and the host is gcb_online_handoff.c. */
#include "gcb.h"
#include "gcb_online.h"

#include <string.h>

int gcb_match_config_from_online(const OnlineMatch *m, GcbMatchConfig *out)
{
    memset(out, 0, sizeof *out);
    if (!m || !m->valid) return -1;
    int humans = 0, first_car = -1;
    for (int s = 0; s < ONLINE_MAX_SEATS && s < m->seat_count; s++) {
        out->seat_port[s] = 0;
        if (m->seats[s].kind != ONLINE_SEAT_HUMAN) continue;
        if (first_car < 0) first_car = m->seats[s].car;
        out->seat_port[s] = 1 + humans;   /* the human seats take the controller ports in seat order */
        humans++;
    }
    if (humans < 1) return -1;
    out->car = first_car;
    out->seed = m->seed;
    out->laps = m->laps;
    out->start_after = 60;
    out->hash_interval = 30;
    switch (m->mode) {
    case ONLINE_MODE_RACE:
        if (m->track < 0 || m->track > 5 || humans > 2) return -1;   /* more than two humans: the 16-seat match start (lane seats16) */
        out->mode = GCB_MODE_RACE;
        out->venue = m->track;
        out->players = humans;
        break;
    case ONLINE_MODE_BATTLE:
        if (m->track < 0 || m->track > 7 || humans != 2) return -1;
        out->mode = GCB_MODE_BATTLE;
        out->venue = 6 + m->track;
        out->players = 2;
        out->laps = 0;
        break;
    case ONLINE_MODE_STUNT:
        if (m->track < 0 || m->track > 3 || humans != 1) return -1;
        out->mode = GCB_MODE_STUNT;
        out->venue = 14 + m->track;
        out->players = 1;
        out->laps = 0;
        break;
    default:
        return -1;   /* CIRCUIT: the quick start has no circuit path */
    }
    return 0;
}

int gcb_match_results(const OnlineMatch *m, OnlineResults *out)
{
    memset(out, 0, sizeof *out);
    int cars = gcb_num_cars(), n = 0;
    GcbCar car[ONLINE_MAX_SEATS];
    int seat_of_car[ONLINE_MAX_SEATS];
    for (int i = 0; i < cars && i < ONLINE_MAX_SEATS; i++) { gcb_car(i, &car[i]); seat_of_car[i] = -1; }
    /* the human seats drive the cars of the local players in port order */
    for (int s = 0, port = 0; m && s < m->seat_count && s < ONLINE_MAX_SEATS; s++) {
        if (m->seats[s].kind != ONLINE_SEAT_HUMAN) continue;
        int c = gcb_player_car_of(port++);
        if (c >= 0 && c < cars) seat_of_car[c] = s;
    }
    for (int place = 0; place < cars && n < ONLINE_MAX_SEATS; place++)
        for (int i = 0; i < cars && i < ONLINE_MAX_SEATS; i++) {
            if (car[i].place != place) continue;
            int s = seat_of_car[i];
            out->places[n].seat = s;
            out->places[n].kind = s >= 0 ? ONLINE_SEAT_HUMAN : ONLINE_SEAT_AI;
            if (s >= 0) memcpy(out->places[n].name, m->seats[s].name, sizeof out->places[n].name);
            else memcpy(out->places[n].name, "DRONE", 6);
            out->places[n].time_ms = car[i].finished ? (int32_t)(car[i].finishTime * 1000.0f + 0.5f) : -1;
            out->places[n].score = 0;
            n++;
        }
    out->count = n;
    out->race_no = m ? m->race_no : 0;
    out->valid = 1;
    return n;
}

