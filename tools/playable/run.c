/* tools/playable/run.c — headless playable runner.
 *
 * Boots the decompiled game from its own spine (game/boot: power-on ->
 * boot thread -> idle / main / scheduler / loader / sim / game threads ->
 * game_loop 0x800FD464) with scripted controller input, and records every
 * stub the game reaches in reach order (field = VI retrace since power-on,
 * N64 thread, game state 0x801174B4 at the time).
 *
 * usage: run [--resources DIR] [--fields N] [--script FILE] [--name NAME]
 *            [--report FILE] [--list-ports FILE] [--trace] [--verbose] [--stop-at-stub] [--dump-on-die FILE]
 *            [--dump-first STATE_HEX FILE] [--timeout SECONDS]
 *            [--dump-at FIELD FILE] [--poke-at FIELD ADDR_HEX BYTES_HEX]...   (development: plans/online.md mockups)
 *            [--ram-hash FILE] [--ram-dump-at FIELD PREFIX]   (G-ram, : per-field RDRAM + scratch hashes)
 *            [--frame-dump-at FIELD FILE]...   (needs -DGC_NATIVE: at FIELD (written at the next gfx task), the 16 MB image the app's renderer reads, page by page as gcb.c
 *                         fill_live: the native state's page source (gfx_page_read: typed state, frame blocks and vertex buffers);
 *                         tools/render/rdl_dump reads it)
 *            [--native-image]   (G-ram adapter, needs -DGC_NATIVE: the RDRAM hash / dump of every field is taken from the image the
 *                         native serializer composes (game/native/n64_ser.c n64_compose), and the run says at the end whether
 *                         that image equalled the direct one on every field: "NATIVE-IMAGE name fields=.. mismatches=..")
 *            [--online]   the ONLINE screens (NEW, not original behaviour; references/front-end-screens.md)
 *            [--online-lobby http://HOST:PORT [--online-name NAME]]   the ONLINE screens on a local lobby (cd online && npm run dev)
 *                         through the native development bridge (gcb_online.h), instead of the demo provider
 *            [--realtime-from FIELD]   from that field on, one field per 1/60 s of wall time
 *            [--unlock-all]   "Unlock all" (NEW, not original behaviour; references/unlocks-and-cheats.md): the app option RUSH_UNLOCK_ALL,
 *                         same code (Rush2049-Mac/Sources/GameCoreBridge/gcb_unlock_all.h); at the end a line
 *                         "UNLOCKALL name applied=.. recomputes=.."
 *            [--pak P:KIND[:FILE]]... [--pak-env] [--pak-dump P FILE]...   (controller accessories, references/controller-pak-and-saves.md)
 *            [--mem MB]   (the RAM the IPL3 reports, osMemSize: 8 = with the Expansion Pak, the default; 4 = without. A script line "# mem 4" sets 4)
 * Accessories: without --pak / --pak-env every controller has none (status 0x02), as before.
 *   --pak P:KIND[:FILE]  put an accessory into controller P (1..4) at power-on: none | mem (Controller
 *                        Pak; FILE = its 32 KB image, created blank when missing; no FILE: in memory) | rumble
 *   --pak-env            the session's "#env M64COV_PADS=c:kind,..." line (the emulator's pak setup) sets them
 *   either one turns on the session command "pak P none|mem|rumble|blank" (hot-plug; P 0..3 as in the emulator
 *   sessions; "mem" puts the same pak back; "blank" an unformatted Controller Pak, every byte 0). Lines: "PAKSET field=.. port=.. kind=..", "RUMBLE field=..
 *   port=.. on=..", at the end "PAK port=.. kind=.. reads=.. writes=.."; --pak-dump writes the image.
 * script lines (later lines win from their field on; '#' comments):
 *   FIELD BUTTONS_HEX [STICK_X STICK_Y] [HOLD] [PAD]   pad PAD (0..3, default 0 = pad 1; 4..15 a seat pad, --seats) from FIELD on
 *        (HOLD = number of fields the buttons stay down, then released;
 *         default: until the next line)
 * Session scripts (batch 13): a script whose first command line starts with a word is
 * run as a tools/coverage/sessions-style session, one step per VI field from the field of the first gfx
 * task on (the emulator's first frame callback, references/input-and-controls.md), frame-exact:
 *   wait N | press P HEX [HOLD GAP] | hold P HEX (P 4..15: a seat pad, --seats) | release [P] | waitstate MASK [TIMEOUT] |
 *   waitw ADDR MASK VAL [TIMEOUT] | auto P SIGN [AHEAD] | phase NAME | quit | @include FILE
 * HEX is the mupen64plus pad word (low byte R L D U START Z B A, then C / triggers, X axis bits 16-23, Y
 * 24-31), as in the emulator sessions, so a coverage session runs unchanged; shot / dump / pak are ignored.
 * Lines: "PHASE name field=..", "WAIT name field=.. ok|TIMEOUT line=..", "SESSION name end field=..".
 * Output: one line per new stub ("STUB field=... addr=... label=..."), a
 * state line whenever 0x801174B4 changes, and a summary
 * ("frames before first stub", swaps, tasks). Exit 0 unless the machine died. */
#include "gcb_online.h"   /* the ONLINE screens' host (--online-lobby) */
#include "boot.h"
#include "native/types.h"
#include "race/race_seats.h"   /* --seats: the 16-seat check (NEW) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <signal.h>
#include <dlfcn.h>
#include <math.h>
#include "../sbs/sbs_runner.h"   /* --sbs-* side-by-side hooks; inert without the flags */
#include "../../Rush2049-Mac/Sources/GameCoreBridge/gcb_unlock_all.h"   /* --unlock-all */
#include "../refactor/gram_mask.h"   /* G-ram: $GRAM_MASK, the exclusion list of gram.py --native-head */
#include "../../game/core/test/rdram_mirror.h"   /* the memory image of the test and export tools (gc_r* / gc_w*, dumps, fixtures) */

typedef struct { u32 field; u16 buttons; s8 x, y; u32 hold; int pad; } Step;
/* the runner leaves through _exit (parked N64 threads); the recording build (game/runtime/pp_rt.h PP_TRACE) writes its table first */
#ifdef PP_TRACE
void pp_trace_dump(void);
#define RUN_EXIT(n) (pp_trace_dump(), _exit(n))
#else
#define RUN_EXIT(n) _exit(n)
#endif

static Step g_steps[4096];
static u32 g_field_now;   /* the field of the retrace hook (--overrun-log) */
static int g_nsteps;
static u32 g_fields = 600, g_first_stub_field = 0xFFFFFFFFu;
static int g_nstubs_seen, g_trace, g_stop_at_stub;
static u32 g_last_state = 0xFFFFFFFFu, g_last_prev = 0xFFFFFFFFu;
static FILE *g_rep;
static const char *g_name = "boot";
static u32 g_gfx_seen;
static u32 g_other[256]; static int g_nother;
static const char *g_dump_on_die;   /* --dump-on-die FILE: the 8 MB mirror at the fault (big-endian) */
static u32 g_first_own_field = 0xFFFFFFFFu, g_first_own_addr, g_frames_at_own;
/* G-ram: --ram-hash FILE writes one line per VI field, at the start of the
 * retrace hook: "field rdram_hash scratch_hash" (64-bit, hex) of the 8 MB mirror and the scratch region (shadow
 * stacks); --ram-dump-at FIELD PREFIX writes PREFIX.rdram and PREFIX.scratch at that same point of that field */
static FILE *g_ramhash; static const char *g_ramdump_prefix; static u32 g_ramdump_field = 0xFFFFFFFFu;
static u64 ram_hash(const u8 *p, u32 n)
{   /* four independent multiply-xor lanes over 64-bit words (n is a multiple of 32): every byte counts */
    u64 h[4] = { 0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull, 0x27D4EB2F165667C5ull };
    for (u32 i = 0; i < n; i += 32) {
        u64 w[4]; memcpy(w, p + i, 32);
        for (int k = 0; k < 4; k++) { h[k] ^= w[k]; h[k] *= 0x100000001B3ull; h[k] ^= h[k] >> 29; }
    }
    u64 r = 0;
    for (int k = 0; k < 4; k++) { r ^= h[k]; r *= 0xFF51AFD7ED558CCDull; r ^= r >> 33; }
    return r ^ n;
}
#ifdef GC_NATIVE
#include "native/layout.h"
#include "native/overrun.h"
#include "../tools/native/harness/n64_ser.h"
/* G-ram adapter: the image of a field taken from the native state. n64_compose copies the direct image, poisons every byte the
 * model maps and exports the native state over it: the result equals the direct image iff the serializer is lossless. */
static int g_native_img; static u8 *g_native_buf;
static u32 g_nat_fields, g_nat_mismatch, g_nat_first_field, g_nat_first_addr; static u64 g_nat_bytes_bad;
static u64 g_nat_ptr_fields, g_nat_ptr_tokens, g_nat_ptr_members, g_nat_ptr_null;
#include "native/app.h"
/* --frame-dump-at FIELD FILE, repeatable: one frame image per field */
enum { FRAMEDUMPS_MAX = 256 };
static const char *g_framedump_files[FRAMEDUMPS_MAX]; static u32 g_framedump_fields[FRAMEDUMPS_MAX]; static int g_nframedumps;
static int g_framedump_due[FRAMEDUMPS_MAX];
static void frame_dump(const char *file)
{
    /* 16 MB, the 24-bit range the display list's address words reach (game/render/rdl.h RDL_MEM_SPACE): the console's 8 MB and,
     * past it, the online version's wide frame blocks (native/gfx3d.h) */
    enum { PAGE = 4096, SPACE = 0x1000000 };
    u8 *img = calloc(1, SPACE);
    FILE *d;
    for (u32 pa = 0; pa < SPACE; pa += PAGE) {
        gfx_page_read(pa, img + pa, PAGE);   /* the frame's memory as the RSP reads it (frame blocks and vertex buffers included) */
    }
    if (!(d = fopen(file, "wb")) || fwrite(img, 1, SPACE, d) != SPACE) { fprintf(stderr, "run: cannot write %s\n", file); _exit(2); }
    fclose(d);
    free(img);
}
/* FILE.frame/frame.rdlf: the frame's packed draw list as the app records and builds it (gcb.c hle_record / gcb_hle_build_ex: the pages
 * from the live state, the track scene's object identity from the typed state), for tools/render/rhle_render; the app's RUSH_SHOT_FRAME=1 */
