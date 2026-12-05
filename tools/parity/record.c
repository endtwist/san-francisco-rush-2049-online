/* tools/parity/record.c — the parity judge's drive (tools/parity/run.sh part B): TRACK 4 started by the game's own quick start (the
 * headless bridge, tools/gate/gcb_drive.h: the same presses as the web build's RUSH_VENUE start), then a human-style keyboard drive of
 * three laps: digital steering (stick 0 / +-40 / +-80, the steering held at least a few fields, as keys are), full throttle, the road
 * followed by the game's own road-graph pilot (gcb_autopilot_stick) with, each lap, weaving, a run off the line to each wall, a wall
 * hit, braking and reversing and one drive straight into the scenery at speed (a crash; a respawn when the game makes one). AI on: the
 * start's pack gives close cars. Not game code.
 *
 * Writes, for each field of the race from the first race frame:
 *   OUT.script   the pad as a pad script (tools/playable/scripts format: FIELD BUTTONS_HEX X Y HOLD; one line per change, HOLD = its
 *                length), boot fields as the web build's RUSH_BOOT_SCRIPT_LINES counts them (gcb_boot_info granted): a replay
 *   OUT.json     the trace: per field the pad, the player's car (position, rotation, speed, lap, wreck / respawn state), the game
 *                camera's eye (views[0]) and every 6th field every car's position
 *   OUT.wheels.tsv  with RECORD_WHEELS=1 (tools/contact/gap.py): per field, each car in the race (kind 1, 2) and wheel, the physics'
 *                tyre contact point (Car TIRERWR, world feet), its suspension compression (suscomp: negative off the ground) and its road
 *                codes (roadcode, sviscode: 8 airborne) and its tyre radius (tire*_tradius); read only, the drive is the same
 *   record OUT_PREFIX [max_seconds]
 */
#include "gcb_drive.h"
#include "native/types.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define A_GAS 0x8000
#define B_BRAKE 0x4000

typedef struct { int field; unsigned buttons; int x, y; } Seg;
static Seg segs[16384];
static int nsegs;

