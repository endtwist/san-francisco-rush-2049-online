/*
 * boot_res — the cartridge, as the single resources folder serves it.
 *
 * Every cartridge access of the booted game resolves through the manifest
 * <resources>/data/MANIFEST.txt (gc_res_* in core) to a named file. Power-on (the IPL3 copy of
 * the boot segment) loads the boot segment's data sections (code/boot/<name>.bin) into the
 * typed state they initialise (load_data_section). inflate_rom of a code image loads that
 * image's data sections (code/<image>/<name>.bin) the same way and clears its code ranges (code
 * is not shipped); of a resource (and the LZSS decoder) it loads the decoded res/NNN_<label>.bin. PI DMA
 * (osPiStartDma) and osPiReadIo read raw resources (for example the MusyX sample bank res/009)
 * and boot data sections. No ROM image is opened. A request the manifest does not serve is a
 * loud fatal naming the range.
 *
 * ROM: none (C helper)
 */
#include "boot.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native/res.h"
#include "native/data_section.h"

int boot_res_overlay;
u32 boot_res_overlay_rom;
void (*boot_res_code_loaded_hook)(void);   /* HOST (boot.h): NULL in the game */

/* the overlay ROM offsets of the boot data: the front-end overlay (gViewportOffsetXExtra[5].word0) and the battle-HUD overlay (gViewportOffsetXExtra[5].word1) */
#define OVERLAY_A_ROM   (gViewportOffsetXExtra[5].word0)
#define OVERLAY_B_ROM   (gViewportOffsetXExtra[5].word1)

/* the access log's "who": the current N64 thread (static buffer: one game thread runs at a time) */
const char *(*boot_res_thread_name)(void);   /* set by boot_run (boot_os.c) */
static const char *who(void)
{
    static char buf[160];
    const char *t = boot_res_thread_name ? boot_res_thread_name() : NULL;
    snprintf(buf, sizeof buf, "%s", t ? t : "-");
    return buf;
}
static void ctx(void) { if (gc_cart_log_on()) gc_cart_ctx(who()); }   /* the thread's name only for the log */

int boot_res_open(const char *dir)
{
    int rc = gc_res_open(dir ? dir : ".");
    if (rc == -1) {
        fprintf(stderr, "boot: %s/data/MANIFEST.txt missing — run python3 tools/standalone/extract.py %s\n", dir, dir);
        return -1;
    }
    if (rc != 0) return -1;
    if (!gc_res_find(0x1000u, "segment")) {
        fprintf(stderr, "boot: %s/data/MANIFEST.txt has no boot segment entry\n", dir);
        return -1;
    }
    return 0;
}

/* Cartridge bytes [off, off+n) of the entry into the game's block `at` (res_write). */
static int put_res(const GcResEntry *e, u32 off, void *at, u32 n)
{
    u8 *tmp = malloc(n ? n : 1);
    long got = gc_res_read(e, off, tmp, n);
    if (got == (long)n)
        res_write(at, tmp, n);
    free(tmp);
    return got == (long)n ? 0 : -1;
}

/* a code or data section's kind */
static int is_code(const GcResEntry *s) { return !strcmp(s->kind, "text") || !strcmp(s->kind, "ucode"); }
static int is_data(const GcResEntry *s) { return !strcmp(s->kind, "data") || !strcmp(s->kind, "ipl3"); }

/* load every section of `image` into the state it initialises: a data section's bytes into the typed roots it holds (load_data_section),
 * a code range cleared (clear_code_section: code is not shipped). Every image is loaded at its link address. */
static long load_sections(const char *image, const char *logkind)
{
    long total = 0;
    const GcResEntry *s;
    for (int k = 0; (s = gc_res_find_name(image, NULL, k)) != NULL; k++) {
        if (is_code(s)) {
            clear_code_section(s);
        } else if (is_data(s)) {
            u8 *bytes = malloc(s->size ? s->size : 1);
            if (gc_res_read(s, 0, bytes, s->size) != (long)s->size)
                gc_fatal("boot: resources file data/%s (%s data section, 0x%X bytes) missing or short", s->file, image, s->size);
            load_data_section(s, bytes, s->size);
            free(bytes);
            ctx();
            gc_cart_log(logkind, s->rom, s->size, s->vram, s->file);
            total += s->size;
        }
    }
    return total;
}

u32 boot_res_mem_size = 0x00800000u;        /* boot.h */

/* power-on: the IPL3 copies the boot segment and leaves the boot information words (values as every captured dump has them: osTvType 1 NTSC,
 * osRomBase 0xB0000000, osMemSize 8 MB with the Expansion Pak; osResetType 0 cold, osCicId / osVersion 0 as the emulator leaves them); the
 * console's memory is otherwise zero (emulator power-on), which the typed state is before anything is loaded. Served: the boot segment's data
 * sections. Not modelled: the code bytes, and the rest of the 1 MB copy past the segment, which the entry zeroes (boot bss) or the game image
 * overwrites before anything runs. */
