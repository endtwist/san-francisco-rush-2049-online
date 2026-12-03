/* render2/src/r2_cars.c — what the cars bring besides their bodies: the host's meshes (the game's own wheels, render2_mesh) placed
 * each frame (render2_set_parts), and the cars' lights: the headlights (spot lights, no shadows) and the tail and brake lights (small
 * red point lights; the body's tail-light materials glow with them, or, on a body without any, two light cards at its rear), placed
 * from the body model's bounds (the pack's car models: x across, y up, the rear at -z). */
#include "r2_internal.h"
#include "r2_math.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* a model from in-memory triangles: vertex i of part p is vertices[first + i]; one material and image per part */
static int model_from_parts(R2Model *m, int nv, int nparts)
{
    memset(m, 0, sizeof *m);
    m->vertices = calloc((size_t)nv, sizeof *m->vertices);
    m->indices = malloc(sizeof *m->indices * (size_t)nv);
    m->primitives = calloc((size_t)nparts, sizeof *m->primitives);
    m->materials = calloc((size_t)nparts, sizeof *m->materials);
    m->textures = calloc((size_t)nparts, sizeof *m->textures);
    m->images = calloc((size_t)nparts, sizeof *m->images);
    if (!m->vertices || !m->indices || !m->primitives || !m->materials || !m->textures || !m->images) { r2_model_free(m); return 0; }
    m->nvertices = (uint32_t)nv; m->nindices = (uint32_t)nv;
    m->nprimitives = m->nmaterials = m->ntextures = m->nimages = nparts;
    for (int i = 0; i < nv; i++) m->indices[i] = (uint32_t)i;
    for (int k = 0; k < 3; k++) { m->lo[k] = 1e30f; m->hi[k] = -1e30f; }
    return 1;
}

static void default_material(R2Material *mt, const char *name)
{
    memset(mt, 0, sizeof *mt);
    snprintf(mt->name, sizeof mt->name, "%s", name);
    for (int k = 0; k < 4; k++) mt->baseColor[k] = 1;
    mt->roughness = 0.7f;
    mt->normalScale = 1; mt->occlusionStrength = 1; mt->alphaCutoff = 0.5f;
    mt->baseColorTexture = mt->metallicRoughnessTexture = mt->normalTexture = mt->occlusionTexture = mt->emissiveTexture = -1;
    mt->paintImage = -1;
    mt->doubleSided = 1;
}

