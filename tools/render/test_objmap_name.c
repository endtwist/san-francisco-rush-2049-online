/* tools/render/test_objmap_name.c — object names from the draw-driver map (game/render rdl_obj.c).
 *
 * The app's live object map (rdl_live_track_objmap) names each record itself, because the frame's recorded pages need not hold the
 * record: the car model records are such a case, and without the name their calls never matched models/<OBJ>_LOD<n>.glb.
 *
 *   test_objmap_name        exit 0 = all checks pass
 *
 * A two-command frame (G_DL into a one-command stream, G_ENDDL) is interpreted three times:
 *   1. the map entry carries "CAR3FRAME1" and the record's memory is zero -> the object and its call are named CAR3FRAME1, LOD 1;
 *   2. the entry's name is empty and the record's memory holds "CAR4HOOD" -> the name is read at the record (the tools' image map);
 *   3. no map -> the call is not attributed to any object. */
#include "rdl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE (1u << 20)
#define FRAME_DL 0x1000u
#define STREAM   0x2000u
#define RECORD   0x3000u

static int fails;
#define CHECK(c, ...) do { if (c) { printf("PASS "); } else { printf("FAIL "); fails++; } printf(__VA_ARGS__); printf("\n"); } while (0)

static void put32(uint8_t *image, uint32_t addr, uint32_t value)
{
    image[addr] = (uint8_t)(value >> 24); image[addr + 1] = (uint8_t)(value >> 16);
    image[addr + 2] = (uint8_t)(value >> 8); image[addr + 3] = (uint8_t)value;
}

/* interpret the frame with `map` (NULL: none); returns the name of the object of call 0, or "" */
static void run(const uint8_t *image, const RdlObjMapEntry *map, uint32_t nmap, char name[16], uint32_t *calls, int32_t *lod)
{
    RdlMemory *mem = rdl_mem_from_image(image, IMAGE);
    RdlParams p;
    RdlFrame frame;

    memset(&p, 0, sizeof p);
    memset(&frame, 0, sizeof frame);
    p.mem = mem; p.dl_start = 0x80000000u | FRAME_DL; p.build_objects = 1;
    p.objmap = map; p.nobjmap = nmap; p.no_scan = 1;
    name[0] = 0; *calls = 0; *lod = -1;
    if (rdl_run_frame(&p, &frame) >= 0) {
        *calls = frame.ncalls;
        if (frame.ncalls && frame.calls[0].object_idx >= 0) {
            memcpy(name, frame.objects[frame.calls[0].object_idx].name, 16);
            *lod = frame.calls[0].lod;
        }
    }
    rdl_frame_free(&frame);
    rdl_mem_free(mem);
}

int main(void)
{
    uint8_t *image = calloc(1, IMAGE);
    RdlObjMapEntry entry;
    char name[16];
    uint32_t calls;
    int32_t lod;

    if (!image) return 2;
    put32(image, FRAME_DL, 0xDE000000u); put32(image, FRAME_DL + 4, 0x80000000u | STREAM);   /* G_DL (push) */
    put32(image, FRAME_DL + 8, 0xDF000000u); put32(image, FRAME_DL + 12, 0);                  /* G_ENDDL */
    put32(image, STREAM, 0xDF000000u); put32(image, STREAM + 4, 0);

    memset(&entry, 0, sizeof entry);
    entry.stream = 0x80000000u | STREAM; entry.record = 0x80000000u | RECORD; entry.lod = 1; entry.source = RDL_OBJSRC_DRIVER;
    strcpy(entry.name, "CAR3FRAME1");
    run(image, &entry, 1, name, &calls, &lod);
    CHECK(calls == 1 && !strcmp(name, "CAR3FRAME1") && lod == 1, "named map entry, record not in memory: call 0 is '%s' LOD %d (%u calls)", name, lod, calls);

    entry.name[0] = 0;
    memcpy(image + RECORD, "CAR4HOOD", 9);
    run(image, &entry, 1, name, &calls, &lod);
    CHECK(calls == 1 && !strcmp(name, "CAR4HOOD"), "unnamed map entry: the name read at the record is '%s'", name);

    run(image, NULL, 0, name, &calls, &lod);
    CHECK(calls == 0, "no map: %u object calls", calls);

    free(image);
    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