int boot_res_power_on(void)
{
    const GcResEntry *seg = gc_res_find(0x1000u, "segment");
    roots_power_on();                      /* the console's memory at power-on: every root zero */
    load_sections(seg->image, "ipl3");
    /* the boot information words the IPL3 leaves: osTvType 1 (NTSC), osRomBase 0xB0000000, osMemSize 8 MB (4 MB for a console without the Expansion Pak:
     * boot_res_mem_size) */
    osTvType = 1;
    osRomBase = 0xB0000000u;
    osMemSize = boot_res_mem_size;
    return 0;
}

/* the code image whose compressed stream is at cartridge offset `rom`, NULL when `rom` is not a code image */
const GcResEntry *boot_res_code_image(u32 rom)
{
    return gc_res_find(rom, "image");
}

/* inflate_rom of a code image: its data sections into the state they initialise, code ranges cleared; returns the decoded image size (what the
 * ROM's inflate writes and returns). An overlay (ovl_a, the front-end; ovl_b, the battle HUD: the images linked at the overlay region) is the
 * overlay in force from here on. */
long boot_res_load_code(const GcResEntry *im)
{
    u32 rom = im->rom;
    load_sections(im->image, "inflate");
    if (!strncmp(im->image, "ovl", 3)) {
        boot_res_overlay_rom = rom;
        boot_res_overlay = rom == OVERLAY_A_ROM ? 1 : rom == OVERLAY_B_ROM ? 2 : 0;
    }
    boot_stats.inflates++;
    if (boot_res_code_loaded_hook != NULL)
        boot_res_code_loaded_hook();
    return im->size;
}

/* a decoded resource (raw / lzss / deflate) whose cartridge offset is rom */
static const GcResEntry *res_of(u32 rom)
{
    const GcResEntry *e = gc_res_find(rom, "deflate");
    if (!e) e = gc_res_find(rom, "lzss");
    if (!e) e = gc_res_find(rom, "raw");
    return e;
}

/* the manifest entry of the resource at `rom` and its decoded size, -1 when there is none or it is longer than a non-zero `maxlen` */
static long res_entry_size(u32 rom, u32 maxlen, const GcResEntry **entry)
{
    const GcResEntry *e = res_of(rom);
    if (!e) return -1;
    long sz = gc_res_file_size(e);
    if (sz < 0 || (maxlen && (u32)sz > maxlen)) return -1;
    *entry = e;
    return sz;
}

static void res_loaded(const GcResEntry *e, u32 rom, long sz, u32 at)
{
    ctx();
    gc_cart_log("res", rom, (u32)sz, at, e->file);
    boot_stats.res_loads++;
}

/* The decoded resource whose cartridge offset is `rom`, into the host buffer `dst` (NULL: only its size is returned); its size, or -1. */
long boot_res_load_by_rom(u32 rom, void *dst, u32 maxlen)
{
    const GcResEntry *e;
    long sz = res_entry_size(rom, maxlen, &e);
    if (sz < 0) return -1;
    if (dst && gc_res_read(e, 0, dst, (u32)sz) != sz) return -1;
    res_loaded(e, rom, sz, 0);
    return sz;
}

/* the core's name for the cartridge read (game/core/os_shim.c defines it for the programs that link the host core's kernel) */
__attribute__((weak)) int gc_pi_read(u32 romOff, void *dst, u32 size) { return boot_res_pi_read(romOff, dst, size); }

/* The same into the game's memory block that `dst` names (NULL: only the size). */
long boot_res_load_by_rom_n64(u32 rom, void *dst, u32 maxlen)
{
    const GcResEntry *e;
    long sz = res_entry_size(rom, maxlen, &e);
    if (sz < 0) return -1;
    if (dst && put_res(e, 0, dst, (u32)sz) != 0) return -1;
    res_loaded(e, rom, sz, dst ? n64_res_log_addr(dst) : 0);
    return sz;
}

/* compressed bytes the ROM's decoder reads for the resource at `rom`
 * (manifest column "consumed"), -1 if unknown */
long boot_res_consumed(u32 rom)
{
    const GcResEntry *e = res_of(rom);
    return e && e->consumed ? (long)e->consumed : -1;
}

static int pi_read_logged(u32 rom, void *buf, u32 len, u32 at)
{
    int rc;
    ctx();
    rc = gc_res_cart_read(rom, buf, len);
    gc_cart_log(rc == 0 ? "pi" : rc == -3 ? "pi-CODE" : "pi-MISSING", rom, len, at, rc == 0 ? "manifest" : "-");
    return rc;
}

/* raw cartridge bytes [rom, rom+len) into the host buffer `dst`: 0 ok, -1 no manifest entry covers the range, -3 the range is code (not shipped) */
int boot_res_pi_read(u32 rom, void *dst, u32 len)
{
    return pi_read_logged(rom, dst, len, 0);
}

/* The same into the game's memory block `dst`: the bytes are read into a buffer and written into the block (res_write). */
int boot_res_pi_read_n64(u32 rom, void *dst, u32 len)
{
    u8 *bounce = malloc(len ? len : 1);
    int rc = pi_read_logged(rom, bounce, len, n64_res_log_addr(dst));
    if (rc == 0)
        res_write(dst, bounce, len);
    free(bounce);
    return rc;
}
