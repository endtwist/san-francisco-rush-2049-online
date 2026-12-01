/* Rush2049-Win/src/hle_forest_models.c — the model trees of the GL / WebGL 2 renderer (high quality, view only; port of
 * Rush2049-Mac/Sources/RenderHLE/RHLEForestModels.swift, whose header explains them; the GLSL is in hle_shaders.c).
 *
 * When the remaster pack (or the resources folder) holds models/trees/trees.json (tools/remaster/tree_models.py), the game trees whose
 * texture it maps are drawn as those 3D models and its mapped forest walls as rows of them (hle_forest.c plants them). Here: the
 * library (trees.json's trees / walls / walls_far maps, each model loaded on first use: its two GLB levels with their materials,
 * the impostor atlases, the sizes tree_models.py measured, the crown's visible radius from LOD0's foliage), the mipmapped textures
 * (cut-out foliage and impostor colour keep their coverage far away), the palettes the models are tinted toward, and the instanced
 * draws of a plan's model batches (LOD0, LOD1, impostor; the shadow pass: the meshes only). */
#include "hle_internal.h"
#include "hle_glb.h"
#include "util.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- textures ---- */

/* the share of texels whose alpha * scale passes the 0.5 cut */
static float coverage(const uint8_t *p, size_t texels, float scale)
{
    size_t n = 0;
    for (size_t i = 0; i < texels; i++) if ((float)p[i * 4 + 3] * scale >= 127.5f) n++;
    return (float)n / (float)(texels > 0 ? texels : 1);
}

int hle_tree_mip_chain(const uint8_t *rgba, int w, int h, int keepCoverage, void (*level)(void *ctx, int k, int w, int h, const uint8_t *px), void *ctx)
{
    int levels = (int)floor(log2((double)(w > h ? w : h))) + 1;
    uint8_t *px = malloc((size_t)w * (size_t)h * 4);
    if (!px) return 0;
    memcpy(px, rgba, (size_t)w * (size_t)h * 4);
    float target = coverage(px, (size_t)w * (size_t)h, 1);
    for (int k = 0; k < levels; k++) {
        if (k > 0) {
            int nw = w / 2 > 1 ? w / 2 : 1, nh = h / 2 > 1 ? h / 2 : 1;
            uint8_t *next = malloc((size_t)nw * (size_t)nh * 4);
            if (!next) { free(px); return 0; }
            for (int y = 0; y < nh; y++)
                for (int x = 0; x < nw; x++)
                    for (int c = 0; c < 4; c++) {
                        int sum = 0;
                        for (int d = 0; d < 4; d++) {
                            int sx = x * 2 + (d & 1), sy = y * 2 + (d >> 1);
                            sum += px[((size_t)(sy < h - 1 ? sy : h - 1) * (size_t)w + (size_t)(sx < w - 1 ? sx : w - 1)) * 4 + (size_t)c];
                        }
                        next[((size_t)y * (size_t)nw + (size_t)x) * 4 + (size_t)c] = (uint8_t)((sum + 2) / 4);
                    }
            if (keepCoverage && target > 0 && target < 1) {
                float lo = 0.5f, hi = 4;
                for (int i = 0; i < 10; i++) {
                    float mid = (lo + hi) / 2;
                    if (coverage(next, (size_t)nw * (size_t)nh, mid) < target) lo = mid; else hi = mid;
                }
                float scale = (lo + hi) / 2;
                for (size_t i = 0; i < (size_t)nw * (size_t)nh; i++) {
                    float a = (float)next[i * 4 + 3] * scale + 0.5f;
                    next[i * 4 + 3] = (uint8_t)(a < 255 ? a : 255);
                }
            }
            free(px);
            px = next; w = nw; h = nh;
        }
        level(ctx, k, w, h, px);
    }
    free(px);
    return 1;
}