static int quantise(int s)
{
    int a = abs(s);
    int q = a < 18 ? 0 : a < 52 ? 40 : 80;
    return s < 0 ? -q : q;
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: record OUT_PREFIX [max_seconds]\n"); return 2; }
    const char *res = getenv("RUSH_RESOURCES");
    int maxFields = (argc > 2 ? atoi(argv[2]) : 600) * 60;
    if (gd_open(res, 3, 0) != 0) { fprintf(stderr, "start failed\n"); return 2; }
    if (gd_run_until_state(GD_STATE_RACE_FRAME, 4000) < 0) { fprintf(stderr, "no race frame\n"); return 2; }
    char path[1024];
    snprintf(path, sizeof path, "%s.json", argv[1]);
    FILE *tj = fopen(path, "w");
    fprintf(tj, "{\"venue\": \"TRACK 4\", \"fields\": [\n");
    int pc = gcb_player_car();
    FILE *wt = NULL;
    if (getenv("RECORD_WHEELS") && atoi(getenv("RECORD_WHEELS"))) {
        snprintf(path, sizeof path, "%s.wheels.tsv", argv[1]);
        wt = fopen(path, "w");
        if (wt) fprintf(wt, "field\tcar\twheel\tx\ty\tz\tsuscomp\troadcode\tsviscode\ttradius\n");
    }
    GcbBootInfo bi;
    int goField = -1, held = 0, cur = 0, lastLap = -1, lapStart = 0, stuck = 0, reverseUntil = -1, finished = 0, crashes = 0, respawns = 0;
    int prevRespawn = 0, prevCrash = 0;
    for (int t = 0; t < maxFields; t++) {
        gcb_boot_info(&bi);
        long f = bi.granted;
        uint32_t gs = gcb_game_state();
        GcbCar c; gcb_car(pc, &c);
        GcbWreck w; gcb_car_wreck(pc, &w);
        if (goField < 0 && gs != 0xFFFFFFFFu && (gs & GD_STATE_GO)) { goField = (int)f; lapStart = (int)f; }   /* the race's GO (not the boot's unset state) */
        unsigned buttons = 0; int sx = 0;
        if (goField >= 0) {
            if (c.lap != lastLap) { lastLap = c.lap; lapStart = (int)f; }
            double ts = (f - lapStart) / 60.0;   /* seconds into this lap */
            /* the first lap's opening: flat out on the line from the start over the stretch's end crest and its jump (~12 s), as a
             * player does; the plan below starts after it */
            if (c.lap == 0) ts -= 16.0;
            int lap = c.lap;
            int pilot = gcb_autopilot_stick(4);
            int want = quantise(pilot);
            buttons = A_GAS;
            /* the plan, per lap (each lap its own mirror image) */
            int mir = (lap % 2) ? -1 : 1;
            if (ts < 0) { /* the opening: the pilot's line only */ }
            else if (ts >= 6 && ts < 9) want = ((int)((ts - 6) * 60) / 20 % 2) ? 80 : -80;              /* weave */
            else if (ts >= 12 && ts < 14) want = quantise(pilot + 50 * mir);                         /* off the line toward a wall */
            else if (ts >= 14 && ts < 15.2) want = 80 * mir;                                          /* into it */
            else if (ts >= 22 && ts < 24) want = quantise(pilot - 50 * mir);                         /* the other side */
            else if (ts >= 24 && ts < 24.8) want = -80 * mir;
            else if (ts >= 30 && ts < 31.5) buttons = B_BRAKE;                                        /* brake */
            else if (ts >= 31.5 && ts < 32.5) { buttons = B_BRAKE; want = 80 * mir; }                 /* and reverse a little */
            else if (lap == 1 && ts >= 40 && ts < 44) want = -80 * mir;                               /* the crash: into the scenery at speed */
            else if (lap == 1 && ts >= 44 && ts < 46) { buttons = 0; want = 0; }
            /* stuck against something: reverse out as a player would */
            if (c.speed < 6 && (f - goField) > 180 && reverseUntil < f) stuck++; else stuck = 0;
            if (stuck > 90) { reverseUntil = (int)f + 70; stuck = 0; }
            if (reverseUntil >= f) { buttons = B_BRAKE; want = -quantise(pilot); }
            /* keys: a change of steering is held at least 4 fields */
            if (want != cur && held >= 4) { cur = want; held = 0; }
            held++;
            sx = cur;
            if (w.crash && !prevCrash) crashes++;
            prevCrash = w.crash != 0;
            if (w.respawn >= 0 && !prevRespawn) respawns++;
            prevRespawn = w.respawn >= 0;
            if (c.finished) finished++;
            if (finished > 240) break;   /* 4 s past the line */
        }
        if (nsegs == 0 || segs[nsegs - 1].buttons != buttons || segs[nsegs - 1].x != sx) {
            if (nsegs < 16384) { segs[nsegs].field = (int)f; segs[nsegs].buttons = buttons; segs[nsegs].x = sx; segs[nsegs].y = 0; nsegs++; }
        }
        View *v = &views[0];
        fprintf(tj, "%s{\"field\": %ld, \"state\": %u, \"pad\": [%u, %d], \"pos\": [%.3f, %.3f, %.3f], \"M\": [%.5f, %.5f, %.5f, %.5f, %.5f, %.5f, %.5f, %.5f, %.5f], "
                "\"speed\": %.2f, \"lap\": %d, \"place\": %d, \"crash\": %d, \"wreck\": %d, \"respawn\": %d, \"eye\": [%.3f, %.3f, %.3f]",
                t ? ",\n" : "", f, gs, buttons, sx, c.pos[0], c.pos[1], c.pos[2], c.M[0], c.M[1], c.M[2], c.M[3], c.M[4], c.M[5], c.M[6], c.M[7], c.M[8],
                c.speed, c.lap, c.place, w.crash, w.wreck, w.respawn, v->eye[0], v->eye[1], v->eye[2]);
        if (t % 6 == 0) {
            fprintf(tj, ", \"cars\": [");
            int k = 0;
            for (int i = 0; i < 8; i++) {
                GcbCar o; gcb_car(i, &o);
                if (o.kind != 1 && o.kind != 2) continue;
                fprintf(tj, "%s[%d, %.2f, %.2f, %.2f]", k++ ? ", " : "", i, o.pos[0], o.pos[1], o.pos[2]);
            }
            fprintf(tj, "]");
        }
        fprintf(tj, "}");
        if (wt)
            for (int i = 0; i < 8; i++) {
                GcbCar o; gcb_car(i, &o);
                if (o.kind != 1 && o.kind != 2) continue;
                const Car *m = &cars[i];
                const float *tp = &m->TIRERWR_0_x, *sc = &m->suscomp_0;
                const int32_t *rc = &m->roadcode_0;
                const float tr[4] = { m->tire0_tradius, m->tire1_tradius, m->tire2_tradius, m->tire3_tradius };
                for (int k = 0; k < 4; k++)
                    fprintf(wt, "%ld\t%d\t%d\t%.4f\t%.4f\t%.4f\t%.4f\t%d\t%d\t%.4f\n", f, i, k, tp[3 * k], tp[3 * k + 1], tp[3 * k + 2], sc[k], (int)rc[k],
                            (int)(&m->sviscode[0])[k], tr[k]);
            }
        gcb_set_pad(0, (uint16_t)buttons, (int8_t)sx, 0);
        gd_tick(1);
    }
    gcb_boot_info(&bi);
    fprintf(tj, "\n], \"go_field\": %d, \"end_field\": %ld, \"crashes\": %d, \"respawns\": %d, \"finished\": %d}\n", goField, bi.granted, crashes, respawns, finished > 0);
    fclose(tj);
    if (wt) fclose(wt);
    snprintf(path, sizeof path, "%s.script", argv[1]);
    FILE *sf = fopen(path, "w");
    fprintf(sf, "# tools/parity/record.c: TRACK 4, human-style 3-lap drive; FIELD BUTTONS X Y HOLD\n");
    for (int i = 0; i < nsegs; i++) {
        int end = i + 1 < nsegs ? segs[i + 1].field : (int)bi.granted + 600;
        fprintf(sf, "%d %x %d %d %d\n", segs[i].field, segs[i].buttons, segs[i].x, segs[i].y, end - segs[i].field);
    }
    fclose(sf);
    fprintf(stderr, "[record] go field %d, end field %ld, %d script lines, crashes %d, respawns %d, finished %d\n", goField, bi.granted, nsegs, crashes, respawns, finished > 0);
    return 0;
}
