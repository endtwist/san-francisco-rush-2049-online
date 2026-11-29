/*
 * core — ROM image, resources folder, cartridge log and stub counters of the host layer.
 *
 * Implements the API in core.h: the fatal exit, the GC_STUB hit counters, the ROM image of
 * the development tools and its byte accessors, the resources folder (manifest open, lookup
 * of entries by ROM address or name, reads) with the cartridge read log, and the test
 * check helpers. The image of the console's memory the tools use is core/test/rdram_mirror.c.
 *
 * ROM: none (C helper)
 */
#include "core.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#if defined(__APPLE__) || defined(__GLIBC__)
#include <execinfo.h>
#define GC_HAVE_BACKTRACE 1
#endif

int gc_test_failures = 0;
int gc_test_checks = 0;

void gc_fatal(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("gamecore FATAL: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
#ifdef GC_HAVE_BACKTRACE
    if (getenv("GC_FATAL_BT")) { void* bt[40]; int n = backtrace(bt, 40); backtrace_symbols_fd(bt, n, 2); }   /* development: where the fatal came from */
#endif
    abort();
}

void gc_stub_note(const char* file, int line, const char* why)
{
    fprintf(stderr, "STUB: %s:%d %s\n", file, line, why);
}

/* GC_STUB sites: cumulative per process */
static GcStubSite* s_stub_head;
static GcStubSite** s_stub_tail = &s_stub_head;
void gc_stub_hit(GcStubSite* site, const char* file, int line, const char* why)
{
    if (site->count++ == 0) {
        site->file = file; site->line = line; site->why = why; site->mark = 0; site->next = NULL;
        *s_stub_tail = site; s_stub_tail = &site->next;
        gc_stub_note(file, line, why);
    }
}
const GcStubSite* gc_stub_sites(void) { return s_stub_head; }
long gc_stub_total(void)
{
    long t = 0;
    for (const GcStubSite* s = s_stub_head; s; s = s->next) t += s->count;
    return t;
}
void gc_stub_frame_mark(void)
{
    for (GcStubSite* s = s_stub_head; s; s = s->next) s->mark = s->count;
}
long gc_stub_frame_total(void)
{
    long t = 0;
    for (const GcStubSite* s = s_stub_head; s; s = s->next) t += s->count - s->mark;
    return t;
}

/* ---- files ------------------------------------------------------------- */
int gc_file_exists(const char* path)
{
    FILE* f = path ? fopen(path, "rb") : NULL;
    if (!f) return 0;
    fclose(f);
    return 1;
}

static long file_size(FILE* f)
{
    if (fseek(f, 0, SEEK_END) != 0) return -1;
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    return n;
}

/* ---- ROM image ---------------------------------------------------------- */
static u8* s_rom = NULL;
static u32 s_rom_size = 0;

static long s_rom_reads;
long gc_rom_image_reads(void) { return s_rom_reads; }

int gc_rom_load(const char* path)
{
    if (!path) path = getenv("GC_ROM");
    if (!path) path = GC_ROM_DEFAULT_PATH;
    gc_cart_log("ROM-OPEN", 0, 0, 0, path);       /* every attempt (the no-ROM gate) */
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    gc_cart_log("ROM-LOAD", 0, 0, 0, path);
    long n = file_size(f);
    if (n <= 0 || n > 0x4000000) { fclose(f); return -1; }
    u8* buf = (u8*)malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(buf); return -1; }
    fclose(f);
    /* .z64 magic 80 37 12 40 (big-endian). Refuse byte-swapped images. */
    if (!(buf[0] == 0x80 && buf[1] == 0x37 && buf[2] == 0x12 && buf[3] == 0x40)) {
        fprintf(stderr, "gamecore: %s is not a big-endian .z64\n", path);
        free(buf);
        return -1;
    }
    free(s_rom);
    s_rom = buf;
    s_rom_size = (u32)n;
    return 0;
}

/* every hand-out of the image counts as a ROM-image read */
const u8* gc_rom_data(void) { if (s_rom) s_rom_reads++; return s_rom; }
u32 gc_rom_size(void) { return s_rom_size; }

static const u8* rom_at(u32 off, u32 len)
{
    if (!s_rom) gc_fatal("ROM read 0x%X before gc_rom_load()", off);
    s_rom_reads++;
    if (off > s_rom_size || len > s_rom_size - off)
        gc_fatal("ROM read out of range: 0x%X+0x%X", off, len);
    return s_rom + off;
}
u32 gc_rom_r32(u32 o) { return gc_be32(rom_at(o, 4)); }