static void upload_level(void *ctx, int k, int w, int h, const uint8_t *px)
{
    (void)ctx;
    glTexImage2D(GL_TEXTURE_2D, k, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
}

/* A PNG as a mipmapped RGBA8 texture (RHLETreeModelLibrary.texture); 0 when it does not load. Without GL (the tests) 1 when the PNG
 * reads. */
static GLuint load_texture(const HleTreeModelLibrary *lib, const char *file, int keepCoverage)
{
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", lib->folder, file);
    int w = 0, h = 0;
    if (!lib->gl) { FILE *f = fopen(path, "rb"); if (f) fclose(f); return f ? 1 : 0; }
    unsigned char *img = png_load(path, &w, &h);
    if (!img || w <= 0 || h <= 0) { free(img); return 0; }
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    int levels = (int)floor(log2((double)(w > h ? w : h))) + 1;
    int ok = hle_tree_mip_chain(img, w, h, keepCoverage, upload_level, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
    glBindTexture(GL_TEXTURE_2D, 0);
    free(img);
    if (!ok) { glDeleteTextures(1, &t); return 0; }
    return t;
}

/* ---- the palette (RHLETreePalette) ---- */

static float luma(const float c[3]) { return c[0] * 0.3f + c[1] * 0.59f + c[2] * 0.11f; }

void hle_tree_palette(HleTreePalette *p, const uint8_t *rgba, int w, int h, float band)
{
    /* bark: the opaque texels below the first row at least 40% as wide as the widest, foliage those from it up; a wall strip:
     * foliage from 55% of the band up, its bark at the foliage's brightness */
    int *counts = calloc((size_t)(h > 0 ? h : 1), sizeof(int));
    int widest = 0, canopyRow = 0;
    if (counts) {
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (rgba[((size_t)y * (size_t)w + (size_t)x) * 4 + 3] >= 128) counts[y]++;
        for (int y = 0; y < h; y++) if (counts[y] > widest) widest = counts[y];
        if (band >= 0) canopyRow = (int)(band * 0.55f);
        else for (int y = 0; y < h; y++) if ((float)counts[y] >= (float)widest * 0.4f) { canopyRow = y; break; }
        free(counts);
    }
    float f[3] = { 0, 0, 0 }, b[3] = { 0, 0, 0 }, nf = 0, nb = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t *t = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4;
            if (t[3] < 128) continue;
            float c[3] = { (float)t[0] / 255, (float)t[1] / 255, (float)t[2] / 255 };
            if (y >= canopyRow) { for (int k = 0; k < 3; k++) f[k] += c[k]; nf += 1; }
            else { for (int k = 0; k < 3; k++) b[k] += c[k]; nb += 1; }
        }
    static const float defaultFoliage[3] = { 0.3f, 0.45f, 0.2f };
    for (int k = 0; k < 3; k++) p->foliage[k] = nf > 0 ? f[k] / nf : defaultFoliage[k];
    /* bark: always brown, at the brightness of the art's trunk texels (low leaves in the art's trunk rows made it green) */
    static const float brown[3] = { 0.36f, 0.28f, 0.2f };
    float meanBark[3] = { nb > 0 ? b[0] / nb : 0, nb > 0 ? b[1] / nb : 0, nb > 0 ? b[2] / nb : 0 };
    float barkLuma = nb > 0 && band < 0 ? luma(meanBark) : luma(p->foliage);
    for (int k = 0; k < 3; k++) p->bark[k] = brown[k] * (barkLuma / luma(brown));
}

/* ---- the library (RHLETreeModelLibrary) ---- */

static int read_map(HleTreeModelLibrary *lib, const Js *table, int which)
{
    if (!table || table->type != JS_OBJ) return 1;
    lib->maps[which] = calloc((size_t)(table->n > 0 ? table->n : 1), sizeof(HleTreeModelMap));
    if (!lib->maps[which]) return 0;
    for (int i = 0; i < table->n; i++) {
        const Js *e = &table->kids[i];
        if (!e->key || e->type != JS_ARR) continue;
        char *end = NULL;
        uint64_t key = strtoull(e->key, &end, 16);
        if (!end || *end) continue;
        HleTreeModelMap *m = &lib->maps[which][lib->nmaps[which]];
        m->key = key;
        m->models = malloc(sizeof(int) * (size_t)(e->n > 0 ? e->n : 1));
        if (!m->models) return 0;
        for (int k = 0; k < e->n; k++) {   /* ids the models table does not have are left out */
            int index = e->kids[k].type == JS_STR ? hle_tree_model_index(lib, e->kids[k].str) : -1;
            if (index >= 0) m->models[m->n++] = index;
        }
        lib->nmaps[which]++;
    }
    return 1;
}

HleTreeModelLibrary *hle_tree_models_open(const char *folder, int gl)
{
    char path[1400];
    snprintf(path, sizeof path, "%s/trees.json", folder);
    size_t len = 0;
    unsigned char *text = read_file(path, &len);
    if (!text) return NULL;
    char *z = realloc(text, len + 1);
    if (!z) { free(text); return NULL; }
    z[len] = 0;
    Js *json = json_parse(z);
    free(z);
    const Js *models = json ? json_get(json, "models") : NULL;
    if (!models || models->type != JS_OBJ) { json_free(json); return NULL; }
    HleTreeModelLibrary *lib = calloc(1, sizeof *lib);
    if (!lib) { json_free(json); return NULL; }
    lib->folder = strdup(folder);
    lib->json = json;
    lib->gl = gl;
    lib->models = calloc((size_t)(models->n > 0 ? models->n : 1), sizeof(HleTreeModel));
    if (!lib->folder || !lib->models) { hle_tree_models_free(lib); return NULL; }
    for (int i = 0; i < models->n; i++) {
        if (!models->kids[i].key) continue;
        lib->models[lib->nmodels].id = strdup(models->kids[i].key);
        if (!lib->models[lib->nmodels].id) { hle_tree_models_free(lib); return NULL; }
        lib->nmodels++;
    }
    static const char *tables[3] = { "trees", "walls", "walls_far" };
    for (int t = 0; t < 3; t++)
        if (!read_map(lib, json_get(json, tables[t]), t)) { hle_tree_models_free(lib); return NULL; }
    return lib;
}

int hle_tree_model_index(const HleTreeModelLibrary *lib, const char *id)
{
    for (int k = 0; k < lib->nmodels; k++) if (strcmp(lib->models[k].id, id) == 0) return k;
    return -1;
}

const HleTreeModelMap *hle_tree_models_map(const HleTreeModelLibrary *lib, int map, uint64_t key)
{
    if (!lib) return NULL;
    for (int k = 0; k < lib->nmaps[map]; k++) if (lib->maps[map][k].key == key) return &lib->maps[map][k];
    return NULL;
}

static void model_release(HleTreeModelLibrary *lib, HleTreeModel *m)
{
    for (int l = 0; l < 2 && lib->gl; l++)   /* the material textures (parts of both levels share them) */
        for (int k = 0; k < m->nparts[l]; k++) {
            GLuint t = m->parts[l][k].texture;
            int seen = 0;
            for (int l2 = 0; l2 <= l && !seen; l2++)
                for (int k2 = 0; k2 < (l2 < l ? m->nparts[l2] : k) && !seen; k2++) if (m->parts[l2][k2].texture == t) seen = 1;
            if (t && !seen) glDeleteTextures(1, &t);
        }
    for (int l = 0; l < 2; l++) {
        for (int k = 0; k < m->nparts[l]; k++) {
            HleTreeModelPart *p = &m->parts[l][k];
            if (lib->gl) {
                if (p->vbo) glDeleteBuffers(1, &p->vbo);
                if (p->ibo) glDeleteBuffers(1, &p->ibo);
            }
        }
        free(m->parts[l]);
        m->parts[l] = NULL; m->nparts[l] = 0;
    }
}

void hle_tree_models_free(HleTreeModelLibrary *lib)
{
    if (!lib) return;
    for (int k = 0; k < lib->nmodels; k++) {
        HleTreeModel *m = &lib->models[k];
        model_release(lib, m);
        if (lib->gl) {
            GLuint t[2] = { m->impostorColor, m->impostorNormal };
            for (int i = 0; i < 2; i++) if (t[i]) glDeleteTextures(1, &t[i]);
        }
        free(m->id);
    }
    for (int t = 0; t < 3; t++) {
        for (int k = 0; k < lib->nmaps[t]; k++) free(lib->maps[t][k].models);
        free(lib->maps[t]);
    }
    json_free((Js *)lib->json);
    free(lib->models);
    free(lib->folder);
    free(lib);
}

/* bark by name (a bark texture can carry alpha): bark, wood or trunk in any case */
static int bark_name(const char *name)
{
    static const char *words[3] = { "bark", "wood", "trunk" };
    size_t n = strlen(name);
    for (int w = 0; w < 3; w++) {
        size_t wl = strlen(words[w]);
        for (size_t i = 0; i + wl <= n; i++) {
            size_t k = 0;
            while (k < wl && tolower((unsigned char)name[i + k]) == words[w][k]) k++;
            if (k == wl) return 1;
        }
    }
    return 0;
}

static float num(const Js *j) { return j && (j->type == JS_NUM || j->type == JS_BOOL) ? (float)j->num : 0; }

static int compare_float(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

typedef struct { const char *name; GLuint texture; int foliage; } MaterialTexture;

static int load_model(HleTreeModelLibrary *lib, HleTreeModel *m)
{
    const Js *e = json_get(json_get((const Js *)lib->json, "models"), m->id);
    const Js *lodFiles = json_get(e, "lods"), *materials = json_get(e, "materials"), *imp = json_get(e, "impostor");
    const Js *impColor = json_get(imp, "color"), *impNormal = json_get(imp, "normal");
    if (!lodFiles || lodFiles->type != JS_ARR || lodFiles->n < 2 || !materials || materials->type != JS_OBJ || !imp ||
        !impColor || impColor->type != JS_STR || !impNormal || impNormal->type != JS_STR) return 0;
    m->impostorColor = load_texture(lib, impColor->str, 1);
    m->impostorNormal = m->impostorColor ? load_texture(lib, impNormal->str, 0) : 0;
    if (!m->impostorColor || !m->impostorNormal) return 0;
    MaterialTexture *mats = calloc((size_t)(materials->n > 0 ? materials->n : 1), sizeof *mats);
    if (!mats) return 0;
    float foliage[3] = { 0, 0, 0 }, bark[3] = { 0, 0, 0 }, nf = 0, nb = 0;
    for (int i = 0; i < materials->n; i++) {
        const Js *mt = &materials->kids[i];
        const char *name = mt->key ? mt->key : "";
        const Js *fol = json_get(mt, "foliage");
        int isFoliage = !bark_name(name) && fol && fol->type == JS_BOOL && fol->num != 0;
        const Js *tex = json_get(mt, "texture");
        mats[i].name = name;
        mats[i].foliage = isFoliage;
        mats[i].texture = tex && tex->type == JS_STR ? load_texture(lib, tex->str, isFoliage) : 0;
        const Js *mean = json_get(mt, "mean");
        float c[3] = { 0.5f, 0.5f, 0.5f };
        if (mean && mean->type == JS_ARR && mean->n >= 3) for (int k = 0; k < 3; k++) c[k] = (float)mean->kids[k].num;
        float weight = num(json_get(mt, "coverage"));
        if (weight < 0.01f) weight = 0.01f;
        if (isFoliage) { for (int k = 0; k < 3; k++) foliage[k] += c[k] * weight; nf += weight; }
        else { for (int k = 0; k < 3; k++) bark[k] += c[k] * weight; nb += weight; }
    }
    float *distances = NULL;
    int ndist = 0, ok = 1;
    for (int l = 0; l < 2 && ok; l++) {
        const Js *file = &lodFiles->kids[l];
        char path[1400];
        snprintf(path, sizeof path, "%s/%s", lib->folder, file->type == JS_STR ? file->str : "");
        HleGlbModel glb;
        const char *error = NULL;
        if (file->type != JS_STR || hle_glb_read(path, &glb, &error) != 0) { ok = 0; break; }
        m->parts[l] = calloc((size_t)(glb.nprimitives > 0 ? glb.nprimitives : 1), sizeof(HleTreeModelPart));
        if (!m->parts[l]) { hle_glb_free(&glb); ok = 0; break; }
        int tris = 0;
        /* bark first, then the cut-out foliage */
        for (int pass = 0; pass < 2; pass++)
            for (int k = 0; k < glb.nprimitives; k++) {
                const HleGlbPrimitive *g = &glb.primitives[k];
                const MaterialTexture *mt = NULL;
                for (int i = 0; i < materials->n && g->material; i++) if (strcmp(mats[i].name, g->material) == 0) { mt = &mats[i]; break; }
                int isFoliage = mt ? mt->foliage : 0;
                if (isFoliage != pass) continue;
                HleTreeModelPart *p = &m->parts[l][m->nparts[l]++];
                p->count = g->indices ? g->indexCount : g->vertexCount;
                p->texture = mt ? mt->texture : 0;
                p->foliage = isFoliage;
                tris += p->count / 3;
                if (lib->gl) {
                    glGenBuffers(1, &p->vbo);
                    glBindBuffer(GL_ARRAY_BUFFER, p->vbo);
                    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(HleGlbVertex) * (size_t)(g->vertexCount > 0 ? g->vertexCount : 1)), g->vertices, GL_STATIC_DRAW);
                    glBindBuffer(GL_ARRAY_BUFFER, 0);
                    if (g->indices) {   /* (WebGL fixes a buffer's kind at its first binding: an element array from the start; no vertex
                                         * array bound, whose element binding this would change) */
                        glBindVertexArray(0);
                        glGenBuffers(1, &p->ibo);
                        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, p->ibo);
                        glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint32_t) * (size_t)(g->indexCount > 0 ? g->indexCount : 1)), g->indices, GL_STATIC_DRAW);
                        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
                    }
                } else {
                    p->ibo = g->indices ? 1 : 0;
                }
                /* the crown's visible radius, from LOD0's foliage vertices */
                if (l == 0 && isFoliage && g->vertexCount > 0) {
                    int n = g->vertexCount, step = n / 2000 > 1 ? n / 2000 : 1;
                    float *grown = realloc(distances, sizeof(float) * (size_t)(ndist + n / step + 1));
                    if (!grown) { ok = 0; break; }
                    distances = grown;
                    for (int v = 0; v < n; v += step) {
                        float x = g->vertices[v].px, z = g->vertices[v].pz;
                        distances[ndist++] = sqrtf(x * x + z * z);
                    }
                }
            }
        m->triangles[l] = tris;
        hle_glb_free(&glb);
    }
    if (ok) {
        qsort(distances, (size_t)ndist, sizeof(float), compare_float);
        m->radius = num(json_get(e, "radius"));
        if (m->radius < 0.05f) m->radius = 0.05f;
        m->crownRadius = ndist == 0 ? m->radius : distances[ndist * 85 / 100];
        if (m->crownRadius < 0.05f) m->crownRadius = 0.05f;
        m->crownBottom = num(json_get(e, "crown_bottom"));
        m->impostorSize = num(json_get(imp, "size"));
        if (m->impostorSize < 0.1f) m->impostorSize = 0.1f;
        m->impostorBottom = num(json_get(imp, "bottom"));
        m->mixed = 1;
        for (int k = 0; k < m->nparts[0]; k++) if (!m->parts[0][k].foliage) m->mixed = 0;
        static const float defaultFoliage[3] = { 0.3f, 0.45f, 0.2f }, defaultBark[3] = { 0.35f, 0.27f, 0.2f };
        for (int k = 0; k < 3; k++) {
            m->foliageMean[k] = nf > 0 ? foliage[k] / nf : defaultFoliage[k];
            m->barkMean[k] = nb > 0 ? bark[k] / nb : defaultBark[k];
        }
    }
    /* material textures no part uses */
    for (int i = 0; i < materials->n && lib->gl; i++) {
        int used = 0;
        for (int l = 0; l < 2; l++) for (int k = 0; k < m->nparts[l]; k++) if (m->parts[l][k].texture == mats[i].texture) used = 1;
        if ((!used || !ok) && mats[i].texture) glDeleteTextures(1, &mats[i].texture);
    }
    free(mats);
    free(distances);
    return ok;
}

