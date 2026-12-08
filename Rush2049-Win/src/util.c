/* Rush2049-Win/src/util.c — host helpers (see util.h). Not game logic. */
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <zlib.h>
#include <SDL.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* ------------------------------------------------------------------ files */

unsigned char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return NULL; }
    unsigned char *b = (unsigned char *)malloc((size_t)n + 1);
    if (!b) { fclose(f); return NULL; }
    size_t got = fread(b, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) { free(b); return NULL; }
    b[n] = 0;
    if (len) *len = (size_t)n;
    return b;
}

#ifdef __EMSCRIPTEN__
/* a file that opens for reading */
static int is_file(const char *p)
{
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != NULL;
}
#endif

static int is_dir(const char *p)
{
#ifdef _WIN32
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
#else
    FILE *f = fopen(p, "r"); if (f) fclose(f); return f != NULL;
#endif
}

static int file_exists(const char *p)
{
#ifdef _WIN32
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
#else
    FILE *f = fopen(p, "rb"); if (f) fclose(f); return f != NULL;
#endif
}

static void slashes(char *s) { for (; *s; s++) if (*s == '\\') *s = '/'; }

/* collapse "a/b/../c" so the logged path is readable (Windows accepts either) */
static void normalize(char *s)
{
    slashes(s);
    char *r;
    while ((r = strstr(s, "/../")) != NULL) {
        char *q = r;
        while (q > s && q[-1] != '/') q--;
        if (q == s || (r - q == 2 && q[0] == '.' && q[1] == '.')) break;
        memmove(q, r + 4, strlen(r + 4) + 1);
    }
}

const char *res_dir(void)
{
    static char dir[1024];
    static int done;
    if (done) return dir;
    done = 1;
    char cand[4][1024];
    int n = 0;
    const char *e = getenv("RUSH_RESOURCES");
    if (e && *e) snprintf(cand[n++], sizeof cand[0], "%s", e);
    char *base = SDL_GetBasePath();   /* exe dir, trailing separator */
    if (base) {
        snprintf(cand[n++], sizeof cand[0], "%sResources", base);
        snprintf(cand[n++], sizeof cand[0], "%s../../Rush2049-Mac/Resources", base);
        snprintf(cand[n++], sizeof cand[0], "%s../Rush2049-Mac/Resources", base);
        SDL_free(base);
    }
    for (int i = 0; i < n; i++) {
        char t[1100];
        normalize(cand[i]);
        size_t L = strlen(cand[i]);
        while (L > 1 && cand[i][L - 1] == '/') cand[i][--L] = 0;
        snprintf(t, sizeof t, "%s/textures", cand[i]);
        if (is_dir(t)) { snprintf(dir, sizeof dir, "%s", cand[i]); return dir; }
    }
    fprintf(stderr, "[resources] no resources folder found (set RUSH_RESOURCES)\n");
    snprintf(dir, sizeof dir, "%s", n ? cand[n - 1] : "Resources");
    return dir;
}

/* dir (normalized, no trailing '/') when it holds a pack (a textures/ or models/ folder), else NULL */
static const char *pack_at(char *dir, size_t cap, const char *path, int quiet)
{
    snprintf(dir, cap, "%s", path);
    normalize(dir);
    size_t L = strlen(dir);
    while (L > 1 && dir[L - 1] == '/') dir[--L] = 0;
    char t[1100], m[1100];
    snprintf(t, sizeof t, "%s/textures", dir);
    snprintf(m, sizeof m, "%s/models", dir);
    if (!is_dir(t) && !is_dir(m)) {
        if (!quiet) fprintf(stderr, "[texture pack] %s has no textures/ or models/ folder; not used\n", dir);
        return NULL;
    }
    return dir;
}

/* The remaster pack: RUSH_PACK=<dir> (0 or empty: none); on the web, a pack the page installed at /pack; else the pack the resources
 * folder carries (<resources>/pack, the one this repository ships). */
