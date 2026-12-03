/* Rush2049-Win/src/hle_models.c — per-object GLB model substitution: the library (port of RHLEModelLibrary in
 * Rush2049-Mac/Sources/RenderHLE/RHLEModels.swift; the drawing is in hle_render.c).
 *
 * Rush 2049 draws named objects: every G_DL into a model-record level stream is one object call (HleCall: OBJS name + LOD). When
 * the resources folder or the pack (its models/, then its local/models/) holds models/<OBJNAME>_LOD<n>.glb or models/<OBJNAME>.glb (a car body per paint:
 * <OBJ>[_LOD<n>]@paint<k>[-<second>-<third>].glb, or one repaintable <OBJ>[_LOD<n>]@paint.glb, recoloured for the call's three
 * paint colours when built; references/remaster-car-models.md), the renderer skips the game's triangles for that call and draws
 * the GLB instead, with the same MV / P / viewport the game set up for the call.
 *
 * Builds are spread over frames (the Swift app builds on a background queue; here, one thread with WebGL, so the work is cut into
 * steps): reading the GLB, then each of its textures (a PNG decode, a repaint, an upload), then its vertex buffers. Each frame
 * runs steps for a few milliseconds (hle_models_pump); a model is NULL until its last step, so the game's own geometry is drawn
 * meanwhile. A model is built once per file and colour triple and kept (a 16-car race builds at most 16 bodies).
 * Presentation only: nothing here reads or writes game state. Main thread (GL). */
#include "hle_internal.h"
#include "hle_glb.h"
#include "util.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SLOT_WAITING = 0, SLOT_DONE = 1 };

struct HleModelSlot {
    char *key;              /* file name, plus "#c1-c2-c3" for a repainted model */
    int file;               /* index in names / paths */
    int repaint;
    uint16_t colors[3];
    int state;              /* SLOT_WAITING, SLOT_DONE */
    HleModel *model;        /* DONE: the model, or NULL (the file failed to load) */
};

struct HleModelBuild {
    int slot;
    int step;               /* 0 read; 1 .. ntextures: texture step - 1; ntextures + 1: buffers */
    HleGlbModel glb;
    HleModel *model;
    float paint[3][3];
    int *texW, *texH;
};

static void add_folder(HleModelLibrary *lib, const char *root, int isPack)
{
    if (!root || !*root) return;
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/models", root);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *n = e->d_name;
        size_t L = strlen(n);
        if (L <= 4 || (strcmp(n + L - 4, ".glb") != 0 && strcmp(n + L - 4, ".GLB") != 0)) continue;
        char *name = malloc(L - 3);
        char *path = malloc(strlen(dir) + L + 2);
        if (!name || !path) { free(name); free(path); break; }
        memcpy(name, n, L - 4);
        name[L - 4] = 0;
        sprintf(path, "%s/%s", dir, n);
        int found = -1;
        for (int i = 0; i < lib->nfiles; i++) if (!strcmp(lib->names[i], name)) { found = i; break; }
        if (found >= 0) {   /* a later folder replaces an earlier one's file: the pack wins */
            free(lib->paths[found]);
            lib->paths[found] = path;
            free(name);
        } else {
            char **gn = realloc(lib->names, sizeof *gn * (size_t)(lib->nfiles + 1));
            if (gn) lib->names = gn;
            char **gp = gn ? realloc(lib->paths, sizeof *gp * (size_t)(lib->nfiles + 1)) : NULL;
            if (!gn || !gp) { free(name); free(path); break; }
            lib->paths = gp;
            lib->names[lib->nfiles] = name;
            lib->paths[lib->nfiles] = path;
            lib->nfiles++;
        }
        if (isPack) lib->packCount++;
    }
    closedir(d);
}

void hle_models_init(HleModelLibrary *lib, const char *resources, const char *pack)
{
    memset(lib, 0, sizeof *lib);
    lib->buildsInBackground = 1;
    add_folder(lib, resources, 0);
    add_folder(lib, pack, 1);
    /* <pack>/local/models: the pack's models from outside the repository (not committed with it, as local/textures in hle_tex.c),
     * searched last so they replace the pack's own of the same name (tools/remaster/ui_blender: the menus' smooth UI models) */
    if (pack && *pack) {
        char local[1200];
        snprintf(local, sizeof local, "%s/local", pack);
        add_folder(lib, local, 1);
    }
}

static void model_free(HleModel *m)
{
    if (!m) return;
    for (int i = 0; i < m->nprimitives; i++) {
        HleModelPrimitive *p = &m->primitives[i];
        if (p->vao) glDeleteVertexArrays(1, &p->vao);
        if (p->vbo) glDeleteBuffers(1, &p->vbo);
        if (p->ibo) glDeleteBuffers(1, &p->ibo);
    }
    for (int t = 0; t < m->ntextures; t++) if (m->textures[t]) glDeleteTextures(1, &m->textures[t]);
    free(m->primitives);
    free(m->textures);
    free(m);
}

