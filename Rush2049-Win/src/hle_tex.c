/* Rush2049-Win/src/hle_tex.c — texture cache keyed by the references/display-lists-and-textures.md texture
 * key (port of Rush2049-Mac/Sources/RenderHLE/RHLETextureCache.swift).
 *
 * One GL texture per KEY, persistent across frames, LRU-evicted by the frame
 * it was last used in. A key is resolved in this order:
 *   1. <pack>/local/textures/<KEY>.png (and its aliases.json), then <pack>/textures/<KEY>.png, then
 *      <pack>/textures/aliases.json, when a texture pack is set ($RUSH_PACK, util.c remaster_pack_dir; off by default).
 *      local/ holds the pack's art from outside the repository, not committed with the pack (tools/remaster/title_hd.py:
 *      the title picture at 8x)
 *   2. <resources>/textures/<KEY>.png          (any resolution: hi-res packs)
 *   3. <resources>/textures/aliases.json       {"KEY": "OTHERKEY" | "file.png"}
 *   4. the texels the interpreter decoded from TMEM for this frame
 * A folder's textures/glyph_boxes.json lists the glyph cells of its font pages (hle_glyph.c).
 * A replacement is sampled in the ORIGINAL texel space (the shader divides by
 * the decoded (w, h) of the key). Replacements larger than the original get a
 * GL mip chain (glGenerateMipmap) so minification does not alias. Main thread
 * only (GL).
 *
 * High quality (hle_tex_set_high_quality): every texture gets a mip chain built on the CPU (hle_mip.c). A replacement file is
 * uploaded once and shared by every key that resolves to it (a pack points all the N64 mip-level keys of a texture at one image);
 * every N64 level's key samples the same place of the shared image, and its chain picks the level from the derivatives in the
 * replacement's own texel space. */
#include "hle_internal.h"
#include "util.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

static int parse_hex64(const char *s, size_t n, uint64_t *out)
{
    /* UInt64(s, radix: 16): 1..16 hex digits, nothing else */
    if (n == 0 || n > 16) return 0;
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        int c = (unsigned char)s[i], d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return 0;
        v = v << 4 | (uint64_t)d;
    }
    *out = v;
    return 1;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static int cmp_alias(const void *a, const void *b)
{
    return cmp_u64(a, b);   /* key is the first member */
}

/* an entry's own texture (a shared file texture is the file table's) */
static void entry_release(HleTexEntry *e)
{
    if (e->tex && !e->sharedFile) glDeleteTextures(1, &e->tex);
    e->tex = 0;
}

static void file_release(HleFileTex *f)
{
    if (f->tex) glDeleteTextures(1, &f->tex);
    free(f->path);
    memset(f, 0, sizeof *f);
}

/* high quality: free the file textures no entry uses any more */
static void files_collect(HleTexCache *c)
{
    if (!c->nfiles) return;
    unsigned char *used = calloc((size_t)c->nfiles, 1);
    if (!used) return;
    for (int i = 0; i < c->nentries; i++) if (c->entries[i].sharedFile) used[c->entries[i].sharedFile - 1] = 1;
    for (int k = 0; k < c->nfiles; k++) if (!used[k] && c->files[k].path) file_release(&c->files[k]);
    free(used);
}

static void drop_all_entries(HleTexCache *c)
{
    for (int i = 0; i < c->nentries; i++) entry_release(&c->entries[i]);
    c->nentries = 0;
    if (c->table) memset(c->table, 0, sizeof(int) * (size_t)c->tablecap);
    for (int k = 0; k < c->nfiles; k++) file_release(&c->files[k]);
    c->nfiles = 0;
}

void hle_tex_set_high_quality(HleTexCache *c, int on)
{
    on = on != 0;
    if (c->highQuality == on) return;
    drop_all_entries(c);
    c->highQuality = on;
}

static void folder_free(HleTexFolder *f)
{
    free(f->available);
    for (int i = 0; i < f->naliases; i++) free(f->aliases[i].file);
    free(f->aliases);
    hle_glyph_pages_free(f->glyph_pages, f->nglyph_pages);
    free(f->root);
    memset(f, 0, sizeof *f);
}