const char *remaster_pack_dir(void)
{
    static char dir[1024];
    const char *e = getenv("RUSH_PACK");
    if (e) return *e && strcmp(e, "0") != 0 ? pack_at(dir, sizeof dir, e, 0) : NULL;
#ifdef __EMSCRIPTEN__
    /* the web page writes a chosen pack to /pack (web/shell/shell.js) and sets no variable for it: the environment lives in the
     * instance's memory, which an online match hashes, so it must be the same on every peer, with or without a pack */
    if (is_file("/pack/off")) return NULL;   /* the page's RUSH_PACK=0: no pack, the shipped one neither */
    if (pack_at(dir, sizeof dir, "/pack", 1)) return dir;
#endif
    char shipped[1100];
    snprintf(shipped, sizeof shipped, "%s/pack", res_dir());
    return pack_at(dir, sizeof dir, shipped, 1);
}

const char *res_file(const char *sub, const char *name)
{
    static char ring[8][1200];
    static int k;
    char *b = ring[k++ & 7];
    snprintf(b, sizeof ring[0], "%s/%s/%s", res_dir(), sub, name);
    return file_exists(b) ? b : NULL;
}

int app_background(void)
{
    const char *b = getenv("RUSH_BACKGROUND");
    if (b && *b) return b[0] == '1';
    return getenv("RUSH_SHOT") != NULL || getenv("RUSH_PERF_LOG") != NULL;
}

double now_s(void)
{
    static Uint64 f;
    if (!f) f = SDL_GetPerformanceFrequency();
    return (double)SDL_GetPerformanceCounter() / (double)f;
}

/* -------------------------------------------------------------------- PNG */

static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
}

