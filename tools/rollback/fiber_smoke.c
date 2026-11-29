/* tools/rollback/fiber_smoke.c — the bridge's fiber mode end to end: boots the game through gcb_boot_start with the race quick start
 * (TRACK 1, car 2), grants fields one at a time with gcb_boot_tick and checks that the machine stopped at exactly every granted field.
 *   fiber_smoke RESOURCES [FIELDS]   prints "FIBER-SMOKE fields=.. state=.. frames=.. gfx=.. ok|FAIL" */
#include "gcb.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: fiber_smoke RESOURCES [FIELDS]\n"); return 2; }
    long fields = argc > 2 ? atol(argv[2]) : 1200;
    setenv("RUSH_PAK", "none", 1);
    if (gcb_resources_init(argv[1]) < 0) { fprintf(stderr, "fiber_smoke: no resources in %s\n", argv[1]); return 2; }
    gcb_pak_setup(NULL);
    gcb_boot_quickstart(0, 2);
    if (gcb_boot_start(argv[1]) != 0) { fprintf(stderr, "fiber_smoke: boot failed\n"); return 1; }
    int ok = 1;
    for (long f = 1; f <= fields; f++) {
        gcb_boot_tick();
        GcbBootInfo info;
        gcb_boot_info(&info);
        if (!info.running || info.field != (unsigned)f) {
            fprintf(stderr, "fiber_smoke: after grant %ld the machine is at field %u (running %d)\n", f, info.field, info.running);
            ok = 0;
            break;
        }
    }
    GcbBootInfo info;
    gcb_boot_info(&info);
    printf("FIBER-SMOKE fields=%u state=%08x frames=%ld gfx=%ld %s\n", info.field, info.state, (long)info.frames, (long)info.gfx_tasks, ok ? "ok" : "FAIL");
    return ok ? 0 : 1;
}