#include "render/rdl.h"
#include "render/rdl_live.h"
#include "render/scene_native.h"
#include "render/ghost_car.h"
#include <sys/stat.h>
static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* with a frame dump: what decides each racing car's body (as web_car_body_state): "CARBODY car=.. kind=.. in_game=.. flags=.. color=..
 * render_state=.. view_slot=.. root=<root node flags> body=<body node flags> respawn=.. hide=.." */
static void frame_car_bodies(void)
{
    s32 counts[CAR_BODIES_COUNTS];

    car_bodies_counts(counts);
    out("CARBODIES frames=%d missing_frames=%d last_missing=%x\n", (int)counts[0], (int)counts[1], (unsigned)counts[2]);
    for (int car = 0; car < num_cars && car < RACE_SEATS; car++) {
        const CarData *c = &game_car[car];
        const Car *m = &cars[car];
        const CarPartSlot *s = &car_part_slots[car];
        out("CARBODY car=%d kind=%d in_game=%d flags=%x color=%u render_state=%d view_slot=%d root=%08x body=%08x respawn=%d hide=%d tex=%u rootid=%u pos=%.0f,%.0f node=%.0f,%.0f\n", car,
            (int)slots[car].kind, (int)m->in_game, (unsigned)c->flags, (unsigned)c->color, (int)c->render_state, (int)c->view_slot,
            s->model_nodes[0] > 0 ? (unsigned)models[s->model_nodes[0]].flags : 0u, s->node > 0 ? (unsigned)models[s->node].flags : 0u,
            (int)m->respawn, (int)m->hide_car, (unsigned)texframes[car * 3].res_id,
            s->model_nodes[0] > 0 ? (unsigned)models[s->model_nodes[0]].id : 0u, c->pos[0], c->pos[2],
            s->model_nodes[0] > 0 && models[s->model_nodes[0]].obj ? xform_pos(models[s->model_nodes[0]].obj, 0) : 0.0f,
            s->model_nodes[0] > 0 && models[s->model_nodes[0]].obj ? xform_pos(models[s->model_nodes[0]].obj, 2) : 0.0f);
    }
}
static void frame_page(void *user, uint32_t phys, uint8_t *dst) { (void)user; gfx_page_read(phys, dst, RDL_MEM_PAGE); }
static void frame_pack(const char *file, uint32_t task)
{
    enum { OBJMAP_MAX = 8192 };
    static RdlObjMapEntry objmap[OBJMAP_MAX];
    char dir[1024], path[1100];
    RdlMemory *mem = rdl_mem_new(frame_page, NULL);
    if (!mem) return;
    uint32_t nobjmap = rdl_live_track_objmap(objmap, OBJMAP_MAX), dl, ds;
    rdl_task_dl(mem, task, &dl, &ds, NULL, NULL);
    RdlParams p;
    memset(&p, 0, sizeof p);
    p.mem = mem; p.dl_start = dl; p.build_objects = 1; p.decode_textures = 1;
    p.objmap = objmap; p.nobjmap = nobjmap;
    p.clip_x_scale = rdl_host_clip_x_scale();
    p.clip_y_scale = rdl_host_clip_y_scale();
    RdlFrame fr;
    memset(&fr, 0, sizeof fr);
    uint8_t *blob = NULL;
    size_t len = 0;
    snprintf(dir, sizeof dir, "%s", file);
    char *dot = strrchr(dir, '.');
    if (dot && !strchr(dot, '/')) *dot = 0;
    strncat(dir, ".frame", sizeof dir - strlen(dir) - 1);
    if (rdl_run_frame(&p, &fr) >= 0 && rdl_pack_frame(&fr, &blob, &len) == 0) {
        mkdir(dir, 0755);
        snprintf(path, sizeof path, "%s/frame.rdlf", dir);
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(blob, 1, len, f) != len) fprintf(stderr, "run: cannot write %s\n", path);
        if (f) fclose(f);
    }
    free(blob);
    rdl_frame_free(&fr);
    rdl_mem_free(mem);
}
#include "kernel_image.c"
static const u8 *native_image(u32 field)
{
    if (!g_native_buf) g_native_buf = malloc(GC_RDRAM_SIZE);
    if (gc_mem_ops) {   /* since the switch the native state is the game's memory and gc_rdram only its residue (n64_import would reset the live state):
                         * the image is the memory as the game reads it (members, objects, foreign runs, the residue), the frame's display lists and
                         * the platform objects in the original's layouts (kernel_image.c). There is no direct image to equal: the gate is the base's
                         * hash of the whole image. */
        kernel_image_compose(g_native_buf);
        g_nat_fields++;
        return g_native_buf;
    }
    n64_import(gc_rdram);
    g_nat_ptr_fields += n64_stats.ptr_fields; g_nat_ptr_tokens += n64_stats.ptr_token; g_nat_ptr_members += n64_stats.ptr_member; g_nat_ptr_null += n64_stats.ptr_null;
    n64_compose(gc_rdram, g_native_buf);
    g_nat_fields++;
    if (memcmp(g_native_buf, gc_rdram, GC_RDRAM_SIZE)) {
        u32 bad = 0, first = 0;
        for (u32 i = 0; i < GC_RDRAM_SIZE; i++) if (g_native_buf[i] != gc_rdram[i]) { if (!bad) first = i; bad++; }
        if (!g_nat_mismatch) { g_nat_first_field = field; g_nat_first_addr = 0x80000000u | first; }
        g_nat_mismatch++; g_nat_bytes_bad += bad;
    }
    return g_native_buf;
}
#endif
static void ram_gate(u32 field)
{
    const u8 *img = gc_rdram;
#ifdef GC_NATIVE
    if (g_native_img && (g_ramhash || (g_ramdump_prefix && field == g_ramdump_field))) img = native_image(field);   /* composed only for a field that is hashed or dumped */
#endif
    const u8 *raw = img;
    if (g_ramhash || (g_ramdump_prefix && field == g_ramdump_field)) img = gram_mask_rdram(raw, GC_RDRAM_SIZE);
    const u8 *scr = gram_mask_scratch(pp_scratch, PP_SCRATCH_SIZE);
    if (g_ramhash)
        fprintf(g_ramhash, "%u %016llx %016llx\n", field, (unsigned long long)ram_hash(img, GC_RDRAM_SIZE),
                (unsigned long long)ram_hash(scr, PP_SCRATCH_SIZE));
    if (g_ramhash && gram_mask_has_known())
        fprintf(g_ramhash, "K %u %016llx\n", field, (unsigned long long)ram_hash(gram_mask_rdram_known(raw, GC_RDRAM_SIZE), GC_RDRAM_SIZE));
    if (g_ramhash) gram_scan_field(field, gram_mask_rdram_known(raw, GC_RDRAM_SIZE));   /* gram.py --scan ($GRAM_SCAN) */
#ifdef GC_NATIVE
    for (int k = 0; k < g_nframedumps; k++)
        if (field == g_framedump_fields[k]) g_framedump_due[k] = 1;   /* written at the next gfx task (on_sp): the task is in the image then */
#endif
    if (g_ramdump_prefix && field == g_ramdump_field) {
        char fn[1024]; FILE *d;
        snprintf(fn, sizeof fn, "%s.rdram", g_ramdump_prefix);
        if (!(d = fopen(fn, "wb")) || fwrite(img, 1, GC_RDRAM_SIZE, d) != GC_RDRAM_SIZE) { fprintf(stderr, "run: cannot write %s\n", fn); _exit(2); }
        fclose(d);
        snprintf(fn, sizeof fn, "%s.scratch", g_ramdump_prefix);
        if (!(d = fopen(fn, "wb")) || fwrite(scr, 1, PP_SCRATCH_SIZE, d) != PP_SCRATCH_SIZE) { fprintf(stderr, "run: cannot write %s\n", fn); _exit(2); }
        fclose(d);
    }
}
/* The memory image --dump-first / --dump-at write. Native build: the game's memory is the native state and gc_rdram only its
 * residue (pages of it are not mapped, so writing it fails), so the image is the one --native-image composes (kernel_image.c). */
static const u8 *dump_image(u32 field)
{
#ifdef GC_NATIVE
    return native_image(field);
#else
    (void)field;
    return gc_rdram;
#endif
}
#ifdef GC_NATIVE
#define g_native_img_on() (g_native_img)
#define g_framedump_on() (g_nframedumps > 0)
#else
#define g_native_img_on() 0
#define g_framedump_on() 0
#endif
static unsigned g_timeout;
static int g_timeout_set, g_rep_fd = -1;
static const char *g_dump_first; static u32 g_dump_state; static int g_dumped;   /* --dump-first STATE FILE */
/* development / mockups: --dump-at FIELD FILE writes the mirror at that field; --poke-at FIELD ADDR HEX
 * writes the bytes HEX at N64 address ADDR at that field (repeatable), so the game itself draws edited strings/menus */