int render2_mesh(R2Renderer *r, const uint8_t *blob, size_t length, int kind)
{
    if (r->nmeshes >= R2_MAX_MESHES || length < 12 || memcmp(blob, "R2MS", 4)) return -1;
    uint32_t nv = rd32(blob + 4), nparts = rd32(blob + 8);
    if (nv == 0 || nparts == 0 || nparts > 64 || nv > (1u << 20)) return -1;
    size_t at = 12 + (size_t)nv * 32;
    const uint8_t *parts = blob + at;
    at += (size_t)nparts * 20;
    if (at > length) return -1;
    R2GpuModel *g = &r->meshes[r->nmeshes];
    memset(g, 0, sizeof *g);
    snprintf(g->path, sizeof g->path, "mesh %d", r->nmeshes);
    R2Model *m = &g->model;
    if (!model_from_parts(m, (int)nv, (int)nparts)) return -1;
    for (uint32_t i = 0; i < nv; i++) {
        const uint8_t *src = blob + 12 + (size_t)i * 32;
        R2Vertex *v = &m->vertices[i];
        memcpy(v->position, src, 12); memcpy(v->normal, src + 12, 12); memcpy(v->uv0, src + 24, 8);
        v->tangent[3] = 1;
        for (int k = 0; k < 3; k++) { m->lo[k] = fminf(m->lo[k], v->position[k]); m->hi[k] = fmaxf(m->hi[k], v->position[k]); }
    }
    for (uint32_t p = 0; p < nparts; p++) {
        const uint8_t *q = parts + (size_t)p * 20;
        uint32_t first = rd32(q), count = rd32(q + 4), w = rd32(q + 8), h = rd32(q + 12), flags = rd32(q + 16);
        size_t texels = (size_t)w * h * 4;
        if (first + count > nv || w == 0 || h == 0 || w > 4096 || h > 4096 || at + texels > length) { r2_model_free(m); return -1; }
        R2Primitive *pr = &m->primitives[p];
        pr->firstIndex = first; pr->indexCount = count; pr->material = (int)p;
        for (int k = 0; k < 3; k++) { pr->lo[k] = 1e30f; pr->hi[k] = -1e30f; }
        for (uint32_t i = first; i < first + count; i++)
            for (int k = 0; k < 3; k++) { pr->lo[k] = fminf(pr->lo[k], m->vertices[i].position[k]); pr->hi[k] = fmaxf(pr->hi[k], m->vertices[i].position[k]); }
        R2Image *im = &m->images[p];
        im->rgba = malloc(texels);
        if (!im->rgba) { r2_model_free(m); return -1; }
        memcpy(im->rgba, blob + at, texels);
        im->width = (int)w; im->height = (int)h;
        /* cut-out alpha: some texels clear, most not (a texture whose alpha the game does not use reads clear throughout) */
        size_t clear = 0;
        for (size_t t = 3; t < texels; t += 4) clear += im->rgba[t] < 128;
        int cutout = clear > 0 && clear * 10 < (texels / 4) * 9;
        R2_LOG("mesh %d part %u: %ux%u texels, %.0f%% clear%s, bounds %.1f %.1f %.1f .. %.1f %.1f %.1f", r->nmeshes, p, w, h,
               100.0 * (double)clear / (double)(texels / 4), cutout ? " (cut out)" : "", m->lo[0], m->lo[1], m->lo[2], m->hi[0], m->hi[1], m->hi[2]);
        at += texels;
        m->textures[p].image = (int)p;
        m->textures[p].clampU = (flags & 1) != 0; m->textures[p].clampV = (flags & 2) != 0;
        R2Material *mt = &m->materials[p];
        default_material(mt, "host mesh");
        mt->baseColorTexture = (int)p;
        mt->alphaMode = cutout ? R2_ALPHA_MASK : R2_ALPHA_OPAQUE;
        mt->shading = kind;
    }
    if (r2_model_upload(r, g) != 0) { r2_model_release(g); return -1; }
    return r->nmeshes++;
}

void render2_set_parts(R2Renderer *r, const R2Part *parts, int count)
{
    if (count > R2_MAX_PARTS) count = R2_MAX_PARTS;
    float prev[R2_MAX_PARTS][16];
    int prevMesh[R2_MAX_PARTS], nprev = r->nparts;
    for (int i = 0; i < nprev; i++) { memcpy(prev[i], r->objectModel[R2_OBJECT_PARTS + i], sizeof prev[i]); prevMesh[i] = r->partState[i].mesh; }
    for (int i = 0; i < count; i++) {
        /* last frame's place: the same mesh's part nearest this one (within 2 m), else this frame's (no motion) */
        const float *w = parts[i].world, *best = w;
        float bestD = 4.0f;
        for (int k = 0; k < nprev; k++) {
            if (prevMesh[k] != parts[i].mesh) continue;
            float dx = prev[k][12] - w[12], dy = prev[k][13] - w[13], dz = prev[k][14] - w[14], d = dx * dx + dy * dy + dz * dz;
            if (d < bestD) { bestD = d; best = prev[k]; }
        }
        memcpy(r->objectPrevModel[R2_OBJECT_PARTS + i], best, sizeof(float) * 16);
        memcpy(r->objectModel[R2_OBJECT_PARTS + i], w, sizeof(float) * 16);
        r->partState[i] = parts[i];
    }
    r->nparts = count;
    static int logged;
    if (count && !logged) {
        logged = 1;
        const float *w = parts[0].world;
        R2_LOG("parts: %d, the first (mesh %d) at %.2f %.2f %.2f, scale %.4f; car 0 at %.2f %.2f %.2f", count, parts[0].mesh, w[12], w[13], w[14],
               sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]), r->ncars ? r->carState[0].world[12] : 0, r->ncars ? r->carState[0].world[13] : 0,
               r->ncars ? r->carState[0].world[14] : 0);
    }
}