unsigned char *png_decode(const unsigned char *d, size_t len, int *ow, int *oh)
{
    static const unsigned char sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    if (len < 33 || memcmp(d, sig, 8)) return NULL;
    uint32_t w = 0, h = 0;
    int bd = 0, ct = 0, il = 0;
    unsigned char pal[256 * 4];
    memset(pal, 255, sizeof pal);
    unsigned char *idat = NULL;
    size_t ni = 0, ci = 0;
    size_t p = 8;
    while (p + 12 <= len) {
        uint32_t n = be32(d + p);
        const unsigned char *t = d + p + 4, *c = d + p + 8;
        if (p + 12 + n > len) break;
        if (!memcmp(t, "IHDR", 4) && n >= 13) {
            w = be32(c); h = be32(c + 4); bd = c[8]; ct = c[9]; il = c[12];
        } else if (!memcmp(t, "PLTE", 4)) {
            for (uint32_t i = 0; i < n / 3 && i < 256; i++) { pal[4 * i] = c[3 * i]; pal[4 * i + 1] = c[3 * i + 1]; pal[4 * i + 2] = c[3 * i + 2]; }
        } else if (!memcmp(t, "tRNS", 4) && ct == 3) {
            for (uint32_t i = 0; i < n && i < 256; i++) pal[4 * i + 3] = c[i];
        } else if (!memcmp(t, "IDAT", 4)) {
            if (ni + n > ci) { ci = (ni + n) * 2; unsigned char *q = (unsigned char *)realloc(idat, ci); if (!q) { free(idat); return NULL; } idat = q; }
            memcpy(idat + ni, c, n); ni += n;
        } else if (!memcmp(t, "IEND", 4)) break;
        p += 12 + n;
    }
    int chans = ct == 0 ? 1 : ct == 2 ? 3 : ct == 3 ? 1 : ct == 4 ? 2 : ct == 6 ? 4 : 0;
    if (!w || !h || bd != 8 || !chans || il != 0 || !idat) {
        if (w && (bd != 8 || il)) fprintf(stderr, "[png] unsupported PNG (bit depth %d, colour type %d, interlace %d)\n", bd, ct, il);
        free(idat);
        return NULL;
    }
    size_t stride = (size_t)w * chans, rawn = (stride + 1) * h;
    unsigned char *raw = (unsigned char *)malloc(rawn);
    uLongf got = (uLongf)rawn;
    if (!raw || uncompress(raw, &got, idat, (uLong)ni) != Z_OK || got != rawn) { free(raw); free(idat); return NULL; }
    free(idat);
    unsigned char *prev = NULL;
    for (uint32_t y = 0; y < h; y++) {
        unsigned char *row = raw + y * (stride + 1);
        int f = row[0];
        unsigned char *cur = row + 1;
        for (size_t x = 0; x < stride; x++) {
            int a = x >= (size_t)chans ? cur[x - chans] : 0;
            int b = prev ? prev[x] : 0;
            int cc = (prev && x >= (size_t)chans) ? prev[x - chans] : 0;
            switch (f) {
            case 1: cur[x] = (unsigned char)(cur[x] + a); break;
            case 2: cur[x] = (unsigned char)(cur[x] + b); break;
            case 3: cur[x] = (unsigned char)(cur[x] + ((a + b) >> 1)); break;
            case 4: cur[x] = (unsigned char)(cur[x] + paeth(a, b, cc)); break;
            default: break;
            }
        }
        prev = cur;
    }
    unsigned char *out = (unsigned char *)malloc((size_t)w * h * 4);
    if (!out) { free(raw); return NULL; }
    for (uint32_t y = 0; y < h; y++) {
        const unsigned char *s = raw + y * (stride + 1) + 1;
        unsigned char *o = out + (size_t)y * w * 4;
        for (uint32_t x = 0; x < w; x++, o += 4) {
            switch (ct) {
            case 0: o[0] = o[1] = o[2] = s[x]; o[3] = 255; break;
            case 4: o[0] = o[1] = o[2] = s[2 * x]; o[3] = s[2 * x + 1]; break;
            case 2: o[0] = s[3 * x]; o[1] = s[3 * x + 1]; o[2] = s[3 * x + 2]; o[3] = 255; break;
            case 3: memcpy(o, pal + 4 * s[x], 4); break;
            default: memcpy(o, s + 4 * x, 4); break;
            }
        }
    }
    free(raw);
    *ow = (int)w; *oh = (int)h;
    return out;
}

unsigned char *png_load(const char *path, int *w, int *h)
{
    size_t n;
    unsigned char *d = read_file(path, &n);
    if (!d) return NULL;
    unsigned char *px = png_decode(d, n, w, h);
    free(d);
    return px;
}

/* one decoded row (filter byte stripped, unfiltered against `prev`, or none for the first) -> RGBA8 */
static void png_row_rgba(int ct, const unsigned char *pal, const unsigned char *s, uint32_t w, unsigned char *o)
{
    for (uint32_t x = 0; x < w; x++, o += 4) {
        switch (ct) {
        case 0: o[0] = o[1] = o[2] = s[x]; o[3] = 255; break;
        case 4: o[0] = o[1] = o[2] = s[2 * x]; o[3] = s[2 * x + 1]; break;
        case 2: o[0] = s[3 * x]; o[1] = s[3 * x + 1]; o[2] = s[3 * x + 2]; o[3] = 255; break;
        case 3: memcpy(o, pal + 4 * s[x], 4); break;
        default: memcpy(o, s + 4 * x, 4); break;
        }
    }
}

static void png_unfilter(unsigned char *cur, const unsigned char *prev, size_t stride, int chans, int f)
{
    for (size_t x = 0; x < stride; x++) {
        int a = x >= (size_t)chans ? cur[x - chans] : 0;
        int b = prev ? prev[x] : 0;
        int cc = (prev && x >= (size_t)chans) ? prev[x - chans] : 0;
        switch (f) {
        case 1: cur[x] = (unsigned char)(cur[x] + a); break;
        case 2: cur[x] = (unsigned char)(cur[x] + b); break;
        case 3: cur[x] = (unsigned char)(cur[x] + ((a + b) >> 1)); break;
        case 4: cur[x] = (unsigned char)(cur[x] + paeth(a, b, cc)); break;
        default: break;
        }
    }
}