static void folder_index(HleTexFolder *f, const char *root)
{
    memset(f, 0, sizeof *f);
    if (!root || !*root) return;
    f->root = strdup(root);
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/textures", root);
    DIR *d = opendir(dir);
    if (d) {
        int cap = 0;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            const char *n = e->d_name;
            size_t L = strlen(n);
            uint64_t k;
            if (L != 20 || strcmp(n + 16, ".png") != 0 || !parse_hex64(n, 16, &k)) continue;
            if (f->navailable == cap) {
                cap = cap ? cap * 2 : 256;
                uint64_t *a = realloc(f->available, sizeof *a * (size_t)cap);
                if (!a) break;
                f->available = a;
            }
            f->available[f->navailable++] = k;
        }
        closedir(d);
        if (f->navailable) qsort(f->available, (size_t)f->navailable, sizeof *f->available, cmp_u64);
    }
    char path[1300];
    snprintf(path, sizeof path, "%s/aliases.json", dir);
    size_t len = 0;
    unsigned char *txt = read_file(path, &len);
    if (txt) {
        Js *j = json_parse((const char *)txt);
        if (j && j->type == JS_OBJ && j->n > 0) {
            f->aliases = calloc((size_t)j->n, sizeof *f->aliases);
            for (int i = 0; f->aliases && i < j->n; i++) {
                const Js *m = &j->kids[i];
                uint64_t key;
                if (!m->key || m->type != JS_STR || !m->str || !parse_hex64(m->key, strlen(m->key), &key)) continue;
                size_t sl = strlen(m->str);
                char *file = malloc(sl + 5);
                if (!file) continue;
                if (sl >= 4 && strcmp(m->str + sl - 4, ".png") == 0) memcpy(file, m->str, sl + 1);
                else {
                    for (size_t q = 0; q < sl; q++) file[q] = (char)toupper((unsigned char)m->str[q]);
                    memcpy(file + sl, ".png", 5);
                }
                f->aliases[f->naliases].key = key;
                f->aliases[f->naliases].file = file;
                f->naliases++;
            }
            if (f->naliases) qsort(f->aliases, (size_t)f->naliases, sizeof *f->aliases, cmp_alias);
        }
        json_free(j);
        free(txt);
    }
    snprintf(path, sizeof path, "%s/glyph_boxes.json", dir);
    txt = read_file(path, &len);
    if (txt) {
        f->nglyph_pages = hle_glyph_pages_parse((const char *)txt, &f->glyph_pages);
        free(txt);
    }
}

/* The path of the file replacing `key` in folder f (directly or by alias), or NULL. */
static const char *folder_file(const HleTexFolder *f, uint64_t key, char *path, size_t size)
{
    if (!f->root) return NULL;
    const char *file = NULL;
    char name[32];
    if (f->navailable && bsearch(&key, f->available, (size_t)f->navailable, sizeof *f->available, cmp_u64)) {
        snprintf(name, sizeof name, "%016llX.png", (unsigned long long)key);
        file = name;
    } else if (f->naliases) {
        const void *a = bsearch(&key, f->aliases, (size_t)f->naliases, sizeof *f->aliases, cmp_alias);
        if (a) file = ((const HleTexAlias *)a)->file;
    }
    if (!file) return NULL;
    snprintf(path, size, "%s/textures/%s", f->root, file);
    return path;
}

/* Whether folder f replaces `key` (directly or by alias). */
static int folder_has(const HleTexFolder *f, uint64_t key)
{
    if (!f->root) return 0;
    if (f->navailable && bsearch(&key, f->available, (size_t)f->navailable, sizeof *f->available, cmp_u64)) return 1;
    return f->naliases && bsearch(&key, f->aliases, (size_t)f->naliases, sizeof *f->aliases, cmp_alias);
}

/* The pack's file for `key`: its local/ folder's, else its own; NULL when neither replaces it. */
static const char *pack_file(const HleTexCache *c, uint64_t key, char *path, size_t size)
{
    const char *file = folder_file(&c->local, key, path, size);
    return file ? file : folder_file(&c->pack, key, path, size);
}