static void build_free(HleModelBuild *b)
{
    if (!b) return;
    hle_glb_free(&b->glb);
    model_free(b->model);
    free(b->texW);
    free(b->texH);
    free(b);
}

void hle_models_free(HleModelLibrary *lib)
{
    build_free(lib->build);
    for (int i = 0; i < lib->nslots; i++) { free(lib->slots[i].key); model_free(lib->slots[i].model); }
    for (int i = 0; i < lib->nfiles; i++) { free(lib->names[i]); free(lib->paths[i]); }
    free(lib->slots);
    free(lib->queue);
    free(lib->names);
    free(lib->paths);
    memset(lib, 0, sizeof *lib);
}

static int file_index(const HleModelLibrary *lib, const char *name)
{
    for (int i = 0; i < lib->nfiles; i++) if (!strcmp(lib->names[i], name)) return i;
    return -1;
}

static void finish(HleModelLibrary *lib, HleModelBuild *b, const char *error)
{
    HleModelSlot *s = &lib->slots[b->slot];
    s->state = SLOT_DONE;
    if (error) {
        fprintf(stderr, "[models] %s: %s\n", lib->paths[s->file], error);
        lib->failures++;
        model_free(b->model);
    } else {
        s->model = b->model;
        lib->builds++;
    }
    b->model = NULL;
    build_free(b);
    lib->build = NULL;
}

static GLuint upload_texture(const unsigned char *rgba, int w, int h)
{
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);   /* no mip chain: the samplers do not use one */
    glBindTexture(GL_TEXTURE_2D, 0);
    return t;
}

/* the vertex attributes of the GLB program (hle_shaders.c): 0 position, 1 TEXCOORD_0, 2 COLOR_0, 3 normal */
static void primitive_buffers(HleModelPrimitive *p, const HleGlbPrimitive *g)
{
    glGenVertexArrays(1, &p->vao);
    glBindVertexArray(p->vao);
    glGenBuffers(1, &p->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, p->vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(HleGlbVertex) * (size_t)(g->vertexCount ? g->vertexCount : 1)), g->vertices,
                 GL_STATIC_DRAW);
    const GLsizei stride = (GLsizei)sizeof(HleGlbVertex);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (const void *)0);
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, stride, (const void *)12);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, (const void *)24);
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, (const void *)32);
    if (g->indices) {
        glGenBuffers(1, &p->ibo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, p->ibo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint32_t) * (size_t)(g->indexCount ? g->indexCount : 1)), g->indices,
                     GL_STATIC_DRAW);
    }
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
}

/* one step of the build in progress; 1 when it ran */
static int build_step(HleModelLibrary *lib)
{
    if (!lib->build) {
        if (lib->nqueue == 0) return 0;
        HleModelBuild *b = calloc(1, sizeof *b);
        if (!b) return 0;
        b->slot = lib->queue[0];
        memmove(lib->queue, lib->queue + 1, sizeof *lib->queue * (size_t)(lib->nqueue - 1));
        lib->nqueue--;
        lib->build = b;
    }
    HleModelBuild *b = lib->build;
    HleModelSlot *s = &lib->slots[b->slot];
    if (b->step == 0) {
        const char *error = NULL;
        if (hle_glb_read(lib->paths[s->file], &b->glb, &error) != 0) { finish(lib, b, error ? error : "unreadable"); return 1; }
        b->model = calloc(1, sizeof *b->model);
        b->texW = calloc((size_t)(b->glb.ntextures ? b->glb.ntextures : 1), sizeof *b->texW);
        b->texH = calloc((size_t)(b->glb.ntextures ? b->glb.ntextures : 1), sizeof *b->texH);
        if (b->model) {
            b->model->textures = calloc((size_t)(b->glb.ntextures ? b->glb.ntextures : 1), sizeof *b->model->textures);
            b->model->ntextures = b->glb.ntextures;
            b->model->highQualityOnly = b->glb.highQualityOnly;
        }
        if (!b->model || !b->texW || !b->texH || !b->model->textures) { finish(lib, b, "out of memory"); return 1; }
        if (s->repaint) for (int k = 0; k < 3; k++) hle_glb_rgb5551(s->colors[k], b->paint[k]);
        b->step = 1;
        return 1;
    }
    if (b->step <= b->glb.ntextures) {
        int t = b->step - 1, w = 0, h = 0;
        unsigned char *px = hle_glb_texture_pixels(&b->glb, t, s->repaint ? (const float (*)[3])b->paint : NULL, &w, &h);
        if (px) {   /* unreadable: the primitive draws untextured (RHLEModels: no texture) */
            b->model->textures[t] = upload_texture(px, w, h);
            b->texW[t] = w;
            b->texH[t] = h;
            free(px);
        }
        b->step++;
        return 1;
    }
    HleModel *m = b->model;
    m->primitives = calloc((size_t)(b->glb.nprimitives ? b->glb.nprimitives : 1), sizeof *m->primitives);
    if (!m->primitives) { finish(lib, b, "out of memory"); return 1; }
    for (int i = 0; i < b->glb.nprimitives; i++) {
        const HleGlbPrimitive *g = &b->glb.primitives[i];
        HleModelPrimitive *p = &m->primitives[i];
        primitive_buffers(p, g);
        m->nprimitives++;
        p->vertexCount = g->vertexCount;
        p->indexCount = g->indices ? g->indexCount : 0;
        p->texture = g->texture >= 0 ? m->textures[g->texture] : 0;
        p->texW = g->texture >= 0 && b->texW[g->texture] ? b->texW[g->texture] : 1;
        p->texH = g->texture >= 0 && b->texH[g->texture] ? b->texH[g->texture] : 1;
        p->wrapS = g->wrapS; p->wrapT = g->wrapT;
        p->linear = g->linear;
        memcpy(p->factor, g->factor, sizeof p->factor);
        p->drawIndex = g->drawIndex;
        p->hasColor = g->hasColor; p->hasNormal = g->hasNormal;
        p->n64Tile = g->n64Tile;
        p->glass = g->glass;
    }
    finish(lib, b, NULL);
    return 1;
}