HleTreeModel *hle_tree_model(HleTreeModelLibrary *lib, int k)
{
    if (!lib || k < 0 || k >= lib->nmodels) return NULL;
    HleTreeModel *m = &lib->models[k];
    if (m->state == 0) {
        m->state = load_model(lib, m) ? 1 : -1;
        if (m->state < 0) {
            model_release(lib, m);
            fprintf(stderr, "[trees] %s: model %s did not load\n", lib->folder, m->id);
        }
    }
    return m->state > 0 ? m : NULL;
}

/* ---- GL: the model trees' draws ---- */

#ifndef APIENTRYP
#define APIENTRYP *
#endif
typedef void (APIENTRYP ModelAttribDivisorProc)(GLuint index, GLuint divisor);
typedef void (APIENTRYP ModelDrawArraysInstancedProc)(GLenum mode, GLint first, GLsizei count, GLsizei instances);
typedef void (APIENTRYP ModelDrawElementsInstancedProc)(GLenum mode, GLsizei count, GLenum type, const void *indices, GLsizei instances);
static ModelAttribDivisorProc model_glVertexAttribDivisor;
static ModelDrawArraysInstancedProc model_glDrawArraysInstanced;
static ModelDrawElementsInstancedProc model_glDrawElementsInstanced;

enum { MODEL_ATTRIB_FIRST_INSTANCE = 3, MODEL_INSTANCE_ATTRIBS = 8 };