const HleGlyphPage *hle_tex_glyph_page(const HleTexCache *c, uint64_t key)
{
    if (folder_has(&c->local, key)) return hle_glyph_page_find(c->local.glyph_pages, c->local.nglyph_pages, key);
    if (folder_has(&c->pack, key)) return hle_glyph_page_find(c->pack.glyph_pages, c->pack.nglyph_pages, key);
    if (folder_has(&c->resources, key)) return hle_glyph_page_find(c->resources.glyph_pages, c->resources.nglyph_pages, key);
    return NULL;
}

void hle_tex_init(HleTexCache *c, const char *resources, const char *texture_pack)
{
    memset(c, 0, sizeof *c);
    c->maxResident = 4096;
    c->maxIdleFrames = 600;
    folder_index(&c->resources, resources);
    folder_index(&c->pack, texture_pack);
    if (c->pack.root)
        fprintf(stderr, "[texture pack] %s: %d textures, %d aliases\n", c->pack.root, c->pack.navailable, c->pack.naliases);
    if (texture_pack && *texture_pack) {
        char local[1200];
        snprintf(local, sizeof local, "%s/local", texture_pack);
        folder_index(&c->local, local);
        if (c->local.navailable || c->local.naliases)
            fprintf(stderr, "[texture pack] %s: %d textures, %d aliases\n", c->local.root, c->local.navailable, c->local.naliases);
        else
            folder_free(&c->local);
    }
}

void hle_tex_free(HleTexCache *c)
{
    drop_all_entries(c);
    free(c->entries);
    free(c->table);
    free(c->files);
    folder_free(&c->local);
    folder_free(&c->pack);
    folder_free(&c->resources);
    memset(c, 0, sizeof *c);
}

/* ---- key -> entry index (open addressing, rebuilt after eviction) ---- */

static uint32_t hash_key(uint64_t k)
{
    k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33;
    return (uint32_t)k;
}

static void table_insert(HleTexCache *c, int idx)
{
    uint32_t m = (uint32_t)c->tablecap - 1, h = hash_key(c->entries[idx].key) & m;
    while (c->table[h]) h = (h + 1) & m;
    c->table[h] = idx + 1;
}

static void table_rebuild(HleTexCache *c, int cap)
{
    if (cap != c->tablecap) {
        int *t = calloc((size_t)cap, sizeof *t);
        if (!t) return;
        free(c->table);
        c->table = t;
        c->tablecap = cap;
    } else memset(c->table, 0, sizeof(int) * (size_t)cap);
    for (int i = 0; i < c->nentries; i++) table_insert(c, i);
}

static int table_find(const HleTexCache *c, uint64_t key)
{
    if (!c->tablecap) return -1;
    uint32_t m = (uint32_t)c->tablecap - 1, h = hash_key(key) & m;
    while (c->table[h]) {
        int i = c->table[h] - 1;
        if (c->entries[i].key == key) return i;
        h = (h + 1) & m;
    }
    return -1;
}

static HleTexEntry *add_entry(HleTexCache *c, HleTexEntry e)
{
    if (c->nentries == c->capentries) {
        int cap = c->capentries ? c->capentries * 2 : 512;
        HleTexEntry *n = realloc(c->entries, sizeof *n * (size_t)cap);
        if (!n) return NULL;
        c->entries = n;
        c->capentries = cap;
    }
    c->entries[c->nentries++] = e;
    if ((c->nentries + 1) * 2 > c->tablecap) {
        int cap = c->tablecap ? c->tablecap : 1024;
        while ((c->nentries + 1) * 2 > cap) cap *= 2;
        table_rebuild(c, cap);
    } else table_insert(c, c->nentries - 1);
    return &c->entries[c->nentries - 1];
}

/* ---- frame bookkeeping ---- */

void hle_tex_begin_frame(HleTexCache *c) { c->frame++; c->frameFileMs = 0; }

static int cmp_last(const void *a, const void *b)
{
    const HleTexEntry *x = a, *y = b;
    return x->lastFrame < y->lastFrame ? -1 : x->lastFrame > y->lastFrame;
}