static const char *g_dump_at_file; static u32 g_dump_at_field;
static struct { u32 field, addr; char hex[512]; } g_pokes[32]; static int g_npokes;
/* controller accessories */
static int g_pak_on, g_pak_env;
static int g_pak_kind0[4]; static const char *g_pak_file[4]; static const char *g_pak_dump[4];
static int pak_kind_of(const char *s)
{
    if (!strncmp(s, "mem", 3)) return BOOT_PAK_MEM;
    if (!strncmp(s, "rumble", 6)) return BOOT_PAK_RUMBLE;
    return BOOT_PAK_NONE;
}
static const char *pak_kind_name(int k) { return k == BOOT_PAK_MEM ? "mem" : k == BOOT_PAK_RUMBLE ? "rumble" : "none"; }
/* `pak P blank` of a session: a 32 KB image of zeros in a file of its own ($TMPDIR, made again each time), which the pak loads as it is (boot_pak.c
 * load_or_create formats only a file of another size) */
static const char *blank_pak_file(int port)
{
    static char path[4][512];
    const char *t = getenv("TMPDIR");
    static u8 zero[32768];
    FILE *f;
    snprintf(path[port], sizeof path[port], "%s/rush-blank-pak-%d-%d.mpk", t && *t ? t : "/tmp", (int)getpid(), port);
    f = fopen(path[port], "wb");
    if (!f) return NULL;
    fwrite(zero, 1, sizeof zero, f);
    fclose(f);
    return path[port];
}

static void load_other(const char *p)
{
    FILE *f = fopen(p, "r"); char l[256];
    if (!f) return;
    while (fgets(l, sizeof l, f)) { unsigned a; if (l[0] != '#' && sscanf(l, "%x", &a) == 1 && g_nother < 256) g_other[g_nother++] = a; }
    fclose(f);
}

static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* ---- session scripts: the emulator session language of tools/coverage/emu/m64cov.c ---- */
static char *g_sl[8192]; static int g_nsl, g_spc, g_sess, g_squit;
static u32 g_spad[RACE_SEATS];            /* mupen layout; 4..15: the seat pads of the online version (--seats) */
static u8 g_spad_seat[RACE_SEATS];        /* a session drove this seat pad (`hold P HEX`, P 4..15): it is present */
static int g_wait_kind; static u32 g_wait_left, g_gap_after, g_wait_addr, g_wait_mask, g_wait_val, g_wait_to;
static int g_press_port, g_release_after, g_sauto[4], g_sahead[4];
static int g_wait_timeouts;
static void sess_load(const char *p, int depth)
{
    FILE *f = fopen(p, "r"); char l[512];
    if (!f) { fprintf(stderr, "run: cannot open %s\n", p); exit(2); }
    while (fgets(l, sizeof l, f)) {
        char *q = l; while (*q == ' ' || *q == '\t') q++;
        if (!strncmp(q, "@include", 8) && depth < 8) {
            char fn[256] = "", path[1024]; sscanf(q + 8, "%255s", fn);
            const char *sl = strrchr(p, '/');
            snprintf(path, sizeof path, "%.*s%s", sl ? (int)(sl - p + 1) : 0, p, fn);
            sess_load(path, depth + 1); continue;
        }
        if (g_pak_env && !strncmp(q, "#env M64COV_PADS=", 17)) {   /* c:kind,... per controller */
            char *e = q + 17;
            for (int port = 0; port < 4 && *e && *e != '\n'; port++) {
                char *c = strchr(e, ':');
                if (!c) break;
                g_pak_kind0[port] = pak_kind_of(c + 1);
                char *n = strchr(c, ',');
                if (!n) break;
                e = n + 1;
            }
            g_pak_on = 1;
        }
        if (g_nsl < 8192) g_sl[g_nsl++] = strdup(q);
    }
    fclose(f);
}
static int sess_is(const char *p)
{
    FILE *f = fopen(p, "r"); char l[512]; int r = 0;
    if (!f) return 0;
    while (fgets(l, sizeof l, f)) {
        char *q = l; while (*q == ' ' || *q == '\t') q++;
        if (*q == '#' || *q == '\n' || *q == 0) continue;
        r = (*q == '@' || (*q >= 'a' && *q <= 'z')); break;
    }
    fclose(f); return r;
}
static float s_rdf(u32 a) { return pp_ld_f32(a); }
static void sess_autopilot(int p)
{   /* the closed-loop autopilot of references/race-rules.md / m64cov.c, reading the same RDRAM words */
    static float px[4][16], pz[4][16]; static int ph[4], stuck[4], rev[4];
    u32 rec = 0x80152818u + 0x3B8u * (u32)p;
    float x = s_rdf(rec + 8), z = s_rdf(rec + 0x10);
    u32 n = pp_ld_u32(0x801407F0u) >> 16, pts = pp_ld_u32(0x801407F4u);
    if (n == 0 || n > 4000 || (pts & 0x7FFFFF) == 0) return;
    pts = 0x80000000u | (pts & 0x7FFFFF);
    u32 best = 0; float bd = 1e30f;
    for (u32 i = 0; i < n; i++) {
        float dx = (float)pp_ld_s16(pts + 6 * i) - x, dz = (float)pp_ld_s16(pts + 6 * i + 4) - z;
        if (dx * dx + dz * dz < bd) { bd = dx * dx + dz * dz; best = i; }
    }
    u32 t = (best + (u32)g_sahead[p]) % n;
    if (getenv("PLAYTHRU_TRACE") && (boot_os_field() % 600) == 0)
        fprintf(stderr, "CAR p=%d field=%u x=%.0f z=%.0f point=%u/%u\n", p, boot_os_field(), x, z, best, n);
    float tx = (float)pp_ld_s16(pts + 6 * t) - x, tz = (float)pp_ld_s16(pts + 6 * t + 4) - z;
    float hx = s_rdf(rec + 0x50 + 24), hz = s_rdf(rec + 0x50 + 32);
    float mx = x - px[p][ph[p]], mz = z - pz[p][ph[p]];
    px[p][ph[p]] = x; pz[p][ph[p]] = z; ph[p] = (ph[p] + 1) & 15;
    if (mx * mx + mz * mz < 16.0f) stuck[p]++; else stuck[p] = 0;
    if (stuck[p] > 45 && !rev[p]) { rev[p] = 50; stuck[p] = 0; }
    float ang = atan2f(hx * tz - hz * tx, hx * tx + hz * tz);
    int st = (int)(ang * 90.0f) * g_sauto[p];
    if (st > 80) st = 80;
    if (st < -80) st = -80;
    if (rev[p]) { rev[p]--; g_spad[p] = 0x0040u | ((u32)((-st) & 0xFF) << 16); }
    else g_spad[p] = 0x0080u | ((u32)(st & 0xFF) << 16);
}
/* `hunt P MODE [X Z]`: the battle autopilot of player P, reading the same RDRAM words as the game (game_car 0x80152818, 0x3B8 per player: x +8,
 * z +0x10, heading row +0x68 / +0x70, pl_active +0x308, pl_weapon +0x384, 8 = none; level_objects 0x8014D280, 130 x 0x70: flags +4, bit 1 a pickup
 * on show, pos +0x38, kind +0x50, the pickups 350..360). MODE 1: armed, steer at the nearest other active player and fire (Z, 3 fields on, 3 off);
 * unarmed, drive to the nearest pickup on show. MODE 2: drive to (X, Z); MODE 3: reverse to (X, Z); within 12 units of it, fire. MODE 4: adds
 * (X, Z) to the player's waypoints (16 at most) and drives them in turn: the race autopilot (`auto P -1 10`) until within 200 units of the
 * waypoint, then straight at it; within 15 units it takes the next one, and after the last the race autopilot only. MODE 0: off. Reverse is C-left
 * (0x0200 in the pad word: the reverse slot of references/input-and-controls.md); B is the brake. The steering is the race autopilot's (gain -1); stuck
 * for 45 fields (moved under 4 units in 16 fields), it backs off for 50 fields, as the race autopilot does. */