int png_load_strips(const char *path, int strip_rows, PngStripFn fn, void *ctx)
{
    static const unsigned char sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    enum { PIECE = 64 * 1024 };
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    unsigned char head[8];
    if (fread(head, 1, 8, f) != 8 || memcmp(head, sig, 8)) { fclose(f); return 0; }
    if (strip_rows < 1) strip_rows = 1;
    uint32_t w = 0, h = 0, y = 0;
    int bd = 0, ct = 0, il = 0, chans = 0, ok = 0, started = 0, stop = 0;
    unsigned char pal[256 * 4];
    memset(pal, 255, sizeof pal);
    size_t stride = 0, have = 0;   /* have: bytes of the current row (filter byte first) inflated so far */
    unsigned char *in = NULL, *rowa = NULL, *rowb = NULL, *strip = NULL;
    z_stream z;
    memset(&z, 0, sizeof z);
    while (!stop && fread(head, 1, 8, f) == 8) {
        uint32_t n = be32(head);
        const unsigned char *t = head + 4;
        if (!memcmp(t, "IHDR", 4) && n >= 13) {
            unsigned char c[13];
            if (fread(c, 1, 13, f) != 13) break;
            w = be32(c); h = be32(c + 4); bd = c[8]; ct = c[9]; il = c[12];
            if (fseek(f, (long)(n - 13 + 4), SEEK_CUR)) break;
        } else if ((!memcmp(t, "PLTE", 4) || !memcmp(t, "tRNS", 4)) && n <= 1024) {
            unsigned char c[1024];
            if (fread(c, 1, n, f) != n) break;
            if (t[0] == 'P') for (uint32_t i = 0; i < n / 3 && i < 256; i++) memcpy(pal + 4 * i, c + 3 * i, 3);
            else if (ct == 3) for (uint32_t i = 0; i < n && i < 256; i++) pal[4 * i + 3] = c[i];
            if (fseek(f, 4, SEEK_CUR)) break;
        } else if (!memcmp(t, "IDAT", 4)) {
            if (!started) {
                chans = ct == 0 ? 1 : ct == 2 ? 3 : ct == 3 ? 1 : ct == 4 ? 2 : ct == 6 ? 4 : 0;
                if (!w || !h || bd != 8 || !chans || il != 0) {
                    if (w && (bd != 8 || il)) fprintf(stderr, "[png] unsupported PNG (bit depth %d, colour type %d, interlace %d)\n", bd, ct, il);
                    break;
                }
                stride = (size_t)w * chans;
                in = (unsigned char *)malloc(PIECE);
                rowa = (unsigned char *)malloc(stride + 1);
                rowb = (unsigned char *)malloc(stride + 1);
                strip = (unsigned char *)malloc((size_t)w * 4 * (size_t)strip_rows);
                if (!in || !rowa || !rowb || !strip || inflateInit(&z) != Z_OK) break;
                started = 1;
            }
            uint32_t left = n;
            while (left && !stop) {
                uInt piece = left < PIECE ? left : PIECE;
                if (fread(in, 1, piece, f) != piece) { stop = 1; break; }
                left -= piece;
                z.next_in = in;
                z.avail_in = piece;
                int pending = 0;   /* the last inflate filled the row: zlib may hold more output with no input left */
                while ((z.avail_in || pending) && y < h) {
                    z.next_out = rowa + have;
                    z.avail_out = (uInt)(stride + 1 - have);
                    int r = inflate(&z, Z_NO_FLUSH);
                    if (r == Z_BUF_ERROR && !z.avail_in) break;   /* no progress: wants the next piece */
                    if (r != Z_OK && r != Z_STREAM_END) { stop = 1; break; }
                    pending = z.avail_out == 0;
                    have = stride + 1 - z.avail_out;
                    if (have < stride + 1) { if (r == Z_STREAM_END) break; continue; }
                    png_unfilter(rowa + 1, y ? rowb + 1 : NULL, stride, chans, rowa[0]);
                    int in_strip = (int)(y % (uint32_t)strip_rows);
                    png_row_rgba(ct, pal, rowa + 1, w, strip + (size_t)in_strip * w * 4);
                    y++;
                    if (in_strip == strip_rows - 1 || y == h) {
                        if (!fn(ctx, (int)w, (int)h, (int)(y - 1 - in_strip), in_strip + 1, strip)) { stop = 1; break; }
                    }
                    unsigned char *sw = rowa; rowa = rowb; rowb = sw;
                    have = 0;
                }
            }
            if (!stop && fseek(f, 4, SEEK_CUR)) break;
            if (y == h) { ok = 1; break; }
        } else if (!memcmp(t, "IEND", 4)) break;
        else if (fseek(f, (long)n + 4, SEEK_CUR)) break;
    }
    if (started) inflateEnd(&z);
    free(in); free(rowa); free(rowb); free(strip);
    fclose(f);
    return ok;
}