void hle_tex_end_frame(HleTexCache *c)
{
    if (c->nentries > c->maxResident || c->frame % 60 == 0) {
        uint64_t cutoff = c->frame > c->maxIdleFrames ? c->frame - c->maxIdleFrames : 0;
        int kept = 0, dropped = 0;
        for (int i = 0; i < c->nentries; i++) {
            if (c->entries[i].lastFrame < cutoff) { entry_release(&c->entries[i]); dropped++; }
            else c->entries[kept++] = c->entries[i];
        }
        c->nentries = kept;
        if (c->nentries > c->maxResident) {
            /* still too many: drop the least recently used */
            qsort(c->entries, (size_t)c->nentries, sizeof *c->entries, cmp_last);
            int extra = c->nentries - c->maxResident;
            for (int i = 0; i < extra; i++) entry_release(&c->entries[i]);
            memmove(c->entries, c->entries + extra, sizeof *c->entries * (size_t)c->maxResident);
            c->nentries = c->maxResident;
            dropped += extra;
        }
        if (dropped) table_rebuild(c, c->tablecap ? c->tablecap : 1024);
        if (dropped) files_collect(c);
        c->stats.evicted += dropped;
    }
    c->stats.resident = c->nentries;
}

static GLuint upload(int w, int h, const unsigned char *rgba, int mipmapped)
{
    GLuint t = gl_texture_rgba(w, h, rgba);   /* leaves t bound to GL_TEXTURE_2D */
    if (t && mipmapped) glGenerateMipmap(GL_TEXTURE_2D);
    /* filtering / wrap come from the sampler objects (hle_render.c) */
    return t;
}

/* a texture holding every level of the chain */
static GLuint upload_chain(const HleMipChain *m)
{
    GLuint t = gl_texture_rgba(m->w[0], m->h[0], m->data);   /* leaves t bound to GL_TEXTURE_2D, unpack alignment 1 */
    if (!t) return 0;
    for (int k = 1; k < m->levels; k++)
        glTexImage2D(GL_TEXTURE_2D, k, GL_RGBA8, m->w[k], m->h[k], 0, GL_RGBA, GL_UNSIGNED_BYTE, m->data + m->offset[k]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, m->levels - 1);
    return t;
}

static GLuint upload_with_chain(int w, int h, const unsigned char *rgba)
{
    HleMipChain m;
    if (hle_mip_chain(rgba, w, h, &m) != 0) return 0;
    GLuint t = upload_chain(&m);
    hle_mip_chain_free(&m);
    return t;
}

/* high quality: the file table slot (index + 1) of replacement file `path`, its texture uploaded with a CPU mip chain; 0 = none */
static int shared_file(HleTexCache *c, const char *path)
{
    int freeSlot = -1;
    for (int k = 0; k < c->nfiles; k++) {
        if (!c->files[k].path) { if (freeSlot < 0) freeSlot = k; continue; }
        if (strcmp(c->files[k].path, path) == 0) return k + 1;
    }
    int w = 0, h = 0;
    unsigned char *img = png_load(path, &w, &h);
    GLuint t = img && w > 0 && h > 0 ? upload_with_chain(w, h, img) : 0;
    free(img);
    if (!t) return 0;
    if (freeSlot < 0) {
        if (c->nfiles == c->capfiles) {
            int cap = c->capfiles ? c->capfiles * 2 : 64;
            HleFileTex *n = realloc(c->files, sizeof *n * (size_t)cap);
            if (!n) { glDeleteTextures(1, &t); return 0; }
            c->files = n;
            c->capfiles = cap;
        }
        freeSlot = c->nfiles++;
    }
    c->files[freeSlot].path = strdup(path);
    c->files[freeSlot].tex = t;
    c->files[freeSlot].w = w;
    c->files[freeSlot].h = h;
    c->stats.substituted++;
    c->stats.substitutedBytes += (long long)w * h * 4;
    return freeSlot + 1;
}

unsigned char *hle_tex_image(HleTexCache *c, int i, const HleFrame *f, int *w, int *h)
{
    if (i < 0 || i >= f->ntex || f->tex[i].w <= 0 || f->tex[i].h <= 0) return NULL;
    const HleTexInfo *info = &f->tex[i];
    char path[1300];
    const char *file = pack_file(c, info->key, path, sizeof path);
    if (!file) file = folder_file(&c->resources, info->key, path, sizeof path);
    if (file) {
        unsigned char *img = png_load(file, w, h);
        if (img && *w > 0 && *h > 0) return img;
        free(img);
    }
    uint32_t nb = 0;
    const uint8_t *px = hle_frame_pixels(f, i, &nb);
    size_t need = (size_t)info->w * (size_t)info->h * 4;
    if (!px || nb < need) return NULL;
    unsigned char *img = malloc(need);
    if (!img) return NULL;
    memcpy(img, px, need);
    *w = info->w; *h = info->h;
    return img;
}