/* ---------------------------------------------------------------- the cars' lights */

void r2_cars_init(R2Renderer *r)
{
    /* the light card: a unit box (-0.5..0.5), 36 vertices, one white texel */
    R2GpuModel *g = &r->cardModel;
    memset(g, 0, sizeof *g);
    snprintf(g->path, sizeof g->path, "light card");
    R2Model *m = &g->model;
    if (!model_from_parts(m, 36, 1)) return;
    static const int faces[6][4][3] = {
        { { 1, 0, 0 }, { 1, 1, 0 }, { 1, 1, 1 }, { 1, 0, 1 } }, { { 0, 0, 1 }, { 0, 1, 1 }, { 0, 1, 0 }, { 0, 0, 0 } },
        { { 0, 1, 0 }, { 0, 1, 1 }, { 1, 1, 1 }, { 1, 1, 0 } }, { { 0, 0, 1 }, { 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 1 } },
        { { 0, 0, 1 }, { 1, 0, 1 }, { 1, 1, 1 }, { 0, 1, 1 } }, { { 1, 0, 0 }, { 0, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 } },
    };
    static const float normals[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    static const int corner[6] = { 0, 1, 2, 0, 2, 3 };
    for (int f = 0; f < 6; f++)
        for (int c = 0; c < 6; c++) {
            R2Vertex *v = &m->vertices[f * 6 + c];
            for (int k = 0; k < 3; k++) { v->position[k] = (float)faces[f][corner[c]][k] - 0.5f; v->normal[k] = normals[f][k]; }
            v->tangent[3] = 1;
        }
    for (int k = 0; k < 3; k++) { m->lo[k] = -0.5f; m->hi[k] = 0.5f; }
    R2Primitive *pr = &m->primitives[0];
    pr->firstIndex = 0; pr->indexCount = 36; pr->material = 0;
    for (int k = 0; k < 3; k++) { pr->lo[k] = -0.5f; pr->hi[k] = 0.5f; }
    m->images[0].rgba = malloc(4);
    if (m->images[0].rgba) memset(m->images[0].rgba, 255, 4);
    m->images[0].width = m->images[0].height = 1;
    m->textures[0].image = 0;
    default_material(&m->materials[0], "light card");
    m->materials[0].baseColorTexture = 0;
    m->materials[0].shading = R2_SHADING_LIGHT_CARD;
    r2_model_upload(r, g);
}

/* a light in the car's model space (position, direction) into the world */
static R2GpuLight *car_light(R2Renderer *r, const float world[16], const float p[3], const float dir[3], const float radiance[3], int spot,
                             float outerDeg, float innerDeg)
{
    if (r->nlights >= R2_MAX_LIGHTS) return NULL;
    R2GpuLight *l = &r->lights[r->nlights++];
    memset(l, 0, sizeof *l);
    m4_point(world, p, l->position);
    m4_vector(world, dir, l->direction);
    v3_normalize(l->direction);
    memcpy(l->radiance, radiance, sizeof l->radiance);
    l->kind = spot ? 1u : 0u;
    float cosOuter = cosf(outerDeg * 0.0174533f), cosInner = cosf(innerDeg * 0.0174533f);
    l->spotScale = 1.0f / fmaxf(cosInner - cosOuter, 1e-3f);
    l->spotOffset = -cosOuter * l->spotScale;
    float peak = fmaxf(radiance[0], fmaxf(radiance[1], radiance[2]));
    l->range = sqrtf(peak / fmaxf(r->lightThreshold, 1e-6f));
    l->radius = 0.05f;
    l->pad0 = 0;   /* no shadow map: the baked atlas holds the static world's lights only */
    return l;
}

static void add_card(R2Renderer *r, const float world[16], const float centre[3], const float size[3], const float color[3], float emission)
{
    if (r->ncards >= R2_MAX_CARS * R2_CAR_CARDS) return;
    float local[16], placed[16];
    m4_identity(local);
    local[0] = size[0]; local[5] = size[1]; local[10] = size[2];
    local[12] = centre[0]; local[13] = centre[1]; local[14] = centre[2];
    m4_mul(world, local, placed);
    int i = r->ncards++;
    float *slot = r->objectModel[R2_OBJECT_CARDS + i];
    memcpy(r->objectPrevModel[R2_OBJECT_CARDS + i], r->historyValid ? slot : placed, sizeof(float) * 16);
    memcpy(slot, placed, sizeof placed);
    memcpy(r->cardColor[i], color, 3 * sizeof(float));
    r->cardColor[i][3] = emission;
}

/* ---------------------------------------------------------------- the ground under the cars */

enum { GROUND_CELL = 2 };

static void ground_build(R2Renderer *r)
{
    const R2Model *m = &r->world.model;
    r->groundBuilt = 1;
    if (!m->nindices) return;
    float x0 = m->lo[0], z0 = m->lo[2];
    int w = (int)((m->hi[0] - x0) / GROUND_CELL) + 1, h = (int)((m->hi[2] - z0) / GROUND_CELL) + 1;
    if (w <= 0 || h <= 0 || (long)w * h > 4000000) return;
    uint32_t *count = calloc((size_t)w * h + 1, sizeof *count);
    if (!count) return;
    uint32_t ntris = m->nindices / 3, total = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t t = 0; t < ntris; t++) {
            const float *a = m->vertices[m->indices[3 * t]].position, *b = m->vertices[m->indices[3 * t + 1]].position,
                        *c = m->vertices[m->indices[3 * t + 2]].position;
            float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] }, n[3];
            v3_cross(e1, e2, n);
            float l = v3_length(n);
            if (l < 1e-8f || fabsf(n[1]) / l < 0.5f) continue;   /* ground: within 60 degrees of level (either winding) */
            int i0 = (int)((fminf(a[0], fminf(b[0], c[0])) - x0) / GROUND_CELL), i1 = (int)((fmaxf(a[0], fmaxf(b[0], c[0])) - x0) / GROUND_CELL);
            int j0 = (int)((fminf(a[2], fminf(b[2], c[2])) - z0) / GROUND_CELL), j1 = (int)((fmaxf(a[2], fmaxf(b[2], c[2])) - z0) / GROUND_CELL);
            for (int j = j0 < 0 ? 0 : j0; j <= j1 && j < h; j++)
                for (int i = i0 < 0 ? 0 : i0; i <= i1 && i < w; i++) {
                    size_t cell = (size_t)j * w + i;
                    if (pass == 0) { count[cell + 1]++; total++; }
                    else r->groundTris[r->groundStart[cell] + count[cell]++] = t;
                }
        }
        if (pass == 0) {
            r->groundStart = malloc(sizeof *r->groundStart * ((size_t)w * h + 1));
            r->groundTris = malloc(sizeof *r->groundTris * (total + 1));
            if (!r->groundStart || !r->groundTris) { free(count); free(r->groundStart); free(r->groundTris); r->groundStart = r->groundTris = NULL; return; }
            r->groundStart[0] = 0;
            for (size_t c = 0; c < (size_t)w * h; c++) r->groundStart[c + 1] = r->groundStart[c] + count[c + 1];
            memset(count, 0, sizeof *count * ((size_t)w * h + 1));
        }
    }
    free(count);
    r->groundW = w; r->groundH = h; r->groundX0 = x0; r->groundZ0 = z0;
    R2_LOG("ground: %u triangle references in %d x %d cells of %d m", total, w, h, GROUND_CELL);
}