static int g_shunt[4]; static float g_shx[4], g_shz[4];
static float g_shq[4][16][2]; static int g_shqn[4], g_shqi[4];   /* MODE 4: the waypoints, their count, the one driven to */
static void sess_hunt(int p)
{
    static float px[4][16], pz[4][16]; static int ph[4], stuck[4], rev[4]; static u32 tick[4];
    u32 rec = 0x80152818u + 0x3B8u * (u32)p;
    float x = s_rdf(rec + 8), z = s_rdf(rec + 0x10), tx = x, tz = z, bd = 1e30f;
    int mode = g_shunt[p], back = mode == 3, fire = 0;
    if (mode == 4) {
        while (g_shqi[p] < g_shqn[p]) {
            float wx = g_shq[p][g_shqi[p]][0] - x, wz = g_shq[p][g_shqi[p]][1] - z;
            if (wx * wx + wz * wz >= 225.0f) break;
            g_shqi[p]++;
        }
        if (g_shqi[p] < g_shqn[p]) { g_shx[p] = g_shq[p][g_shqi[p]][0]; g_shz[p] = g_shq[p][g_shqi[p]][1]; }
    }
    if (mode == 4 && (g_shqi[p] >= g_shqn[p] || (g_shx[p] - x) * (g_shx[p] - x) + (g_shz[p] - z) * (g_shz[p] - z) > 40000.0f)) {
        int gain = g_sauto[p], ahead = g_sahead[p];
        g_sauto[p] = -1; g_sahead[p] = 10;
        sess_autopilot(p);
        g_sauto[p] = gain; g_sahead[p] = ahead;
        return;
    }
    if (mode == 2 || mode == 3 || mode == 4) {
        tx = g_shx[p]; tz = g_shz[p];
        fire = (tx - x) * (tx - x) + (tz - z) * (tz - z) < 144.0f;
    } else if ((s8)pp_ld_u8(rec + 0x384) != 8) {
        for (int q = 0; q < 6; q++) {
            u32 o = 0x80152818u + 0x3B8u * (u32)q;
            float dx = s_rdf(o + 8) - x, dz = s_rdf(o + 0x10) - z;
            if (q == p || pp_ld_u8(o + 0x308) == 0 || dx * dx + dz * dz >= bd) continue;
            bd = dx * dx + dz * dz; tx = x + dx; tz = z + dz; fire = 1;
        }
    } else {
        for (u32 i = 0; i < 130; i++) {
            u32 o = 0x8014D280u + 0x70u * i;
            s16 k = pp_ld_s16(o + 0x50);
            float dx = s_rdf(o + 0x38) - x, dz = s_rdf(o + 0x40) - z;
            if (k < 350 || k > 360 || !(pp_ld_u8(o + 4) & 2u) || dx * dx + dz * dz >= bd) continue;
            bd = dx * dx + dz * dz; tx = x + dx; tz = z + dz;
        }
    }
    tx -= x; tz -= z;
    float hx = s_rdf(rec + 0x50 + 24), hz = s_rdf(rec + 0x50 + 32);
    if (back) { hx = -hx; hz = -hz; }
    float mx = x - px[p][ph[p]], mz = z - pz[p][ph[p]];
    px[p][ph[p]] = x; pz[p][ph[p]] = z; ph[p] = (ph[p] + 1) & 15;
    if (mx * mx + mz * mz < 16.0f) stuck[p]++; else stuck[p] = 0;
    if (stuck[p] > 45 && !rev[p]) { rev[p] = 180; stuck[p] = 0; }
    float ang = atan2f(hx * tz - hz * tx, hx * tx + hz * tz);
    int st = (int)(ang * -90.0f);
    if (st > 80) st = 80;
    if (st < -80) st = -80;
    u32 z_btn = (fire && (tick[p]++ % 6) < 3) ? 0x0020u : 0;
    if (rev[p]) { rev[p]--; back = !back; }
    if (back) g_spad[p] = 0x0200u | z_btn | ((u32)((-st) & 0xFF) << 16);
    else g_spad[p] = 0x0080u | z_btn | ((u32)(st & 0xFF) << 16);
    if (getenv("HUNT_TRACE") && (boot_os_field() % 120) == 0)
        fprintf(stderr, "HUNT p=%d field=%u mode=%d x=%.0f z=%.0f to=%.0f,%.0f fire=%d stuck=%d rev=%d pad=%08X\n", p, boot_os_field(), mode, x, z, x + tx, z + tz, fire, stuck[p], rev[p], g_spad[p]);
}
static void out(const char *fmt, ...);
static void sess_reset(void);
static void sess_step(u32 field)
{
    if (g_wait_kind) {
        if (g_wait_kind == 1) { if (--g_wait_left) return; }
        else if (g_wait_kind == 2) {
            if (--g_wait_left) return;
            if (g_release_after) { g_spad[g_press_port] = 0; g_release_after = 0; g_wait_left = g_gap_after; if (g_wait_left) return; }
        } else if (g_wait_kind == 3) {
            u32 v = pp_ld_u32(g_wait_addr) & g_wait_mask;
            int ok = (g_wait_addr == 0x801174B4u && g_wait_val == 0xFFFFFFFFu) ? (v != 0) : (v == g_wait_val);
            if (!ok) { if (--g_wait_to) return; g_wait_timeouts++; }
            out("WAIT %s field=%u %s line=%d state=0x%08X: %s", g_name, field, ok ? "ok" : "TIMEOUT", g_spc,
                pp_ld_u32(0x801174B4u), g_sl[g_spc - 1]);
        }
        g_wait_kind = 0;
    }
    while (g_spc < g_nsl) {
        char *l = g_sl[g_spc++];
        char cmd[32] = "", a[256] = "", b[64] = "", c[64] = "", d[64] = "";
        if (sscanf(l, "%31s %255s %63s %63s %63s", cmd, a, b, c, d) < 1 || cmd[0] == '#') continue;
        if (!strcmp(cmd, "wait")) { g_wait_left = (u32)strtoul(a, 0, 0); if (g_wait_left) { g_wait_kind = 1; return; } }
        else if (!strcmp(cmd, "hold")) { int p = atoi(a) & 15; g_spad[p] = (u32)strtoul(b, 0, 16); g_spad_seat[p] = 1; }
        else if (!strcmp(cmd, "release")) { if (a[0]) g_spad[atoi(a) & 3] = 0; else g_spad[0] = g_spad[1] = g_spad[2] = g_spad[3] = 0; }
        else if (!strcmp(cmd, "press")) {
            g_press_port = atoi(a) & 3; g_spad[g_press_port] = (u32)strtoul(b, 0, 16);
            g_wait_left = c[0] ? (u32)strtoul(c, 0, 0) : 4; g_gap_after = d[0] ? (u32)strtoul(d, 0, 0) : 16;
            g_release_after = 1; g_wait_kind = 2; return;
        }
        else if (!strcmp(cmd, "waitstate")) {
            g_wait_kind = 3; g_wait_addr = 0x801174B4u; g_wait_mask = (u32)strtoul(a, 0, 16); g_wait_val = 0xFFFFFFFFu;
            g_wait_to = b[0] ? (u32)strtoul(b, 0, 0) : 3000; return;
        }
        else if (!strcmp(cmd, "waitw")) {
            g_wait_kind = 3; g_wait_addr = (u32)strtoul(a, 0, 16); g_wait_mask = (u32)strtoul(b, 0, 16); g_wait_val = (u32)strtoul(c, 0, 16);
            g_wait_to = d[0] ? (u32)strtoul(d, 0, 0) : 3000; return;
        }
        else if (!strcmp(cmd, "phase")) out("PHASE %s field=%u name=%s state=0x%08X\n", g_name, field, a, pp_ld_u32(0x801174B4u));
        else if (!strcmp(cmd, "auto")) { int p = atoi(a) & 3; g_sauto[p] = atoi(b); g_sahead[p] = c[0] ? atoi(c) : 10; if (!g_sauto[p]) g_spad[p] = 0; }
        else if (!strcmp(cmd, "hunt")) {
            int p = atoi(a) & 3; g_shunt[p] = atoi(b); g_shx[p] = strtof(c, 0); g_shz[p] = strtof(d, 0);
            if (g_shunt[p] == 4 && g_shqn[p] < 16) { g_shq[p][g_shqn[p]][0] = g_shx[p]; g_shq[p][g_shqn[p]][1] = g_shz[p]; g_shqn[p]++; }
            if (!g_shunt[p]) g_spad[p] = 0;
        }
        else if (!strcmp(cmd, "poke")) {   /* `poke ADDR HEX`: the bytes HEX at the game's address ADDR now (a state a session cannot drive to: a pickup's effect, a health) */
            u32 at = (u32)strtoul(a, 0, 16);
            for (const char *h = b; h[0] && h[1]; h += 2) { unsigned v; sscanf(h, "%2x", &v); pp_st_u8(at++, (u8)v); }
            out("POKE %s field=%u addr=0x%s bytes=%s\n", g_name, field, a, b);
        }
        else if (!strcmp(cmd, "quit")) { g_squit = 1; return; }
        else if (!strcmp(cmd, "reset")) { out("RESET %s field=%u state=0x%08X\n", g_name, field, pp_ld_u32(0x801174B4u)); sess_reset(); return; }
        else if (!strcmp(cmd, "pak") && g_pak_on) {
            int port = atoi(a) & 3, k = pak_kind_of(b);
            if (!strcmp(b, "blank")) {      /* an unformatted Controller Pak (every byte 0: no ID, no file system), as a pak the player never formatted */
                boot_pak_insert(port, BOOT_PAK_MEM, blank_pak_file(port));
                out("PAKSET field=%u port=%d kind=blank\n", field, port + 1);
            } else {
                boot_pak_insert(port, k, k == BOOT_PAK_MEM ? g_pak_file[port] : NULL);
                out("PAKSET field=%u port=%d kind=%s\n", field, port + 1, pak_kind_name(k));
            }
        }
        else if (!strcmp(cmd, "shot") || !strcmp(cmd, "dump") || !strcmp(cmd, "pak") || !strcmp(cmd, "present")) {}
        else out("WAIT %s field=%u UNKNOWN line=%d: %s", g_name, field, g_spc, l);
    }
    if (g_spc >= g_nsl) g_squit = 1;
}
static void out(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    if (g_rep) { va_start(ap, fmt); vfprintf(g_rep, fmt, ap); va_end(ap); fflush(g_rep); }
    fflush(stdout);
}


/* --realtime-from FIELD: from that field on, one field per 1/60 s of wall time (a live lobby's bots and timers run on
 * the wall clock: tools/online/lobby_frames.sh). realtime_pace.c: its own unit, the game names a global `clock` */