#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif

/* the model trees' GL objects and programs, made on first use; 0 = they cannot be drawn here */
static int models_gl_ready(HleRenderer *r)
{
    HleForest *F = &r->forest;
    if (F->modelFailed) return 0;
    if (F->modelVao) return 1;
#ifdef __EMSCRIPTEN__
    model_glVertexAttribDivisor = glVertexAttribDivisor;
    model_glDrawArraysInstanced = glDrawArraysInstanced;
    model_glDrawElementsInstanced = glDrawElementsInstanced;
#else
    model_glVertexAttribDivisor = (ModelAttribDivisorProc)SDL_GL_GetProcAddress("glVertexAttribDivisor");
    model_glDrawArraysInstanced = (ModelDrawArraysInstancedProc)SDL_GL_GetProcAddress("glDrawArraysInstanced");
    model_glDrawElementsInstanced = (ModelDrawElementsInstancedProc)SDL_GL_GetProcAddress("glDrawElementsInstanced");
#endif
    int ok = model_glVertexAttribDivisor && model_glDrawArraysInstanced && model_glDrawElementsInstanced;
    for (int i = 0; i < 2 && ok; i++)
        for (int l = 0; l < 2 && ok; l++) {
            F->modelProg[i][l] = hle_shaders_tree_model_program(i, l);
            ok = F->modelProg[i][l] != 0;
            if (!ok) break;
            F->modelPartLoc[i][l] = glGetUniformLocation(F->modelProg[i][l], "u_part");
            F->modelLookLoc[i][l][0] = glGetUniformLocation(F->modelProg[i][l], "u_viewKick");
            F->modelLookLoc[i][l][1] = glGetUniformLocation(F->modelProg[i][l], "u_viewJitter");
        }
    if (ok) ok = (F->modelShadowProg = hle_shaders_tree_model_shadow_program()) != 0;
    for (int l = 0; l < 2 && ok; l++) {
        ok = (F->understoryProg[l] = hle_shaders_understory_program(l)) != 0;
        if (!ok) break;
        F->understoryLookLoc[l][0] = glGetUniformLocation(F->understoryProg[l], "u_viewKick");
        F->understoryLookLoc[l][1] = glGetUniformLocation(F->understoryProg[l], "u_viewJitter");
        F->understoryLookLoc[l][2] = glGetUniformLocation(F->understoryProg[l], "u_viewMotion");
    }
    if (!ok) {
        fprintf(stderr, "[hle] model trees unavailable (programs or entry points missing): the volumetric trees are drawn\n");
        F->modelFailed = 1;
        return 0;
    }
    F->modelShadowLightLoc = glGetUniformLocation(F->modelShadowProg, "u_light");
    glGenVertexArrays(1, &F->modelVao);
    glGenVertexArrays(1, &F->impostorVao);
    glGenBuffers(1, &F->modelInstanceVbo);
    GLuint vaos[2] = { F->modelVao, F->impostorVao };
    for (int v = 0; v < 2; v++) {
        glBindVertexArray(vaos[v]);
        if (v == 0) for (GLuint a = 0; a < MODEL_ATTRIB_FIRST_INSTANCE; a++) glEnableVertexAttribArray(a);
        for (GLuint a = 0; a < MODEL_INSTANCE_ATTRIBS; a++) {
            glEnableVertexAttribArray(MODEL_ATTRIB_FIRST_INSTANCE + a);
            model_glVertexAttribDivisor(MODEL_ATTRIB_FIRST_INSTANCE + a, 1);
        }
    }
    glBindVertexArray(0);
    /* trilinear, repeat, 8x anisotropic where the driver has it (RHLEForest.modelSampler) */
    glGenSamplers(1, &F->modelSampler);
    glSamplerParameteri(F->modelSampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glSamplerParameteri(F->modelSampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glSamplerParameteri(F->modelSampler, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glSamplerParameteri(F->modelSampler, GL_TEXTURE_WRAP_T, GL_REPEAT);
    if (r->maxAnisotropy > 0) glSamplerParameterf(F->modelSampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, r->maxAnisotropy < 8 ? r->maxAnisotropy : 8);
    static const uint8_t white[4] = { 255, 255, 255, 255 };
    glGenTextures(1, &F->whiteTexture);
    glBindTexture(GL_TEXTURE_2D, F->whiteTexture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    return 1;
}

void hle_forest_models_upload(HleRenderer *r)
{
    HleForest *F = &r->forest;
    if (F->nmodelInstances == 0 || !models_gl_ready(r)) return;
    glBindBuffer(GL_ARRAY_BUFFER, F->modelInstanceVbo);
    size_t bytes = sizeof(HleTreeModelInstance) * (size_t)F->nmodelInstances;
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)bytes, NULL, GL_STREAM_DRAW);   /* orphan */
    glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)bytes, F->modelInstances);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

static void instance_attributes(const HleForest *F, int firstInstance)
{
    glBindBuffer(GL_ARRAY_BUFFER, F->modelInstanceVbo);
    size_t first = sizeof(HleTreeModelInstance) * (size_t)firstInstance;   /* no base instance in WebGL 2 */
    for (GLuint a = 0; a < MODEL_INSTANCE_ATTRIBS; a++)
        glVertexAttribPointer(MODEL_ATTRIB_FIRST_INSTANCE + a, 4, GL_FLOAT, GL_FALSE, (GLsizei)sizeof(HleTreeModelInstance),
                              (const void *)(first + a * 4 * sizeof(float)));
}

/* Draw a plan's model trees (RHLERenderer.drawTreeModels): per batch the meshes' parts (LOD0 / LOD1) or the impostor quads,
 * instanced, with the bound draw uniforms (fog, alpha path, blender, look targets) and the plan's ForestU (binding 1); in the look's
 * shadow pass the meshes only, depth from the sun. */
void hle_forest_draw_models(HleRenderer *r, const HleForestPlan *plan)
{
    HleForest *F = &r->forest;
    if (plan->nmodelBatches == 0 || F->nmodelInstances == 0 || !F->library || !models_gl_ready(r)) return;
    const int look = r->pass.pass == HLE_PASS_LOOK_SCENE, shadow = r->pass.pass == HLE_PASS_LOOK_SHADOW;
    glBindSampler(0, F->modelSampler);
    glBindSampler(1, F->modelSampler);
    GLuint bound = 0;
    for (int b = 0; b < plan->nmodelBatches; b++) {
        const HleTreeModelBatch *batch = &F->modelBatches[plan->firstModelBatch + b];
        const HleTreeModel *m = &F->library->models[batch->model];
        int impostor = batch->level >= 2;
        /* shadows from the meshes (LOD0 / LOD1) only: an impostor is a far tree whose shadow covers a few texels of the map */
        if (shadow && (impostor || batch->shadowCount == 0)) continue;
        const int instances = shadow ? batch->shadowCount : batch->instanceCount;
        GLuint prog = shadow ? F->modelShadowProg : F->modelProg[impostor][look];
        if (prog != bound) {
            glUseProgram(prog);
            if (shadow) glUniformMatrix4fv(F->modelShadowLightLoc, 1, GL_FALSE, r->pass.light);
            else if (look) {
                glUniform4fv(F->modelLookLoc[impostor][look][0], 1, r->pass.kick);
                glUniform4fv(F->modelLookLoc[impostor][look][1], 1, r->pass.jitter);
            }
            bound = prog;
        }
        if (impostor) {
            float part[4] = { 1, m->mixed ? 1.0f : 0.0f, m->impostorSize, m->impostorBottom };
            glUniform4fv(F->modelPartLoc[1][look], 1, part);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, m->impostorColor);
            glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, m->impostorNormal);
            glBindVertexArray(F->impostorVao);
            instance_attributes(F, batch->firstInstance);
            model_glDrawArraysInstanced(GL_TRIANGLES, 0, 6, batch->instanceCount);
            r->stats.triangles += 2 * batch->instanceCount;
            continue;
        }
        glBindVertexArray(F->modelVao);
        instance_attributes(F, batch->firstInstance);
        for (int k = 0; k < m->nparts[batch->level]; k++) {
            const HleTreeModelPart *p = &m->parts[batch->level][k];
            if (!shadow) {
                float part[4] = { p->foliage ? 1.0f : 0.0f, 0, m->mixed ? 1.0f : 0.0f, 0 };
                glUniform4fv(F->modelPartLoc[0][look], 1, part);
            }
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, p->texture ? p->texture : F->whiteTexture);
            const GLsizei stride = (GLsizei)sizeof(HleGlbVertex);   /* position, normal, uv (HleGlbVertex) */
            glBindBuffer(GL_ARRAY_BUFFER, p->vbo);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (const void *)0);
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, (const void *)12);
            glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, (const void *)24);
            if (p->ibo) {
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, p->ibo);
                model_glDrawElementsInstanced(GL_TRIANGLES, p->count, GL_UNSIGNED_INT, (const void *)0, instances);
            } else {
                model_glDrawArraysInstanced(GL_TRIANGLES, 0, p->count, instances);
            }
            r->stats.triangles += p->count / 3 * instances;
        }
    }
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glActiveTexture(GL_TEXTURE0);
}