/* the highest ground at (x, z) at most `top` high; 0 when there is none */
static int ground_height(const R2Renderer *r, float x, float z, float top, float *out)
{
    if (!r->groundStart) return 0;
    int i = (int)((x - r->groundX0) / GROUND_CELL), j = (int)((z - r->groundZ0) / GROUND_CELL);
    if (i < 0 || j < 0 || i >= r->groundW || j >= r->groundH) return 0;
    size_t cell = (size_t)j * r->groundW + i;
    const R2Model *m = &r->world.model;
    int found = 0;
    float best = -1e30f;
    for (uint32_t k = r->groundStart[cell]; k < r->groundStart[cell + 1]; k++) {
        uint32_t t = r->groundTris[k];
        const float *a = m->vertices[m->indices[3 * t]].position, *b = m->vertices[m->indices[3 * t + 1]].position,
                    *c = m->vertices[m->indices[3 * t + 2]].position;
        float d = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2]);
        if (fabsf(d) < 1e-9f) continue;
        float u = ((b[2] - c[2]) * (x - c[0]) + (c[0] - b[0]) * (z - c[2])) / d;
        float v = ((c[2] - a[2]) * (x - c[0]) + (a[0] - c[0]) * (z - c[2])) / d;
        if (u < 0 || v < 0 || u + v > 1) continue;
        float y = u * a[1] + v * b[1] + (1 - u - v) * c[1];
        if (y <= top && y > best) { best = y; found = 1; }
    }
    if (found) *out = best;
    return found;
}