/* ---- 6. resources folder: manifest, cartridge log ------------------------ */
/* Contract in core.h sec. 6. */
#define GC_RES_MAX 1024
static GcResEntry s_res[GC_RES_MAX];
static int s_res_n = -1;               /* -1: no manifest open */
static char s_res_dir[1024];

static u32 res_hex(const char* t)
{
    if (!t || !*t || *t == '-') return 0;
    return (u32)strtoul(t, NULL, 16);
}

int gc_res_open(const char* dir)
{
    if (!dir) return -1;
    if (s_res_n >= 0 && !strcmp(dir, s_res_dir)) return 0;
    char p[1200];
    snprintf(p, sizeof p, "%s/data/MANIFEST.txt", dir);
    FILE* f = fopen(p, "r");
    if (!f) return -1;
    char line[1024];
    if (!fgets(line, sizeof line, f) || strncmp(line, "# rush2049-resources v2", 23) != 0) {
        fclose(f);
        fprintf(stderr, "gamecore: %s is not a v2 resources manifest (a pre-references/rom-and-resources.md folder): "
                        "rerun python3 tools/standalone/extract.py %s\n", p, dir);
        return -2;
    }
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        char* col[10] = { 0 };
        int k = 0;
        char* c = line;
        while (k < 10) {
            col[k++] = c;
            char* t = strchr(c, '\t');
            if (!t) { char* nl = strchr(c, '\n'); if (nl) *nl = 0; break; }
            *t = 0; c = t + 1;
        }
        if (k < 10 || n >= GC_RES_MAX) continue;
        GcResEntry* e = &s_res[n];
        memset(e, 0, sizeof *e);
        snprintf(e->file, sizeof e->file, "%s", col[0]);
        e->id = col[1][0] == '-' ? -1 : atoi(col[1]);
        e->rom = res_hex(col[2]);
        snprintf(e->kind, sizeof e->kind, "%s", col[3]);
        e->size = res_hex(col[4]);
        e->vram = res_hex(col[6]);
        snprintf(e->image, sizeof e->image, "%s", col[7]);
        e->consumed = res_hex(col[9]);
        n++;
    }
    fclose(f);
    /* linear: raw resources, the segment and every section of a segment */
    for (int i = 0; i < n; i++) {
        GcResEntry* e = &s_res[i];
        if (!strcmp(e->kind, "raw") || !strcmp(e->kind, "segment")) { e->linear = 1; continue; }
        for (int j = 0; j < n; j++)
            if (!strcmp(s_res[j].kind, "segment") && !strcmp(s_res[j].image, e->image)) e->linear = 1;
    }
    s_res_n = n;
    snprintf(s_res_dir, sizeof s_res_dir, "%s", dir);
    return 0;
}

int gc_res_is_open(void) { return s_res_n >= 0; }
const char* gc_res_dir(void) { return s_res_n >= 0 ? s_res_dir : NULL; }
const GcResEntry* gc_res_entries(int* count) { if (count) *count = s_res_n < 0 ? 0 : s_res_n; return s_res; }

static int res_is_keyed(const char* k)
{
    return !strcmp(k, "raw") || !strcmp(k, "lzss") || !strcmp(k, "deflate") ||
           !strcmp(k, "image") || !strcmp(k, "segment");
}

const GcResEntry* gc_res_find(u32 rom, const char* kind)
{
    for (int i = 0; i < s_res_n; i++) {
        const GcResEntry* e = &s_res[i];
        if (e->rom != rom) continue;
        if (kind ? !strcmp(e->kind, kind) : res_is_keyed(e->kind)) return e;
    }
    return NULL;
}

const GcResEntry* gc_res_find_name(const char* image, const char* kind, int nth)
{
    for (int i = 0; i < s_res_n; i++) {
        const GcResEntry* e = &s_res[i];
        if (strcmp(e->image, image) || (kind && strcmp(e->kind, kind))) continue;
        if (nth-- == 0) return e;
    }
    return NULL;
}

static FILE* res_fopen(const GcResEntry* e)
{
    if (!e || s_res_n < 0 || e->file[0] == '-') return NULL;
    char p[1300];
    snprintf(p, sizeof p, "%s/data/%s", s_res_dir, e->file);
    return fopen(p, "rb");
}

long gc_res_file_size(const GcResEntry* e)
{
    FILE* f = res_fopen(e);
    if (!f) return -1;
    long n = file_size(f);
    fclose(f);
    return n;
}