static u32 g_realtime_from = 0xFFFFFFFFu;
void realtime_pace(unsigned field, unsigned from);
/* the 16-seat check (--seats): one line with the race's cars, "SEATS name field=.. cars=.. humans=.. views=.. car=slot:kind:laps:place:locked:distance:clock:x:z:speed ..."
 * (kind 1 drone, 2 human), every 600 fields and at the end */
/* --seat-setups: each remote seat (past the local views) hands over its own choices, as the host's seat table would: car body seat % 13, the
 * first option of each part, paint seat % 4, the original's wheels, gearbox automatic, the name "SEAT n" */
static int g_seat_setups;
/* --seat-car SEAT:MODEL:PAINT (repeatable, with --seat-setups): that remote seat's car body and paint instead of seat % 13, seat % 4 */
enum { SEAT_CARS_MAX = 16 };
static int g_seat_cars[SEAT_CARS_MAX][3];
static int g_nseat_cars;
static void seat_setups_apply(void)
{
    int first = seat_match.local > 0 ? seat_match.local : 1;

    for (int seat = first; seat < RACE_SEATS; seat++) {
        SeatSetup *setup = &seat_setup[seat];

        memset(setup, 0, sizeof *setup);
        setup->model = (s8)(seat % 13);
        setup->paint = (s8)(seat % 4);
        setup->wheel_front = 1.0f;
        setup->wheel_rear = 1.0f;
        snprintf((char *)setup->name, sizeof setup->name, "SEAT %d", seat + 1);
        setup->set = 1;
    }
    for (int k = 0; k < g_nseat_cars; k++) {
        int seat = g_seat_cars[k][0];
        if (seat < first || seat >= RACE_SEATS) continue;
        seat_setup[seat].model = (s8)g_seat_cars[k][1];
        seat_setup[seat].paint = (s8)g_seat_cars[k][2];
    }
}

static void seats_report(u32 field)
{
    char line[4096];
    int n = snprintf(line, sizeof line, "SEATS %s field=%u mode=%d cars=%d humans=%d views=%d", g_name, field, (int)game_mode, (int)num_cars,
                     (int)num_humans, (int)nplayers);
    n += snprintf(line + n, sizeof line - n, " ai=%d:", (int)ai_count);
    for (int i = 0; i < ai_count && i < RACE_SEATS; i++) n += snprintf(line + n, sizeof line - n, "%s%d", i ? "," : "", ai_list[i].car_index);
    for (int i = 0; i < num_cars && i < RACE_SEATS && n < (int)sizeof line - 64; i++) {
        const Car *car = &cars[i];
        const CarData *rec = &game_car[car->slot];
        n += snprintf(line + n, sizeof line - n, " %d:%d:%d:%d:%d:%.0f:%.0f:%.0f:%.0f:%.0f", car->slot, cars[car->slot].kind, cars[car->slot].laps,
                      rec->place, rec->place_locked, rec->distance, cars[car->slot].clock, rec->pos[0], rec->pos[2], cars[car->slot].magvel);
    }
    out("%s\n", line);
}

static int on_retrace(void *user, u32 field)
{
    (void)user;
    realtime_pace(field, g_realtime_from);
    g_field_now = field;
    if (seat_match.cars > 0 && field % 600 == 0) seats_report(field);
    if (getenv("RUN_WATCH")) {
        static u32 wa[32]; static int wn = -1;
        if (wn < 0) { char *e = getenv("RUN_WATCH"); wn = 0; while (*e && wn < 32) { wa[wn++] = (u32)strtoul(e, &e, 16); if (*e == ',') e++; } }
        fprintf(stderr, "WATCH %u", field); for (int k = 0; k < wn; k++) fprintf(stderr, " %08X", pp_ld_u32(wa[k])); fprintf(stderr, "\n");
    }
    if (g_ramhash || g_ramdump_prefix || g_native_img_on() || g_framedump_on()) ram_gate(field);
    u32 st = pp_ld_u32(0x801174B4u), pv = pp_ld_u32(0x801174B8u);
    /* the session clock starts with the first gfx task, as in the emulator frontends (m64cov / m64sbs: the
     * script steps in mupen's frame callback, which first fires when the first gfx task completed). Before
     * it the game thread has not run: 0x801174B4 still holds its static value 0xFFFFFFFF (osContInit's
     * power-on wait, until ~field 22, references/input-and-controls.md), which would satisfy any `waitstate` at once */
    if (g_sess && !g_squit && boot_stats.gfx_tasks) {
        for (int p = 0; p < 4; p++) if (g_sauto[p] && (st & 0x400000u)) sess_autopilot(p);
        for (int p = 0; p < 4; p++) if (g_shunt[p] && (st & 0x400000u)) sess_hunt(p);
        sess_step(field);
        if (g_squit) out("SESSION %s end field=%u state=0x%08X wait_timeouts=%d\n", g_name, field, st, g_wait_timeouts);
    }
    if (g_dump_first && !g_dumped && boot_stats.gfx_tasks && (st & g_dump_state)) {   /* not the static 0xFFFFFFFF */
        /* the mirror (big-endian, as the emulator dumps) at the first retrace whose state has a
         * bit of STATE: the first race frame 0x200000 for the key-structure gate */
        FILE *d = fopen(g_dump_first, "wb");
        if (!d || fwrite(dump_image(field), 1, GC_RDRAM_SIZE, d) != GC_RDRAM_SIZE) { fprintf(stderr, "run: cannot write %s\n", g_dump_first); _exit(2); }
        fclose(d);
        g_dumped = 1;
        out("DUMP %s field=%u state=0x%08X %s\n", g_name, field, st, g_dump_first);
    }
    for (int k = 0; k < g_npokes; k++)
        if (g_pokes[k].field == field) {
            const char *h = g_pokes[k].hex; u32 a = g_pokes[k].addr;
            for (; h[0] && h[1]; h += 2) { unsigned b; sscanf(h, "%2x", &b); pp_st_u8(a++, (u8)b); }
            out("POKE %s field=%u addr=0x%08X bytes=%u\n", g_name, field, g_pokes[k].addr, (unsigned)(strlen(g_pokes[k].hex) / 2));
        }
    if (g_dump_at_file && field == g_dump_at_field) {
        FILE *d = fopen(g_dump_at_file, "wb");
        if (!d || fwrite(dump_image(field), 1, GC_RDRAM_SIZE, d) != GC_RDRAM_SIZE) { fprintf(stderr, "run: cannot write %s\n", g_dump_at_file); _exit(2); }
        fclose(d);
        out("DUMP %s field=%u state=0x%08X %s\n", g_name, field, st, g_dump_at_file);
    }
    if (st != g_last_state || pv != g_last_prev) {
        out("STATE %s field=%u state=0x%08X prev=0x%08X frames=%u swaps=%u gfx=%u\n", g_name, field, st, pv,
            pp_ld_u32(0x80142AFCu), boot_stats.swaps, boot_stats.gfx_tasks);
        g_last_state = st; g_last_prev = pv;
    }
    if (g_trace && field % 60 == 0)
        out("TICK %s field=%u frames=%u swaps=%u gfx=%u audio=%u si=%u res=%u\n", g_name, field,
            pp_ld_u32(0x80142AFCu), boot_stats.swaps, boot_stats.gfx_tasks, boot_stats.audio_tasks,
            boot_stats.si_reads, boot_stats.res_loads);
    if (g_stop_at_stub && g_first_own_field != 0xFFFFFFFFu) return 1;
    if (sbs_on && sbs_retrace()) return 1;
    if (g_sess && g_squit) return 1;
    return field >= g_fields;
}

/* gc_fatal / pp_fault abort: report where the machine died, with the stubs so far */
static void on_abort(int sig)
{
    (void)sig;
    out("PLAYABLE %s first_own_stub_field=%d first_own_stub=0x%08X frames_before=%u\n", g_name,
        g_first_own_field == 0xFFFFFFFFu ? -1 : (int)g_first_own_field, g_first_own_addr,
        g_first_own_field == 0xFFFFFFFFu ? pp_ld_u32(0x80142AFCu) : g_frames_at_own);
    out("DIED %s field=%u thread=%s frames=%u state=0x%08X\n", g_name, boot_os_field(), boot_os_current_name(),
        pp_ld_u32(0x80142AFCu), pp_ld_u32(0x801174B4u));
    boot_os_dump(stdout);
    if (g_dump_on_die) { FILE *d = fopen(g_dump_on_die, "wb"); if (d) { fwrite(gc_rdram, 1, GC_RDRAM_SIZE, d); fclose(d); } }
    if (g_ramhash) fclose(g_ramhash);
    if (g_rep) fclose(g_rep);
    fflush(stdout);
    RUN_EXIT(3);
}

/* --timeout SECONDS (default $PLAYABLE_TIMEOUT, else 600; 0 = no limit): a wall-clock
 * limit, so a game-side endless loop (no retrace ever reaches on_retrace, e.g. battle's
 * pickup_respawn for(;;) at state 0x400000, references/front-end-screens.md) is reported as TIMEOUT
 * instead of hanging the --modes table. The SIGALRM handler is async-signal-safe: it
 * formats into a local buffer by hand and write(2)s it (no stdio, no malloc); the game
 * words it reports are plain loads from the mirror. */