/* the cars onto the rebuilt ground: the game puts them on the N64 road, whose height differs from the rebuilt street's here and there
 * (a crest, a kerb): a body (with its wheels and parts) is lifted out of the ground under it, or let down onto it when it hovers a
 * little; a car well above the ground (a jump) keeps its height. */
static void cars_to_ground(R2Renderer *r)
{
    if (!r->groundBuilt && r->world.ready) ground_build(r);
    for (int i = 0; i < r->ncars; i++) {
        R2Car *c = &r->carState[i];
        if (c->model < 0 || c->model >= r->ncarModels || !r->cars[c->model].ready || !strstr(r->cars[c->model].path, "FRAME1")) continue;
        const R2Model *bm = &r->cars[c->model].model;
        float *w = r->objectModel[1 + i];
        float centre[3] = { w[12], w[13], w[14] };
        /* the body's lowest point and its wheels' */
        float bottom = 1e30f;
        for (int k = 0; k < 8; k++) {
            float p[3] = { k & 1 ? bm->hi[0] : bm->lo[0], k & 2 ? bm->hi[1] : bm->lo[1], k & 4 ? bm->hi[2] : bm->lo[2] }, q[3];
            m4_point(w, p, q);
            bottom = fminf(bottom, q[1]);
        }
        for (int k = 0; k < r->nparts; k++) {
            const float *pw = r->objectModel[R2_OBJECT_PARTS + k];
            float dx = pw[12] - centre[0], dz = pw[14] - centre[2];
            if (dx * dx + dz * dz > 9.0f || r->partState[k].mesh < 0 || r->partState[k].mesh >= r->nmeshes) continue;
            const R2Model *pm = &r->meshes[r->partState[k].mesh].model;
            for (int q8 = 0; q8 < 8; q8++) {
                float p[3] = { q8 & 1 ? pm->hi[0] : pm->lo[0], q8 & 2 ? pm->hi[1] : pm->lo[1], q8 & 4 ? pm->hi[2] : pm->lo[2] }, q[3];
                m4_point(pw, p, q);
                bottom = fminf(bottom, q[1]);
            }
        }
        float ground, want = 0;
        if (ground_height(r, centre[0], centre[2], centre[1] + 2.0f, &ground)) {
            float gap = bottom - ground;
            if (gap < 0) want = -gap;                 /* sunk: out of the ground */
            else if (gap < 0.5f) want = -gap;         /* hovering a little: down onto it */
        }
        /* smoothed (no pop over a seam), never left sunk */
        float lift = r->historyValid ? r->carLift[i] + (want - r->carLift[i]) * 0.35f : want;
        if (want > lift) lift = want;
        r->carLift[i] = lift;
        if (lift == 0) continue;
        w[13] += lift; c->world[13] += lift;
        for (int k = 0; k < r->nparts; k++) {   /* its wheels, hood, parts: within 3 m */
            float *pw = r->objectModel[R2_OBJECT_PARTS + k];
            float dx = pw[12] - centre[0], dz = pw[14] - centre[2];
            if (dx * dx + dz * dz <= 9.0f) pw[13] += lift;
        }
        for (int k = 0; k < r->ncars; k++) {   /* the hood of the same car */
            if (k == i) continue;
            float *hw = r->objectModel[1 + k];
            float dx = hw[12] - centre[0], dz = hw[14] - centre[2];
            if (dx * dx + dz * dz <= 4.0f && r->carState[k].model >= 0 && r->carState[k].model < r->ncarModels &&
                !strstr(r->cars[r->carState[k].model].path, "FRAME1")) { hw[13] += lift; r->carState[k].world[13] += lift; }
        }
    }
}

