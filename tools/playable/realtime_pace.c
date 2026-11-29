/* tools/playable/realtime_pace.c -- the runner's --realtime-from: from field `from` on, each VI field waits until its
 * time on the wall clock (60 fields a second), so a run can meet things that happen in real time (a live lobby's
 * bots, the lobby's timers). Its own unit: the game's headers name a global `clock`, which <time.h> declares too. */
#include <time.h>

void realtime_pace(unsigned field, unsigned from)
{
    static struct timespec start;
    static int started;
    struct timespec now;
    if (field < from) return;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!started) { start = now; started = 1; return; }
    double due = (double)(field - from) / 60.0;
    double at = (double)(now.tv_sec - start.tv_sec) + (double)(now.tv_nsec - start.tv_nsec) / 1e9;
    if (due > at) {
        double wait = due - at;
        struct timespec ts = { (time_t)wait, (long)((wait - (double)(time_t)wait) * 1e9) };
        nanosleep(&ts, NULL);
    }
}