static char *ts_str(char *p, const char *s) { while (*s) *p++ = *s++; return p; }
static char *ts_dec(char *p, long v)
{
    char t[24]; int n = 0;
    if (v < 0) { *p++ = '-'; v = -v; }
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 23);
    while (n) *p++ = t[--n];
    return p;
}
static char *ts_hex(char *p, u32 v)
{
    p = ts_str(p, "0x");
    for (int i = 7; i >= 0; i--) *p++ = "0123456789ABCDEF"[(v >> (4 * i)) & 15];
    return p;
}
static void on_timeout(int sig)
{
    (void)sig;
    char buf[512], *p = buf;
    p = ts_str(p, "PLAYABLE "); p = ts_str(p, g_name);
    p = ts_str(p, " first_own_stub_field="); p = ts_dec(p, g_first_own_field == 0xFFFFFFFFu ? -1 : (long)g_first_own_field);
    p = ts_str(p, " first_own_stub="); p = ts_hex(p, g_first_own_addr);
    p = ts_str(p, " frames_before="); p = ts_dec(p, g_first_own_field == 0xFFFFFFFFu ? (long)pp_ld_u32(0x80142AFCu) : (long)g_frames_at_own);
    p = ts_str(p, "\nTIMEOUT "); p = ts_str(p, g_name);
    p = ts_str(p, " field="); p = ts_dec(p, (long)boot_os_field());
    p = ts_str(p, " frames="); p = ts_dec(p, (long)pp_ld_u32(0x80142AFCu));
    p = ts_str(p, " stubs="); p = ts_dec(p, g_nstubs_seen);
    p = ts_str(p, " state="); p = ts_hex(p, pp_ld_u32(0x801174B4u));
    p = ts_str(p, " game_mode="); p = ts_dec(p, (long)pp_ld_s32(0x8014A110u));
    p = ts_str(p, "\n");
    ssize_t r = write(1, buf, (size_t)(p - buf));
    if (g_rep_fd >= 0) r = write(g_rep_fd, buf, (size_t)(p - buf));
    (void)r;
    if (getenv("PLAYABLE_DUMP_THREADS")) boot_os_dump(stdout);   /* development: where every N64 thread waits (not async-signal-safe) */
    fflush(stdout);
    RUN_EXIT(4);
}


static void on_pad(void *user, int ch, u16 *b, s8 *x, s8 *y, int *present)
{
    (void)user;
    *present = 1;   /* four controllers, as in every emulator capture (bitpattern 0x0F) */
    if (ch >= 4) {   /* a seat pad of the online version (boot.h): present when a script line drives it */
        *present = 0;
        for (int i = 0; i < g_nsteps; i++) if (g_steps[i].pad == ch) *present = 1;
        if (g_sess && g_spad_seat[ch & 15]) *present = 1;
        if (!*present) return;
    }
    if (sbs_on && sbs_pad(ch, b, x, y)) return;
    if (g_sess) {   /* mupen layout -> N64: the two button bytes swap; axes from bits 16-23 / 24-31 */
        u32 v = g_spad[ch & 15];
        *b = (u16)(((v & 0xFF) << 8) | ((v >> 8) & 0xFF)); *x = (s8)(v >> 16); *y = (s8)(v >> 24);
        return;
    }
    u32 f = boot_os_field();
    for (int i = 0; i < g_nsteps; i++) {
        if (g_steps[i].field > f) break;
        if (g_steps[i].pad != ch) continue;
        if (g_steps[i].hold && f >= g_steps[i].field + g_steps[i].hold) { *b = 0; *x = g_steps[i].x; *y = g_steps[i].y; }
        else { *b = g_steps[i].buttons; *x = g_steps[i].x; *y = g_steps[i].y; }
    }
}

static void on_sp(void *user, const struct OSScTask *task, u32 type)
{
    static int tr = -1;
    (void)user; (void)task;
    if (type == 1) g_gfx_seen++;
#ifdef GC_NATIVE
    /* a frame dump due (--frame-dump-at): the first gfx task from its field on, while the task and its display list are in flight
     * (between tasks the image holds no OSTask for rdl_dump to find) */
    if (type == 1)
        for (int k = 0; k < g_nframedumps; k++)
            if (g_framedump_due[k]) {
                g_framedump_due[k] = 0;
                frame_dump(g_framedump_files[k]);
                frame_pack(g_framedump_files[k], gfx_rsp_task_word(task));
                /* the OSTask as the RSP addresses it (rdl_dump --task ADDR): the record's layout is not the scan's */
                out("FRAMEDUMP %s field=%u task=%08X\n", g_framedump_files[k], boot_os_field(), gfx_rsp_task_word(task));
                frame_car_bodies();
            }
#endif
    if (tr < 0) tr = getenv("RUN_SP_TRACE") != NULL;
    if (tr && type == 1) printf("SPTMP field=%u gfx=%u frames=%u\n", boot_os_field(), g_gfx_seen, pp_ld_u32(0x80142AFCu));
}
/* RUN_AUDIO_TAP=FILE: every audio task the game hands to the platform layer, as a task file (tools/audio/native/audio_tap.h): the SFD blocks
 * encoded from the task's AudioBlocks, big-endian as the RSP reads them, and the sample bytes the voices name, read through the address view */
#include "../audio/native/audio_tap.h"
#include "native/types.h"
#include "native/platform.h"
#if __has_include("runtime/pp_mem.h")
#include "runtime/pp_mem.h"   /* the address accessors (a tree before game/runtime/pp_mem.h has them in pp_rt.h) */
#endif
/* `reset` of a session: the RESET button (the emulator sessions' m64cov `reset`, tools/coverage/sessions/resetbtn.txt): the pre-NMI event. The scheduler
 * jams its pre-NMI message into every client queue, and frame_event_dispatch's type 4 runs snd_pre_nmi and apply_display_mode, blanks the video, stops
 * the rumble and parks the game thread for good, as the game does in the half second before the console's NMI restarts the CPU. That restart ends
 * the session: a 3 s wall-clock alarm prints RESET-END and exits (the parked thread never hands the processor back). */
/* the wall-clock alarms (--timeout, the reset session's end). The Wasm runner (web/build.sh runner) has none: the game runs
 * synchronously inside main, so a JavaScript timer could never fire before the run ends, and a pending one keeps Node alive after
 * _exit. */
