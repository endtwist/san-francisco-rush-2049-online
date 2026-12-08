/* Rush2049-Win/src/util.h — host helpers: resources folder, files, PNG, JSON, time.
 * Host code only (the Mac app's ResourceFolder.swift, RHLEImage, Foundation). */
#ifndef RUSH_UTIL_H
#define RUSH_UTIL_H
#include <stddef.h>
#include <stdint.h>

/* ---- the single resources folder (Rush2049-Mac/Resources/README.md) ----
 * First that has a textures/ subfolder: $RUSH_RESOURCES, <exe dir>/Resources,
 * <exe dir>/../../Rush2049-Mac/Resources (dev tree: Rush2049-Win/build/x.exe).
 * Forward slashes, no trailing slash. */
const char *res_dir(void);
/* "<res>/<sub>/<name>" into a static rotating buffer if the file exists, else NULL. */
const char *res_file(const char *sub, const char *name);
/* The optional texture pack (NEW, not original art): $RUSH_PACK (the web build: /pack unless set) when it names a folder with a
 * textures/ or models/ subfolder (tools/remaster/build_pack.sh), else NULL. Off by default; view only. */
const char *remaster_pack_dir(void);

/* whole file -> malloc'd buffer (NUL-terminated as a convenience); NULL on error */
unsigned char *read_file(const char *path, size_t *len);

/* RUSH_BACKGROUND=1 (on by default when RUSH_SHOT or RUSH_PERF_LOG is set; RUSH_BACKGROUND=0 turns it off): automated runs
 * open no audio device and show the window without activating it. */
int app_background(void);

/* seconds since an arbitrary start (monotonic, high resolution) */
double now_s(void);

/* ---- PNG (8-bit gray / gray+alpha / RGB / RGBA / palette, non-interlaced) ----
 * Decode to straight-alpha RGBA8 (malloc'd, w*h*4). Gray -> R=G=B=v, A=255.
 * png_load_gray: the first channel only (w*h bytes) — the ROM font sheets. */
unsigned char *png_load(const char *path, int *w, int *h);
unsigned char *png_decode(const unsigned char *data, size_t len, int *w, int *h);
unsigned char *png_load_gray(const char *path, int *w, int *h);
/* The same decode in strips of `strip_rows` RGBA8 rows (the last strip may be shorter), read and inflated from the file a piece at a
 * time: nothing larger than a strip is allocated (a 4032x1680 picture whole is 27 MB, which a fragmented heap may not have in one
 * piece). fn(ctx, w, h, y0, rows, rgba) gets every strip in order, top first; returning 0 stops. 1: the whole picture went to fn. */
typedef int (*PngStripFn)(void *ctx, int w, int h, int y0, int rows, const unsigned char *rgba);
int png_load_strips(const char *path, int strip_rows, PngStripFn fn, void *ctx);
/* RGBA8 (top row first) -> PNG file; 0 ok */
int png_write(const char *path, int w, int h, const unsigned char *rgba);

/* ---- JSON (DOM, read only) ---- */
typedef enum { JS_NULL, JS_BOOL, JS_NUM, JS_STR, JS_ARR, JS_OBJ } JsType;
typedef struct Js {
    JsType type;
    double num;            /* JS_NUM, JS_BOOL (0/1) */
    char *str;             /* JS_STR */
    char *key;             /* member name when inside an object */
    struct Js *kids;       /* JS_ARR / JS_OBJ: array of n children */
    int n;
} Js;
Js *json_parse(const char *text);           /* NULL on syntax error */
void json_free(Js *j);
const Js *json_get(const Js *obj, const char *key);   /* member or NULL */
double json_num(const Js *j, double dflt);  /* number value or dflt */

#endif