/* a wall's strip cut down to the dark understory at its model trees' feet (the frame's vertices, the draw-list vertex program) */
void hle_forest_draw_understory(HleRenderer *r, const HleForestPlan *plan)
{
    HleForest *F = &r->forest;
    if (!models_gl_ready(r)) return;
    const int look = r->pass.pass == HLE_PASS_LOOK_SCENE;
    glUseProgram(F->understoryProg[look]);
    if (look) {
        float motion[4] = { 0, 0, r->pass.prevVbo && r->pass.prevVerts ? 1.0f : 0.0f, 0 };
        glUniform4fv(F->understoryLookLoc[look][0], 1, r->pass.kick);
        glUniform4fv(F->understoryLookLoc[look][1], 1, r->pass.jitter);
        glUniform4fv(F->understoryLookLoc[look][2], 1, motion);
    }
    glBindVertexArray(r->vao);
    glBindBuffer(GL_ARRAY_BUFFER, r->vbo);
    glDrawArrays(GL_TRIANGLES, (GLint)plan->first, (GLsizei)plan->n);
    r->stats.triangles += (int)plan->n / 3;
}

void hle_forest_models_free(HleForest *F)
{
    hle_tree_models_free(F->library);
    F->library = NULL;
    for (int i = 0; i < 2; i++) {
        for (int l = 0; l < 2; l++) if (F->modelProg[i][l]) glDeleteProgram(F->modelProg[i][l]);
        if (F->understoryProg[i]) glDeleteProgram(F->understoryProg[i]);
    }
    if (F->modelShadowProg) glDeleteProgram(F->modelShadowProg);
    if (F->modelVao) glDeleteVertexArrays(1, &F->modelVao);
    if (F->impostorVao) glDeleteVertexArrays(1, &F->impostorVao);
    if (F->modelInstanceVbo) glDeleteBuffers(1, &F->modelInstanceVbo);
    if (F->modelSampler) glDeleteSamplers(1, &F->modelSampler);
    if (F->whiteTexture) glDeleteTextures(1, &F->whiteTexture);
    for (int k = 0; k < F->nwallTreeColumns; k++) free(F->wallTreeColumns[k].trees);
    free(F->wallTreeColumns);
    free(F->wallSides); free(F->palettes); free(F->modelInstances); free(F->modelBatches);
    free(F->resources); free(F->pack);
}