static void run_alarm(unsigned seconds)
{
#ifdef __EMSCRIPTEN__
    (void)seconds;
#else
    alarm(seconds);
#endif
}
static void on_reset_alarm(int sig)
{
    static const char m[] = "RESET-END\n";
    (void)sig;
    (void)!write(1, m, sizeof m - 1);
    _exit(0);
}
static void sess_reset(void)
{
    signal(SIGALRM, on_reset_alarm);
    run_alarm(3);
    kernel_post_event(OS_EVENT_PRENMI);
}
static void tap_put32(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
static void tap_put16(u8 *p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static void tap_read(u32 phys, u8 *dst, u32 n)   /* n bytes of the image at a physical address (any alignment) */
{
    for (u32 i = 0; i < n; i++)
        dst[i] = (u8)(n64_peek_u32((0x80000000u | (phys + i)) & ~3u) >> (24 - 8 * ((phys + i) & 3)));
}
static void tap_sink(const AudioTask *task, void *ud)
{
    static u8 sfd[8 * AUDIO_TAP_SFD];
    u32 n = task->blocks < 8 ? task->blocks : 8, b, v, k;
    (void)ud;
    memset(sfd, 0, sizeof sfd);
    for (b = 0; b < n; b++) {
        const AudioBlock *blk = &task->commands[b];
        u8 *o = sfd + b * AUDIO_TAP_SFD;
        tap_put16(o, blk->count);
        tap_put16(o + 2, blk->sample);
        tap_put32(o + 4, blk->changed);
        tap_put32(o + 8, blk->work);
        tap_put32(o + 0xC, blk->loop ? 1u : 0u);   /* the loop marker: only whether it is set (compare_taps.py compares it so) */
        for (v = 0; v < 32; v++) {
            const AudioCmd *c = &blk->cmd[v];
            u8 *vp = o + 0x10 + v * 0x50;
            for (k = 0; k < 4; k++) { tap_put32(vp + 4 * k, c->start[k]); tap_put32(vp + 0x10 + 4 * k, c->step[k]); }
            tap_put16(vp + 0x20, c->phase);
            tap_put16(vp + 0x22, c->rate);
            for (k = 0; k < 2; k++) {
                u8 *pc = vp + 0x24 + 12 * k;
                tap_put32(pc, c->pieces[k].ram[0]); tap_put32(pc + 4, c->pieces[k].ram[1]);
                tap_put16(pc + 8, c->pieces[k].len[0]); tap_put16(pc + 10, c->pieces[k].len[1]);
            }
            vp[0x3C] = c->blocks_a; vp[0x3D] = c->blocks_b; vp[0x3E] = c->skip_a; vp[0x3F] = c->skip_b;
            tap_put32(vp + 0x40, c->codebook);
            tap_put32(vp + 0x44, c->output);
            tap_put16(vp + 0x48, c->end_a); tap_put16(vp + 0x4A, c->end_b);
            tap_put16(vp + 0x4C, c->step_len); tap_put16(vp + 0x4E, c->loop_skip);
        }
    }
    audio_tap_task(boot_os_field(), AUDIO_TAP_NATIVE_SFD, n, sfd, tap_read);   /* the blocks are host records (no address): a fixed place in the task file */
}
static unsigned long g_motor_on[4];
static void on_motor(int port, int on)
{
    if (on) g_motor_on[port & 3]++;
    out("RUMBLE field=%u port=%d on=%d state=0x%08X\n", boot_os_field(), port + 1, on, pp_ld_u32(0x801174B4u));
}

/* a script's "# mem 4" line: the console has no Expansion Pak (osMemSize 4 MB: the game's heap ends at 0x80400000 and expansion_pak is 0) */
static void script_mem(const char *p)
{
    FILE *f = fopen(p, "r"); char l[512];
    if (!f) return;
    while (fgets(l, sizeof l, f))
        if (!strncmp(l, "# mem 4", 7)) boot_res_mem_size = 0x00400000u;
    fclose(f);
}
static void load_script(const char *p)
{
    FILE *f = fopen(p, "r");
    if (!f) { fprintf(stderr, "run: cannot open script %s\n", p); exit(2); }
    if (sess_is(p)) { fclose(f); g_sess = 1; sess_load(p, 0); return; }
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *h = strchr(line, '#'); if (h) *h = 0;
        unsigned fl, bt; int x = 0, y = 0; unsigned hold = 0; int pad = 0;
        int k = sscanf(line, "%u %x %d %d %u %d", &fl, &bt, &x, &y, &hold, &pad);
        if (k < 2) continue;
        if (g_nsteps >= 4096) break;
        g_steps[g_nsteps++] = (Step){ fl, (u16)bt, (s8)x, (s8)y, k >= 5 ? hold : 0, k >= 6 ? (pad & 15) : 0 };   /* pads 0..3, and the seat pads 4..15 of the online version */
    }
    fclose(f);
}

/* --unlock-all: the game-loop hook chain (sbs_frame first when the --sbs-* flags installed it) */
static void (*g_ua_prev_frame)(void);
static void ua_frame(void)
{
    if (g_ua_prev_frame) g_ua_prev_frame();
    gcb_ua_frame();
}

#ifdef GC_NATIVE
/* The runner's address view of the running native state (it is a test tool: scripts, RUN_WATCH, the reports read the game's words by their
 * original addresses). Reads and writes go through the serializer's peek / poke of the native homes; the game runs unattached. */
static u32 rp_r32(u32 a) { return (a & 3) ? (u32)n64_peek_u32(a & ~3u) << (8 * (a & 3)) | n64_peek_u32((a & ~3u) + 4) >> (32 - 8 * (a & 3)) : n64_peek_u32(a); }
static u8 rp_r8(u32 a) { return (u8)(n64_peek_u32(a & ~3u) >> (24 - 8 * (a & 3))); }
static u16 rp_r16(u32 a) { return (u16)(rp_r8(a) << 8 | rp_r8(a + 1)); }
static void rp_w8(u32 a, u8 v)
{
    u32 w = n64_peek_u32(a & ~3u), sh = 24 - 8 * (a & 3);
    n64_poke_u32(a & ~3u, (w & ~(0xFFu << sh)) | (u32)v << sh);
}
static void rp_w16(u32 a, u16 v) { rp_w8(a, (u8)(v >> 8)); rp_w8(a + 1, (u8)v); }
static void rp_w32(u32 a, u32 v) { if (a & 3) { rp_w16(a, (u16)(v >> 16)); rp_w16(a + 2, (u16)v); } else n64_poke_u32(a, v); }
static void rp_read(u32 a, void *dst, u32 n) { for (u32 i = 0; i < n; i++) ((u8 *)dst)[i] = rp_r8(a + i); }
static void rp_write(u32 a, const void *src, u32 n) { for (u32 i = 0; i < n; i++) rp_w8(a + i, ((const u8 *)src)[i]); }
static void rp_zero(u32 a, u32 n) { for (u32 i = 0; i < n; i++) rp_w8(a + i, 0); }
static void rp_copy(u32 d, u32 s, u32 n) { for (u32 i = 0; i < n; i++) rp_w8(d + i, rp_r8(s + i)); }
static const GcMemOps run_peek_ops = { rp_r8, rp_r16, rp_r32, rp_w8, rp_w16, rp_w32, rp_read, rp_write, rp_zero, rp_copy };

/* --overrun-log FILE: one line per distinct (array, index, source line) of an index past a native array (overrun.h), with the root that holds
 * the array's element 0 and the field: "OVERRUN field=.. array=NAME origin=0x.. index=.. line=..". The 16-seat check compares the set of a
 * session against the same session's set on the original's table sizes. */
static FILE *g_overrun_log;
static void overrun_note(const void *first, u32 origin, u32 index, unsigned line)
{
    enum { SEEN = 4096 };
    static struct { u32 origin, index, line; } seen[SEEN];
    static int nseen;
    const char *name = "?";
    Dl_info info;
    for (int k = 0; k < nseen; k++)
        if (seen[k].origin == origin && seen[k].index == index && seen[k].line == line) return;
    if (nseen < SEEN) { seen[nseen].origin = origin; seen[nseen].index = index; seen[nseen].line = line; nseen++; }
    if (dladdr(first, &info) && info.dli_sname) name = info.dli_sname;   /* the global that holds the array (a member array: its record's global) */
    fprintf(g_overrun_log, "OVERRUN field=%u array=%s origin=0x%08X index=%u line=%u\n", g_field_now, name, origin, index, line);
    fflush(g_overrun_log);
}
#endif

int main(int argc, char **argv)
{
    BootConfig cfg; memset(&cfg, 0, sizeof cfg);
    const char *online_lobby = NULL, *online_name = NULL;
    cfg.resources = getenv("RUSH_RESOURCES");
    const char *report = NULL;
    const char *list_ports = NULL;
    int sbs_k;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--resources") && i + 1 < argc) cfg.resources = argv[++i];
        else if (!strcmp(argv[i], "--fields") && i + 1 < argc) g_fields = (u32)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--script") && i + 1 < argc) { script_mem(argv[i + 1]); load_script(argv[++i]); }
        else if (!strcmp(argv[i], "--mem") && i + 1 < argc) boot_res_mem_size = (u32)strtoul(argv[++i], 0, 0) << 20;   /* 4: no Expansion Pak */
        else if (!strcmp(argv[i], "--name") && i + 1 < argc) g_name = argv[++i];
        else if (!strcmp(argv[i], "--report") && i + 1 < argc) report = argv[++i];
        else if (!strcmp(argv[i], "--list-ports") && i + 1 < argc) list_ports = argv[++i];   /*  */
        else if (!strcmp(argv[i], "--trace")) g_trace = 1;
        else if (!strcmp(argv[i], "--verbose")) cfg.verbose = 1;
        else if (!strcmp(argv[i], "--stop-at-stub")) g_stop_at_stub = 1;
        else if (!strcmp(argv[i], "--dump-on-die") && i + 1 < argc) g_dump_on_die = argv[++i];
        else if (!strcmp(argv[i], "--other") && i + 1 < argc) load_other(argv[++i]);
        else if (!strcmp(argv[i], "--dump-at") && i + 2 < argc) { g_dump_at_field = (u32)strtoul(argv[++i], 0, 0); g_dump_at_file = argv[++i]; }
        else if (!strcmp(argv[i], "--poke-at") && i + 3 < argc && g_npokes < 32) {
            g_pokes[g_npokes].field = (u32)strtoul(argv[++i], 0, 0); g_pokes[g_npokes].addr = (u32)strtoul(argv[++i], 0, 16);
            snprintf(g_pokes[g_npokes].hex, sizeof g_pokes[g_npokes].hex, "%s", argv[++i]); g_npokes++;
        }
        else if (!strcmp(argv[i], "--seats") && i + 1 < argc) {   /* the 16-seat check (NEW, race_seats.h): CARS[:HUMANS[:LOCAL]] of a host's match */
            char *e = argv[++i];
            seat_match.cars = (s32)strtol(e, &e, 0);
            if (*e == ':') seat_match.humans = (s32)strtol(e + 1, &e, 0);
            if (*e == ':') seat_match.local = (s32)strtol(e + 1, &e, 0);
        }
        else if (!strcmp(argv[i], "--autopilot") && i + 1 < argc) seat_match.autopilot = (s32)strtol(argv[++i], 0, 0);   /* the last N humans' cars: the game's AI */
        else if (!strcmp(argv[i], "--seat-setups")) g_seat_setups = 1;   /* the remote seats' own cars and names (race_seats.h SeatSetup) */
        else if (!strcmp(argv[i], "--seat-car") && i + 1 < argc) {   /* SEAT:MODEL:PAINT, a remote seat's car with --seat-setups */
            int seat, model, paint;
            if (g_nseat_cars == SEAT_CARS_MAX || sscanf(argv[++i], "%d:%d:%d", &seat, &model, &paint) != 3 || model < 0 || model > 12 || paint < 0) {
                fprintf(stderr, "run: --seat-car SEAT:MODEL:PAINT (model 0-12)\n"); return 2;
            }
            g_seat_cars[g_nseat_cars][0] = seat; g_seat_cars[g_nseat_cars][1] = model; g_seat_cars[g_nseat_cars][2] = paint; g_nseat_cars++;
        }
        else if (!strcmp(argv[i], "--online")) boot_online_set(1);   /* the ONLINE screens (NEW, references/front-end-screens.md) */
        else if (!strcmp(argv[i], "--online-name") && i + 1 < argc) online_name = argv[++i];
        else if (!strcmp(argv[i], "--realtime-from") && i + 1 < argc) g_realtime_from = (u32)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--online-lobby") && i + 1 < argc) online_lobby = argv[++i];   /* the screens on a lobby (gcb_online.h) */
        else if (!strcmp(argv[i], "--unlock-all")) gcb_ua_on = 1;   /* "Unlock all" (NEW, references/unlocks-and-cheats.md) */
        else if (!strcmp(argv[i], "--dump-first") && i + 2 < argc) { g_dump_state = (u32)strtoul(argv[++i], 0, 16); g_dump_first = argv[++i]; }
        else if ((sbs_k = sbs_arg(argc, argv, i)) != 0) i += sbs_k;
        else if (!strcmp(argv[i], "--timeout") && i + 1 < argc) { g_timeout = (unsigned)strtoul(argv[++i], 0, 0); g_timeout_set = 1; }
        else if (!strcmp(argv[i], "--pak") && i + 1 < argc) {
            char *v = argv[++i]; int port = atoi(v) - 1; char *c = strchr(v, ':');
            if (port < 0 || port > 3 || !c) { fprintf(stderr, "run: --pak P:KIND[:FILE]\n"); return 2; }
            g_pak_kind0[port] = pak_kind_of(c + 1);
            char *c2 = strchr(c + 1, ':'); g_pak_file[port] = c2 ? c2 + 1 : NULL;
            g_pak_on = 1;
        }
        else if (!strcmp(argv[i], "--pak-env")) g_pak_env = 1;
        else if (!strcmp(argv[i], "--ram-hash") && i + 1 < argc) {
            if (!(g_ramhash = fopen(argv[++i], "w"))) { fprintf(stderr, "run: cannot write %s\n", argv[i]); return 2; }
            setvbuf(g_ramhash, NULL, _IOFBF, 1 << 16);
        }
#ifdef GC_NATIVE
        else if (!strcmp(argv[i], "--native-image")) g_native_img = 1;
        else if (!strcmp(argv[i], "--overrun-log") && i + 1 < argc) {
            if (!(g_overrun_log = fopen(argv[++i], "w"))) { fprintf(stderr, "run: cannot write %s\n", argv[i]); return 2; }
            overrun_note_hook = overrun_note;
        }
#endif
#ifdef GC_NATIVE
        else if (!strcmp(argv[i], "--frame-dump-at") && i + 2 < argc) {
            if (g_nframedumps == FRAMEDUMPS_MAX) { fprintf(stderr, "run: at most %d --frame-dump-at\n", FRAMEDUMPS_MAX); return 2; }
            g_framedump_fields[g_nframedumps] = (u32)strtoul(argv[++i], 0, 0); g_framedump_files[g_nframedumps++] = argv[++i];
        }
#endif
        else if (!strcmp(argv[i], "--ram-dump-at") && i + 2 < argc) { g_ramdump_field = (u32)strtoul(argv[++i], 0, 0); g_ramdump_prefix = argv[++i]; }
        else if (!strcmp(argv[i], "--pak-dump") && i + 2 < argc) { int port = atoi(argv[++i]) - 1; const char *fn = argv[++i]; if (port >= 0 && port < 4) g_pak_dump[port] = fn; }
        else { fprintf(stderr, "run: unknown argument %s\n", argv[i]); return 2; }
    }
    if (!cfg.resources) { fprintf(stderr, "run: --resources DIR (or $RUSH_RESOURCES) required\n"); return 2; }
    if (g_pak_env && !g_sess) { fprintf(stderr, "run: --pak-env needs a session script (before it: --pak-env --script FILE)\n"); return 2; }
    if (g_pak_on) {
        for (int p = 0; p < 4; p++) if (g_pak_kind0[p] != BOOT_PAK_NONE) {
            boot_pak_insert(p, g_pak_kind0[p], g_pak_kind0[p] == BOOT_PAK_MEM ? g_pak_file[p] : NULL);
            out("PAKSET field=0 port=%d kind=%s%s%s\n", p + 1, pak_kind_name(g_pak_kind0[p]), g_pak_file[p] ? " file=" : "", g_pak_file[p] ? g_pak_file[p] : "");
        }
        boot_pak_motor_hook = on_motor;
    }
    if (g_seat_setups) seat_setups_apply();
    if (report) g_rep = fopen(report, "w");
    cfg.hooks.retrace = on_retrace;
    cfg.hooks.pad = on_pad;
    cfg.hooks.sp_task = on_sp;
    if (audio_tap_open()) audio_set_sink(tap_sink, NULL);
    signal(SIGABRT, on_abort);
    signal(SIGALRM, on_timeout);
    if (!g_timeout_set) { const char *e = getenv("PLAYABLE_TIMEOUT"); g_timeout = e ? (unsigned)strtoul(e, 0, 0) : 600u; }
    if (g_rep) g_rep_fd = fileno(g_rep);
    if (g_timeout) run_alarm(g_timeout);   /* 0: no limit */
    {   /* the gfx-task busy-waits of ported code outside game_loop (race load
         * 0x800A5BB8, SELECT TRACK leave 0x8038B940) hand hardware time on
         * through the boot kernel, as gcb.c does for the app */
        extern void (*race_load_spin_hook)(void);
        race_load_spin_hook = boot_os_spin;
    }
#ifdef GC_NATIVE
    gc_mem_ops = &run_peek_ops;   /* the runner's reads by address (scripts, RUN_WATCH, reports) read the native state by address
                                   * (n64_peek_u32 / n64_poke_u32); the game itself runs unattached */
    if (g_dump_first || g_dump_at_file) g_native_img = 1;   /* the dumps are the composed image (dump_image) */
    if (g_native_img) kernel_image_init();   /* the image's shipped data sections: the loads from power-on on (kernel_image.c) */
#endif
    sbs_start();
    if (gcb_ua_on) {   /* after sbs_start (which may install its own game-loop hook): chain it */
        g_ua_prev_frame = boot_game_loop_hook;
        boot_game_loop_hook = ua_frame;
    }
    if (online_lobby && gcb_online_use_lobby(online_lobby, online_name) != 0) return 2;
    int rc = boot_run(&cfg);
    if (rc != 0) { fprintf(stderr, "run: boot failed (%d)\n", rc); return 1; }
    if (list_ports) {   /* shipped-port audit: production dispatches nothing by ROM address (the library has no call registry): header only */
        FILE *lf = fopen(list_ports, "w");
        if (!lf) { fprintf(stderr, "run: cannot write %s\n", list_ports); return 1; }
        fprintf(lf, "# the ROM addresses production dispatches to C code: none (the game library has no call registry; game code calls its functions directly)\n");
        fprintf(lf, "addr\timage\tname\torigin\ttier\tsource\tshadows\n");
        fclose(lf);
        out("LISTPORTS %s rows=%d file=%s\n", g_name, 0, list_ports);
    }
    if (g_first_own_field == 0xFFFFFFFFu) g_frames_at_own = pp_ld_u32(0x80142AFCu);
    out("PLAYABLE %s first_own_stub_field=%d first_own_stub=0x%08X frames_before=%u\n", g_name,
        g_first_own_field == 0xFFFFFFFFu ? -1 : (int)g_first_own_field, g_first_own_addr, g_frames_at_own);
    if (seat_match.cars > 0) seats_report(boot_os_field());
    out("SUMMARY %s fields=%u frames=%u first_stub_field=%s%d stubs=%d swaps=%u gfx=%u audio=%u ai=%u si=%u pi=%u res=%u inflates=%u threads=%d state=0x%08X game_mode=%d players=%d\n",
        g_name, boot_os_field(), pp_ld_u32(0x80142AFCu),
        g_first_stub_field == 0xFFFFFFFFu ? "none:" : "", g_first_stub_field == 0xFFFFFFFFu ? -1 : (int)g_first_stub_field,
        g_nstubs_seen, boot_stats.swaps, boot_stats.gfx_tasks, boot_stats.audio_tasks, boot_stats.ai_events, boot_stats.si_reads,
        boot_stats.pi_dmas, boot_stats.res_loads, boot_stats.inflates, boot_os_thread_count(),
        pp_ld_u32(0x801174B4u), pp_ld_s32(0x8014A110u), pp_ld_s16(0x8014A108u));
    if (cfg.verbose || g_trace) boot_os_dump(stdout);
    if (g_pak_on)
        for (int p = 0; p < 4; p++) {
            unsigned long r = 0, w = 0; boot_pak_counts(p, &r, &w);
            if (boot_pak_kind(p) == BOOT_PAK_NONE && !r && !w) continue;
            out("PAK %s port=%d kind=%s reads=%lu writes=%lu motor_on=%lu\n", g_name, p + 1, pak_kind_name(boot_pak_kind(p)), r, w, g_motor_on[p]);
            const u8 *img = boot_pak_image(p);
            if (img && g_pak_dump[p]) { FILE *f = fopen(g_pak_dump[p], "wb"); if (f) { fwrite(img, 1, 0x8000, f); fclose(f); } }
        }
    if (gcb_ua_on) out("UNLOCKALL %s applied=%ld recomputes=%ld\n", g_name, gcb_ua_applied, gcb_ua_recomputes);
    sbs_finish();
#ifdef GC_NATIVE
    if (g_native_img) out("NATIVE-IMAGE %s fields=%u mismatches=%u bad_bytes=%llu first_field=%u first_addr=0x%08X ptr_fields=%llu members=%llu tokens=%llu null=%llu\n", g_name, g_nat_fields, g_nat_mismatch,
                          (unsigned long long)g_nat_bytes_bad, g_nat_first_field, g_nat_first_addr, (unsigned long long)g_nat_ptr_fields, (unsigned long long)g_nat_ptr_members,
                          (unsigned long long)g_nat_ptr_tokens, (unsigned long long)g_nat_ptr_null);
    if (g_native_img) out("NATIVE-KERNEL %s unknown_threads=%u unknown_queues=%u unplaced_pointers=%u\n", g_name, k_unknown_threads, k_unknown_queues, k_unplaced);
#endif
    if (g_ramhash) fclose(g_ramhash);
    if (g_rep) fclose(g_rep);
    fflush(stdout);
    RUN_EXIT(0);   /* the N64 threads are parked host threads: do not unwind them */
}