unsigned char *png_load_gray(const char *path, int *w, int *h)
{
    unsigned char *rgba = png_load(path, w, h);
    if (!rgba) return NULL;
    size_t n = (size_t)*w * *h;
    unsigned char *g = (unsigned char *)malloc(n);
    if (g) for (size_t i = 0; i < n; i++) g[i] = rgba[4 * i];
    free(rgba);
    return g;
}

static void put32(unsigned char *p, uint32_t v) { p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v; }

static void chunk(FILE *f, const char *type, const unsigned char *data, uint32_t n)
{
    unsigned char hdr[8];
    put32(hdr, n); memcpy(hdr + 4, type, 4);
    fwrite(hdr, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    uLong crc = crc32(0L, (const Bytef *)type, 4);
    if (n) crc = crc32(crc, data, n);
    unsigned char c[4]; put32(c, (uint32_t)crc);
    fwrite(c, 1, 4, f);
}

int png_write(const char *path, int w, int h, const unsigned char *rgba)
{
    size_t stride = (size_t)w * 4, rawn = (stride + 1) * h;
    unsigned char *raw = (unsigned char *)malloc(rawn);
    if (!raw) return -1;
    for (int y = 0; y < h; y++) { raw[y * (stride + 1)] = 0; memcpy(raw + y * (stride + 1) + 1, rgba + y * stride, stride); }
    uLongf zn = compressBound((uLong)rawn);
    unsigned char *z = (unsigned char *)malloc(zn);
    /* the fastest deflate: a capture is written on the drawing thread (an online page's test capture held a 4x-throttled frame ~300 ms at
     * level 6, and the datagrams the page relays with it); the files are larger, the pixels the same */
    if (!z || compress2(z, &zn, raw, (uLong)rawn, Z_BEST_SPEED) != Z_OK) { free(raw); free(z); return -1; }
    free(raw);
    FILE *f = fopen(path, "wb");
    if (!f) { free(z); return -1; }
    static const unsigned char sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    fwrite(sig, 1, 8, f);
    unsigned char ihdr[13];
    put32(ihdr, (uint32_t)w); put32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    chunk(f, "IHDR", ihdr, 13);
    chunk(f, "IDAT", z, (uint32_t)zn);
    chunk(f, "IEND", NULL, 0);
    free(z);
    return fclose(f) == 0 ? 0 : -1;
}

/* ------------------------------------------------------------------- JSON */

typedef struct { const char *s; int err; } JP;

static void ws(JP *p) { while (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r') p->s++; }

static char *jstr(JP *p)
{
    if (*p->s != '"') { p->err = 1; return NULL; }
    p->s++;
    const char *b = p->s;
    size_t cap = 16, n = 0;
    char *o = (char *)malloc(cap);
    while (*p->s && *p->s != '"') {
        char c = *p->s++;
        if (c == '\\') {
            char e = *p->s++;
            switch (e) {
            case 'n': c = '\n'; break; case 't': c = '\t'; break; case 'r': c = '\r'; break;
            case 'b': c = '\b'; break; case 'f': c = '\f'; break;
            case 'u': { unsigned v = 0; for (int i = 0; i < 4 && *p->s; i++) { char h = *p->s++; v = v * 16 + (unsigned)(isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10)); } c = v < 128 ? (char)v : '?'; break; }
            default: c = e; break;
            }
        }
        if (n + 2 > cap) { cap *= 2; o = (char *)realloc(o, cap); }
        o[n++] = c;
    }
    (void)b;
    if (*p->s != '"') { p->err = 1; free(o); return NULL; }
    p->s++;
    o[n] = 0;
    return o;
}

static void jval(JP *p, Js *out);

static void jlist(JP *p, Js *out, int obj)
{
    p->s++;
    int cap = 8;
    out->kids = (Js *)calloc((size_t)cap, sizeof(Js));
    out->n = 0;
    ws(p);
    char close = obj ? '}' : ']';
    if (*p->s == close) { p->s++; return; }
    for (;;) {
        if (out->n == cap) { cap *= 2; out->kids = (Js *)realloc(out->kids, (size_t)cap * sizeof(Js)); }
        Js *k = &out->kids[out->n];
        memset(k, 0, sizeof *k);
        ws(p);
        if (obj) {
            k->key = jstr(p);
            if (p->err) return;
            ws(p);
            if (*p->s != ':') { p->err = 1; return; }
            p->s++;
        }
        jval(p, k);
        out->n++;
        if (p->err) return;
        ws(p);
        if (*p->s == ',') { p->s++; continue; }
        if (*p->s == close) { p->s++; return; }
        p->err = 1;
        return;
    }
}

static void jval(JP *p, Js *out)
{
    ws(p);
    char c = *p->s;
    if (c == '{') { out->type = JS_OBJ; jlist(p, out, 1); }
    else if (c == '[') { out->type = JS_ARR; jlist(p, out, 0); }
    else if (c == '"') { out->type = JS_STR; out->str = jstr(p); }
    else if (!strncmp(p->s, "true", 4)) { out->type = JS_BOOL; out->num = 1; p->s += 4; }
    else if (!strncmp(p->s, "false", 5)) { out->type = JS_BOOL; out->num = 0; p->s += 5; }
    else if (!strncmp(p->s, "null", 4)) { out->type = JS_NULL; p->s += 4; }
    else {
        char *end;
        out->num = strtod(p->s, &end);
        if (end == p->s) { p->err = 1; return; }
        out->type = JS_NUM;
        p->s = end;
    }
}

static void jfree_kids(Js *j)
{
    for (int i = 0; i < j->n; i++) jfree_kids(&j->kids[i]);
    free(j->kids);
    free(j->str);
    free(j->key);
}

Js *json_parse(const char *text)
{
    JP p = { text, 0 };
    Js *j = (Js *)calloc(1, sizeof(Js));
    jval(&p, j);
    if (p.err) { fprintf(stderr, "[json] syntax error near offset %ld\n", (long)(p.s - text)); json_free(j); return NULL; }
    return j;
}

void json_free(Js *j) { if (!j) return; jfree_kids(j); free(j); }

const Js *json_get(const Js *o, const char *key)
{
    if (!o || o->type != JS_OBJ) return NULL;
    for (int i = 0; i < o->n; i++) if (o->kids[i].key && !strcmp(o->kids[i].key, key)) return &o->kids[i];
    return NULL;
}

double json_num(const Js *j, double d) { return j && (j->type == JS_NUM || j->type == JS_BOOL) ? j->num : d; }