long gc_res_read(const GcResEntry* e, u32 off, void* dst, u32 len)
{
    FILE* f = res_fopen(e);
    if (!f) return -1;
    long sz = file_size(f);
    if (len == 0) len = sz > off ? (u32)(sz - off) : 0;
    if (off + (long)len > sz || fseek(f, off, SEEK_SET) != 0 ||
        fread(dst, 1, len, f) != len) { fclose(f); return -1; }
    fclose(f);
    return len;
}

int gc_res_cart_read(u32 rom, void* dst, u32 len)
{
    u8* out = (u8*)dst;
    while (len) {
        const GcResEntry* hit = NULL;
        for (int i = 0; i < s_res_n; i++) {
            const GcResEntry* e = &s_res[i];
            if (!e->linear || !e->size || !strcmp(e->kind, "segment") || !strcmp(e->kind, "bss")) continue;   /* raw, ipl3, text, ucode */
            if (rom >= e->rom && rom - e->rom < e->size) { hit = e; break; }
        }
        if (!hit) return -1;
        if (hit->file[0] == '-') return -3;          /* text / ucode: code is not shipped */
        u32 within = rom - hit->rom, n = hit->size - within;
        if (n > len) n = len;
        if (gc_res_read(hit, within, out, n) != n) return -1;
        out += n; rom += n; len -= n;
    }
    return 0;
}

/* -- cartridge access log -- */
static FILE* s_cart_log;
static int s_cart_log_state;           /* 0 unknown, 1 on, -1 off */
static const char* s_cart_who;
static long s_cart_n;
void gc_cart_ctx(const char* who) { s_cart_who = who; }
void gc_cart_log_close(void)
{
    if (s_cart_log) {
        fprintf(s_cart_log, "# summary accesses=%ld rom_image_reads=%ld\n", s_cart_n, s_rom_reads);
        fclose(s_cart_log);
        s_cart_log = NULL;
    }
}
int gc_cart_log_on(void)
{
    if (s_cart_log_state == 0) {
        const char* p = getenv("RUSH_CARTLOG");
        s_cart_log = p && *p ? fopen(p, "a") : NULL;
        s_cart_log_state = s_cart_log ? 1 : -1;
        if (s_cart_log) {
            setvbuf(s_cart_log, NULL, _IOLBF, 0);
            fprintf(s_cart_log, "# pid %d kind rom len dst served_by who\n", getpid());
            atexit(gc_cart_log_close);
        }
    }
    return s_cart_log_state > 0;
}
/* with the log off nothing is written: the reads of the view side (the sound driver's samples) leave no trace in the program's state */
void gc_cart_log(const char* kind, u32 rom, u32 len, u32 dst, const char* served)
{
    if (!gc_cart_log_on()) return;
    s_cart_n++;
    fprintf(s_cart_log, "%s\t0x%06X\t0x%X\t0x%08X\t%s\t%s\n", kind, rom, len, dst,
            served ? served : "-", s_cart_who ? s_cart_who : "-");
}

/* ---- test helpers ------------------------------------------------------- */
int gc_check_impl(int ok, const char* what, const char* file, int line)
{
    gc_test_checks++;
    if (!ok) {
        gc_test_failures++;
        fprintf(stderr, "  FAIL %s:%d %s\n", file, line, what);
    }
    return ok;
}

int gc_check_f32_impl(f32 got, f32 want, f32 tol, const char* what,
                      const char* file, int line)
{
    f32 d = got - want;
    if (d < 0) d = -d;
    int ok = d <= tol && got == got;
    gc_test_checks++;
    if (!ok) {
        gc_test_failures++;
        fprintf(stderr, "  FAIL %s:%d %s: got %.9g want %.9g (tol %.3g)\n",
                file, line, what, (double)got, (double)want, (double)tol);
    }
    return ok;
}

int gc_check_u32_impl(u32 got, u32 want, const char* what, const char* file, int line)
{
    gc_test_checks++;
    if (got != want) {
        gc_test_failures++;
        fprintf(stderr, "  FAIL %s:%d %s: got 0x%08X want 0x%08X\n", file, line, what, got, want);
        return 0;
    }
    return 1;
}

int gc_test_summary(const char* suite)
{
    if (gc_test_failures) {
        printf("FAIL %s: %d of %d checks failed\n", suite, gc_test_failures, gc_test_checks);
        return 1;
    }
    printf("PASS %s: %d checks\n", suite, gc_test_checks);
    return 0;
}