void hle_models_pump(HleModelLibrary *lib, double budgetMs)
{
    if (!lib->build && lib->nqueue == 0) return;
    double t0 = now_s();
    int steps = 0;
    while ((steps == 0 || (now_s() - t0) * 1000 < budgetMs) && build_step(lib)) steps++;
    lib->buildMs += (now_s() - t0) * 1000;
}

const HleModel *hle_models_get(HleModelLibrary *lib, const char *name, int lod, int paint, int second, int third, const uint16_t *colors)
{
    if (lib->nfiles == 0 || !name || !*name) return NULL;
    char cand[8][64];
    int n = 0;
    char lodName[48];
    snprintf(lodName, sizeof lodName, "%s_LOD%d", name, lod);
    if (paint >= 0) {
        if (second >= 0 && third >= 0) {
            snprintf(cand[n++], sizeof cand[0], "%s@paint%d-%d-%d", lodName, paint, second, third);
            snprintf(cand[n++], sizeof cand[0], "%s@paint%d-%d-%d", name, paint, second, third);
        }
        snprintf(cand[n++], sizeof cand[0], "%s@paint%d", lodName, paint);
        snprintf(cand[n++], sizeof cand[0], "%s@paint%d", name, paint);
    }
    if (colors) {
        snprintf(cand[n++], sizeof cand[0], "%s@paint", lodName);
        snprintf(cand[n++], sizeof cand[0], "%s@paint", name);
    }
    snprintf(cand[n++], sizeof cand[0], "%s", lodName);
    snprintf(cand[n++], sizeof cand[0], "%s", name);
    int file = -1;
    for (int i = 0; i < n && file < 0; i++) file = file_index(lib, cand[i]);
    if (file < 0) return NULL;
    const char *fname = lib->names[file];
    size_t fl = strlen(fname);
    int repaint = colors && fl >= 6 && !strcmp(fname + fl - 6, "@paint");
    char key[96];
    if (repaint) snprintf(key, sizeof key, "%s#%u-%u-%u", fname, colors[0], colors[1], colors[2]);
    else snprintf(key, sizeof key, "%s", fname);
    for (int i = 0; i < lib->nslots; i++)
        if (!strcmp(lib->slots[i].key, key)) return lib->slots[i].state == SLOT_DONE ? lib->slots[i].model : NULL;
    if (lib->nslots == lib->capslots) {
        int nc = lib->capslots ? lib->capslots * 2 : 32;
        HleModelSlot *g = realloc(lib->slots, sizeof *g * (size_t)nc);
        if (!g) return NULL;
        lib->slots = g; lib->capslots = nc;
    }
    if (lib->nqueue == lib->capqueue) {
        int nc = lib->capqueue ? lib->capqueue * 2 : 32;
        int *g = realloc(lib->queue, sizeof *g * (size_t)nc);
        if (!g) return NULL;
        lib->queue = g; lib->capqueue = nc;
    }
    HleModelSlot *s = &lib->slots[lib->nslots];
    memset(s, 0, sizeof *s);
    s->key = strdup(key);
    if (!s->key) return NULL;
    s->file = file;
    s->repaint = repaint;
    if (repaint) memcpy(s->colors, colors, sizeof s->colors);
    s->state = SLOT_WAITING;
    lib->queue[lib->nqueue++] = lib->nslots;
    int slot = lib->nslots++;
    if (lib->buildsInBackground) return NULL;
    while (lib->slots[slot].state != SLOT_DONE && build_step(lib)) {}
    return lib->slots[slot].model;
}