/* A frame's replacement files load (PNG decode, upload, the mip chain) on the drawing thread: a frame that meets many new textures at once
 * (a new part of the track, a slow machine) held its draw for hundreds of ms. Once a frame has spent this long on them, the next new
 * textures are drawn from the frame's own texels (the same image for the resources folder's same-size files) and their files load on
 * the following frames. */
#define HLE_TEX_FILE_BUDGET_MS 4.0

/* Key `info`'s texture into e (its file's replacement, else the frame's texels); with no time left this frame, the frame's texels as a
 * provisional entry. */
static void resolve(HleTexCache *c, const HleTexInfo *info, int i, const HleFrame *f, HleTexEntry *e)
{
    char path[1300];
    const char *file = pack_file(c, info->key, path, sizeof path);
    if (!file) file = folder_file(&c->resources, info->key, path, sizeof path);
    if (file && c->frameFileMs >= HLE_TEX_FILE_BUDGET_MS) {
        e->provisional = 1;
        c->stats.deferred++;
        file = NULL;
    }
    if (file && c->highQuality) {
        double t0 = now_s();
        int slot = shared_file(c, file);
        if (slot) {
            const HleFileTex *ft = &c->files[slot - 1];
            e->tex = ft->tex; e->sharedFile = slot; e->substituted = 1; e->mipmapped = 1; e->w = ft->w; e->h = ft->h;
            e->upscaled = ft->w > info->w || ft->h > info->h;
        }
        double ms = (now_s() - t0) * 1000.0;
        c->stats.substituteMs += ms;
        c->frameFileMs += ms;
    } else if (file) {
        double t0 = now_s();
        int w = 0, h = 0;
        unsigned char *img = png_load(file, &w, &h);
        if (img && w > 0 && h > 0) {
            int big = w > info->w || h > info->h;
            e->tex = upload(w, h, img, big);
            if (e->tex) {
                e->substituted = 1; e->mipmapped = big; e->w = w; e->h = h;
                c->stats.substituted++;
                c->stats.substitutedBytes += (long long)w * h * 4;
            }
        }
        free(img);
        double ms = (now_s() - t0) * 1000.0;
        c->stats.substituteMs += ms;
        c->frameFileMs += ms;
    }
    if (!e->tex && info->w > 0 && info->h > 0) {
        uint32_t nb = 0;
        const uint8_t *px = hle_frame_pixels(f, i, &nb);
        if (px && nb >= (uint32_t)info->w * (uint32_t)info->h * 4u) {
            if (c->highQuality && !e->provisional) { e->tex = upload_with_chain(info->w, info->h, px); e->mipmapped = e->tex != 0; }
            else e->tex = upload(info->w, info->h, px, 0);
            e->w = info->w; e->h = info->h;
        }
    }
}

const HleTexEntry *hle_tex_get(HleTexCache *c, int i, const HleFrame *f)
{
    if (i < 0 || i >= f->ntex) return NULL;
    const HleTexInfo *info = &f->tex[i];
    int ix = table_find(c, info->key);
    if (ix >= 0) {
        HleTexEntry *have = &c->entries[ix];
        have->lastFrame = c->frame;
        c->stats.hits++;
        if (have->provisional && c->frameFileMs < HLE_TEX_FILE_BUDGET_MS) {   /* its file's turn: the replacement takes its place */
            HleTexEntry e;
            memset(&e, 0, sizeof e);
            e.key = info->key;
            e.lastFrame = c->frame;
            resolve(c, info, i, f, &e);
            if (e.tex) {
                glDeleteTextures(1, &have->tex);
                *have = e;
            }
        }
        return have;
    }
    c->stats.misses++;
    HleTexEntry e;
    memset(&e, 0, sizeof e);
    e.key = info->key;
    e.lastFrame = c->frame;
    resolve(c, info, i, f, &e);
    if (!e.tex) return NULL;
    return add_entry(c, e);
}