void r2_cars_frame(R2Renderer *r)
{
    cars_to_ground(r);
    r->nlights = r->nstaticLights;
    int cards = 0;
    float prevCards[R2_MAX_CARS * R2_CAR_CARDS][16];
    memcpy(prevCards, r->objectModel[R2_OBJECT_CARDS], sizeof(float) * 16 * (size_t)r->ncards);
    int nprevCards = r->ncards;
    r->ncards = 0;
    for (int i = 0; i < r->ncars; i++) {
        const R2Car *c = &r->carState[i];
        if (c->model < 0 || c->model >= r->ncarModels || !r->cars[c->model].ready) continue;
        const R2GpuModel *g = &r->cars[c->model];
        if (!strstr(g->path, "FRAME1")) continue;   /* the hood is a part of the same car: its body carries the lights */
        const float *lo = g->model.lo, *hi = g->model.hi;
        float half = (hi[0] - lo[0]) * 0.5f, cx = (hi[0] + lo[0]) * 0.5f, height = hi[1] - lo[1], length = hi[2] - lo[2];
        const float *world = c->world;
        float running = c->headlights;   /* at night the tail lights run with the headlights */
        /* tail and brake: a small red point light behind each rear corner */
        for (int side = -1; side <= 1; side += 2) {
            float p[3] = { cx + side * half * 0.6f, lo[1] + height * 0.55f, lo[2] - length * 0.02f }, back[3] = { 0, 0, -1 };
            float red[3] = { 1.0f, 0.05f, 0.025f }, k = 0.25f * running + 2.0f * c->brake;
            if (k <= 0) continue;
            for (int a = 0; a < 3; a++) red[a] *= k;
            car_light(r, world, p, back, red, 0, 90, 60);
        }
        /* headlights: spots ahead, a little down */
        if (c->headlights > 0)
            for (int side = -1; side <= 1; side += 2) {
                float p[3] = { cx + side * half * 0.5f, lo[1] + height * 0.42f, hi[2] - length * 0.08f }, ahead[3] = { 0, -0.1f, 1 };
                float white[3] = { 28.0f * c->headlights, 26.0f * c->headlights, 23.0f * c->headlights };
                car_light(r, world, p, ahead, white, 1, 30, 12);
            }
        /* a body with no tail-light materials: two light cards at its rear */
        if (!g->tailLights && cards + 2 <= R2_MAX_CARS * R2_CAR_CARDS)
            for (int side = -1; side <= 1; side += 2) {
                float centre[3] = { cx + side * half * 0.62f, lo[1] + height * 0.55f, lo[2] + 0.75f }, size[3] = { half * 0.22f, height * 0.07f, 1.5f };
                float red[3] = { 1.0f, 0.04f, 0.02f };
                add_card(r, world, centre, size, red, 1.5f * running + 10.0f * c->brake);
                cards++;
            }
    }
    /* last frame's card places by order (the same cars in the same order, frame to frame) */
    for (int i = 0; i < r->ncards; i++)
        if (i < nprevCards && r->historyValid) memcpy(r->objectPrevModel[R2_OBJECT_CARDS + i], prevCards[i], sizeof(float) * 16);
    int dynamic = r->nlights - r->nstaticLights;
    if (dynamic > 0)
        wgpuQueueWriteBuffer(r->queue, r->lightBuffer, sizeof(R2GpuLight) * (size_t)r->nstaticLights, &r->lights[r->nstaticLights],
                             sizeof(R2GpuLight) * (size_t)dynamic);
}
