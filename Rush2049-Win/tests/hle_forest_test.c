/* Rush2049-Win/tests/hle_forest_test.c — tests of the volumetric forest's CPU code (src/hle_forest.c, no GL context): the generator
 * and hash, the silhouettes and the revolved species meshes, against the numbers the Swift implementation (RHLEForest.swift) gives
 * for the same inputs. The trees must stand in the same places with the same shapes on Metal and GL: the generator and hash
 * exactly, the silhouettes and the meshes' vertex counts exactly, the meshes' checksums to float rounding.
 *
 * The expected numbers come from a small Swift program built with the Swift files of Rush2049-Mac/Sources/RenderHLE that does what
 * main() does here (RHLEForestRandom(12345) ..., RHLETreeSilhouette and RHLETreeMeshBuilder.buildRevolved over the same images),
 * at commit 77e4dedc9 (the leafy trees' art cards at 252ba760e).
 *
 *   Rush2049-Win/tests/run.sh builds and runs it. */
#include "hle_internal.h"
#include "util.h"
#define HLE_FOREST_TEST 1
#include "../src/hle_forest.c"   /* its static functions too (wall_trees, model_instance, ...) */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the GL entry points and the renderer's other files (hle_forest.c's GL code is linked but not called) */
#ifndef __EMSCRIPTEN__
#define RUSH_GL_DEF(type, name) type rgl_##name;
RUSH_GL_FUNCS(RUSH_GL_DEF)
#undef RUSH_GL_DEF
#endif
const uint8_t *hle_frame_pixels(const HleFrame *f, int i, uint32_t *bytes) { (void)f; (void)i; *bytes = 0; return NULL; }
unsigned char *hle_tex_image(HleTexCache *c, int i, const HleFrame *f, int *w, int *h) { (void)c; (void)i; (void)f; *w = *h = 0; return NULL; }
GLuint hle_shaders_tree_program(int look) { (void)look; return 0; }
GLuint hle_shaders_tree_shadow_program(void) { return 0; }
/* the GL 1.1 functions (opengl32 / libGL; never called here) */
void APIENTRY glBindTexture(GLenum target, GLuint texture) { (void)target; (void)texture; }
void APIENTRY glDeleteTextures(GLsizei n, const GLuint *textures) { (void)n; (void)textures; }
void APIENTRY glDrawArrays(GLenum mode, GLint first, GLsizei count) { (void)mode; (void)first; (void)count; }
void APIENTRY glGenTextures(GLsizei n, GLuint *textures) { (void)n; (void)textures; }
void APIENTRY glPixelStorei(GLenum pname, GLint param) { (void)pname; (void)param; }
void APIENTRY glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format,
                           GLenum type, const GLvoid *pixels) { (void)target; (void)level; (void)internalformat; (void)width; (void)height; (void)border; (void)format; (void)type; (void)pixels; }
void APIENTRY glTexParameteri(GLenum target, GLenum pname, GLint param) { (void)target; (void)pname; (void)param; }
GLuint hle_shaders_tree_model_program(int impostor, int look) { (void)impostor; (void)look; return 0; }
GLuint hle_shaders_tree_model_shadow_program(void) { return 0; }
GLuint hle_shaders_understory_program(int look) { (void)look; return 0; }

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint32_t bits(float x) { uint32_t b; memcpy(&b, &x, 4); return b; }

/* a synthetic tree texture w x 2w (w a multiple of 32): a trunk, then a canopy narrowing upward, ragged rows, two stray branch tips
 * in a trunk row; at 64 px a little extra raggedness (a replacement image's own detail) */
static uint8_t *tree_image(int w)
{
    int h = w * 2, k = w / 32;
    uint8_t *px = calloc((size_t)w * (size_t)h * 4, 1);
    if (!px) return NULL;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int gy = y / k, gx = x / k, opaque;
            if (gy < 10) opaque = (gx >= 14 && gx <= 17) || (gy == 6 && (gx == 3 || gx == 28));
            else {
                int half = (int)((float)(64 - gy) * 0.28f) + 1 + (gy % 5 == 0 ? 1 : 0) + (y % 3 == 0 && k > 1 ? 1 : 0);
                opaque = abs(gx - 16) <= half;
            }
            if (opaque) px[((size_t)y * (size_t)w + (size_t)x) * 4 + 3] = 255;
        }
    return px;
}

/* the Swift's numbers for one image: the silhouette, vertex counts per level (every variant), the sum of every float and a
 * position-weighted sum (index % 97 + 1), the canopy */
typedef struct {
    int width, shape;
    float scale, trunkS, trunkRadius, canopyBottom, canopyTop, row20[2], row6[2];
    int counts[3];
    double sum, weighted;
    float canopy[4];
} Expected;

static void check_species(const Expected *e)
{
    uint8_t *px = tree_image(e->width);
    HleTreeSilhouette s;
    CHECK(px && hle_tree_silhouette_from_rgba(&s, px, (size_t)e->width * (size_t)e->width * 8, e->width, e->width * 2, e->scale));
    free(px);
    int r6 = 6 * (int)e->scale;
    printf("scale %g %s: trunk s %g radius %g canopy %g..%g row 20 %g..%g row %d %g..%g\n", e->scale, e->shape == HLE_TREE_PINE ? "pine" : "leafy", s.trunkS, s.trunkRadius, s.canopyBottom, s.canopyTop,
           s.rowMin[20], s.rowMax[20], r6, s.rowMin[r6], s.rowMax[r6]);
    CHECK(s.trunkS == e->trunkS && s.trunkRadius == e->trunkRadius && s.canopyBottom == e->canopyBottom && s.canopyTop == e->canopyTop);
    CHECK(s.rowMin[20] == e->row20[0] && s.rowMax[20] == e->row20[1] && s.rowMin[r6] == e->row6[0] && s.rowMax[r6] == e->row6[1]);
    HleTreeMeshes m;
    CHECK(hle_tree_meshes_build(&m, e->shape, &s, 0x507FA5BC03278EA3ull));
    double sum = 0, weighted = 0;
    for (int i = 0; i < m.nfloats; i++) { sum += m.floats[i]; weighted += (double)m.floats[i] * (double)(i % 97 + 1); }
    int countsOk = 1;
    for (int v = 0; v < HLE_TREE_VARIANTS; v++)
        for (int l = 0; l < HLE_TREE_LEVELS; l++) if (m.count[v][l] != e->counts[l]) countsOk = 0;
    printf("  counts %d,%d,%d sum %.6f weighted %.6f canopy %g %g %g %g\n", m.count[0][0], m.count[0][1], m.count[0][2], sum, weighted,
           m.canopy[0], m.canopy[1], m.canopy[2], m.canopy[3]);
    CHECK(countsOk);
    CHECK(fabs(sum - e->sum) <= 1e-5 * fabs(e->sum));
    CHECK(fabs(weighted - e->weighted) <= 1e-5 * fabs(e->weighted));
    for (int k = 0; k < 4; k++) CHECK(fabsf(m.canopy[k] - e->canopy[k]) <= 1e-4f * fmaxf(1, fabsf(e->canopy[k])));
    free(m.floats);
    hle_tree_silhouette_free(&s);
}

/* ---- the model trees' CPU side (RUSH_TREE_PACK: a models/trees folder), printed as the Swift reference program prints it ---- */
static void f6(char *out, float v) { sprintf(out, "%.6g", v); }
static void mips_level(void *ctx, int k, int w, int h, const uint8_t *px)
{
    char *line = ctx;
    long long a = 0, c = 0;
    for (int i = 0; i < w * h; i++) { a += px[i * 4 + 3]; c += px[i * 4]; }
    sprintf(line + strlen(line), " %d:%dx%d:%lld:%lld", k, w, h, a, c);
}
static uint8_t *colour_image(int w)
{
    int h = w * 2;
    uint8_t *px = calloc((size_t)w * (size_t)h * 4, 1);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int opaque = y < 20 ? (x >= 14 && x <= 17) : abs(x - 16) <= (int)((float)(64 - y) * 0.28f) + 1;
            if (opaque) {
                uint8_t *t = px + ((size_t)y * (size_t)w + (size_t)x) * 4;
                t[0] = (uint8_t)((x * 7 + y * 3) % 200); t[1] = (uint8_t)((x * 3 + y * 5) % 220 + 20); t[2] = (uint8_t)((x + y) % 90); t[3] = 255;
            }
        }
    return px;
}
static ForestVertex wall_vertex(V3 p, float c) { ForestVertex v; memset(&v, 0, sizeof v); v.world = p; v.gameWorld = p; v.rgba[0] = c; v.rgba[1] = c * 0.9f; v.rgba[2] = c * 0.8f; v.rgba[3] = 1; return v; }
static WallQuad wall_quad(V3 a, V3 b, float h, float ta, float tb)
{
    WallQuad q;
    q.bottom[0] = wall_vertex(a, 0.6f); q.bottom[1] = wall_vertex(b, 0.7f);
    q.top[0] = wall_vertex(add3(a, v3(0, h, 0)), 0.9f); q.top[1] = wall_vertex(add3(b, v3(0, h, 0)), 1.0f);
    q.tBottom[0] = q.tBottom[1] = ta; q.tTop[0] = q.tTop[1] = tb;
    q.face = v3(0, 0, -1);   /* drawn toward -z (the test's eye) */
    return q;
}
/* The expected numbers: the Swift reference program (RHLETreeModelLibrary, RHLETreePalette, RHLEForest.modelInstance / wallColumns /
 * wallTrees at 252ba760e) over the test pack's models/trees (34 models). */
static void model_trees(const char *folder)
{
    HleTreeModelLibrary *lib = hle_tree_models_open(folder, 0);
    CHECK(lib != NULL);
    if (!lib) return;
    char a[16][32];
    static const char *ids[6] = { "fir_1", "broad_green04", "forest_tall", "forest_far_1", "palm_a", "broad_stylized01" };
    for (int i = 0; i < 6; i++) {
        HleTreeModel *m = hle_tree_model(lib, hle_tree_model_index(lib, ids[i]));
        if (!m) { printf("model %s nil\n", ids[i]); failures++; continue; }
        f6(a[0], m->radius); f6(a[1], m->crownBottom); f6(a[2], m->crownRadius); f6(a[3], m->impostorSize); f6(a[4], m->impostorBottom);
        for (int k = 0; k < 3; k++) { f6(a[5 + k], m->foliageMean[k]); f6(a[8 + k], m->barkMean[k]); }
        if (i == 0) CHECK(fabsf(m->crownRadius - 0.177193f) < 1e-6f && m->triangles[0] == 6633 && m->triangles[1] == 700 && !m->mixed);
        if (i == 3) CHECK(m->mixed && fabsf(m->crownRadius - 0.120326f) < 1e-6f);
        printf("model %s radius %s crownBottom %s crownRadius %s imp %s %s mixed %d tris %d %d parts %d %d foliage %s %s %s bark %s %s %s\n", ids[i],
               a[0], a[1], a[2], a[3], a[4], m->mixed, m->triangles[0], m->triangles[1], m->nparts[0], m->nparts[1], a[5], a[6], a[7], a[8], a[9], a[10]);
    }
    char path[1400];
    snprintf(path, sizeof path, "%s/fir_1/fir_1_Brunches_Mat.png", folder);
    int w = 0, h = 0;
    unsigned char *img = png_load(path, &w, &h);
    if (img) {
        char line[4096] = "mips";
        hle_tree_mip_chain(img, w, h, 1, mips_level, line);
        printf("%s\n", line);
        CHECK(strstr(line, " 1:256x256:4345786:4324399 ") && strstr(line, " 4:32x32:67862:67779 ") && strstr(line, " 9:1x1:127:67"));   /* the shipped 512 px texture */
        free(img);
    }
    uint8_t *px = colour_image(32);
    HleTreePalette pal, palWall;
    hle_tree_palette(&pal, px, 32, 64, -1);
    hle_tree_palette(&palWall, px, 32, 64, 40);
    free(px);
    CHECK(fabsf(pal.foliage[1] - 0.536915f) < 1e-6f && fabsf(pal.bark[0] - 0.531373f) < 1e-6f && fabsf(palWall.bark[2] - 0.292694f) < 1e-6f);
    const HleTreePalette *ps[2] = { &pal, &palWall };
    for (int i = 0; i < 2; i++) {
        for (int k = 0; k < 3; k++) { f6(a[k], ps[i]->foliage[k]); f6(a[3 + k], ps[i]->bark[k]); }
        printf("palette%s %s %s %s %s %s %s\n", i ? " wall" : "", a[0], a[1], a[2], a[3], a[4], a[5]);
    }
    HleTreeModel *fir = hle_tree_model(lib, hle_tree_model_index(lib, "fir_1"));
    if (fir) {
        HleTreeModelInstance t;
        float bottom[4] = { 0.5f, 0.6f, 0.7f, 1 }, top[4] = { 0.8f, 0.9f, 1, 0.5f };
        model_instance(&t, fir, v3(10, 2, -30), v3(0.1f, 1, 0), 120, 1.2f, 2.5f, 0.25f, &pal, bottom, top);
        const float *v[8] = { t.base, t.axisX, t.axisY, t.axisZ, t.foliage, t.bark, t.colourBottom, t.colourTop };
        printf("instance");
        for (int k = 0; k < 8; k++) {
            for (int c = 0; c < 4; c++) f6(a[c], v[k][c]);
            printf("%s %s %s %s %s", k ? " |" : "", a[0], a[1], a[2], a[3]);
        }
        printf("\n");
    }
    WallQuad quads[4] = { wall_quad(v3(0, 0, 0), v3(300, 0, 0), 200, 64, 32), wall_quad(v3(300, 0, 0), v3(600, 10, 50), 180, 64, 32),
                          wall_quad(v3(0, 200, 0), v3(300, 200, 0), 150, 32, 0), wall_quad(v3(5000, 0, 0), v3(5400, 10, 0), 150, 64, 0) };
    WallQuad columns[4];
    int nc = wall_columns(quads, 4, columns);
    printf("columns %d", nc);
    for (int k = 0; k < nc; k++) { f6(a[0], columns[k].top[0].world.y); f6(a[1], columns[k].tTop[0]); printf(" %s:%s", a[0], a[1]); }
    printf("\n");
    HleForest F;
    memset(&F, 0, sizeof F);
    F.library = lib;
    const HleTreeModelMap *wallIds = hle_tree_models_map(lib, HLE_TREE_MAP_WALLS, 0x18BA175BA2D14107ull);
    const HleTreeModelMap *farIds = hle_tree_models_map(lib, HLE_TREE_MAP_WALLS_FAR, 0x18BA175BA2D14107ull);
    float identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    float M[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    for (int ci = 0; ci < nc; ci++) {
        DrawTrees t;
        memset(&t, 0, sizeof t);
        t.F = &F; t.M = M; t.eye = v3(100, 50, -500);
        /* every tree kept (the Swift reference prints wallTrees' instances before addModel's culling) */
        t.capture = 1;
        TexelMap tm = { { 1, 1 }, { 0, 0 } };
        WallTreesResult planted = wall_trees(&t, &columns[ci], columns, nc, wallIds, farIds, lib, &palWall, identity, 7, t.eye, NULL, 0, &tm);
        CHECK(planted.offered == t.ncaptured && planted.kept == t.ncaptured);   /* (captured: every tree offered counts as drawn) */
        double sum = 0;
        char first[2][256] = { "", "" };
        for (int n = 0; n < t.ncaptured; n++) {
            const HleTreeModelInstance *x = &t.captured[n];
            const float *v[8] = { x->base, x->axisX, x->axisY, x->axisZ, x->foliage, x->bark, x->colourBottom, x->colourTop };
            for (int k = 0; k < 8; k++) sum += (double)(v[k][0] + 2 * v[k][1] + 3 * v[k][2] + 4 * v[k][3]) * (double)(k + 1) * (double)(n % 7 + 1);
            sum += (double)t.capturedHeight[n];
            if (n < 2) {
                f6(a[0], t.capturedHeight[n]); for (int c = 0; c < 4; c++) f6(a[1 + c], x->base[c]); f6(a[5], x->axisX[0]); f6(a[6], x->axisX[2]);
                snprintf(first[n], sizeof first[n], "%s h %s base %s %s %s %s ax %s %s", lib->models[t.capturedModel[n]].id, a[0], a[1], a[2], a[3], a[4], a[5], a[6]);
            }
        }
        printf("wall %d trees %d sum %.4f %s ; %s\n", ci, t.ncaptured, sum, first[0], first[1]);
        static const int trees[3] = { 9, 18, 33 };
        /* (the rows a crown's reach behind the strip, 0.8 of their old depth further: the port's numbers at this change, the Metal
         * frames compared with the GL ones) */
        static const double sums[3] = { 139052.2075, 102772.8785, 804881.9867 };
        if (ci < 3) CHECK(t.ncaptured == trees[ci] && fabs(sum - sums[ci]) <= 1e-6 * sums[ci]);
        free(t.captured); free(t.capturedHeight); free(t.capturedModel); free(t.models);
    }
    /* the eye dissolve (574a30a30): only while the eye is inside the tree (height 0..1.05), from the reach of its outermost leaves
     * (HLE_TREE_LEAF_REACH times its widest vertex, at least 1.2 crown radii) in to the crown radius; the column cache's coverage test */
    if (fir) {
        HleTreeModelInstance mi;
        float bottom[4] = { 1, 1, 1, 1 };
        model_instance(&mi, fir, v3(0, 0, 0), v3(0, 1, 0), 100, 1, 0, 0.5f, &pal, bottom, bottom);
        float crown = fir->crownRadius * 100, leafEdge = fmaxf(crown * 1.2f, fir->radius * 100 * HLE_TREE_LEAF_REACH);
        float persp[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0 };   /* clip w = z: the trees ahead of the eye */
        struct { V3 eye; int kept; float fade; } cases[4] = {
            { { 0, 50, -0.5f * crown }, 0, 0 },          /* inside the crown */
            { { 0, 120, -0.5f * crown }, 1, 1 },         /* above the tree: whole */
            { { 0, 50, -0.5f * (crown + leafEdge) }, 1, 0.5f },   /* half way through the dissolve band (crown radius .. leaf edge) */
            { { 0, 50, -1.2f * leafEdge }, 1, 1 },                /* outside it */
        };
        for (int k = 0; k < 4; k++) {
            DrawTrees t;
            memset(&t, 0, sizeof t);
            t.M = persp; t.eye = cases[k].eye;
            HleTreeModelInstance moved = mi;
            moved.base[2] = 1000;   /* ahead of the eye (on screen); the eye placed relative to it */
            t.eye.z += 1000;
            int verdict = add_model(&t, 0, fir, &moved, 100, 0, 0);
            int kept = t.nmodels > 0;
            CHECK(verdict == (k == 0 ? MODEL_AT_EYE : k == 2 ? MODEL_DISSOLVING : MODEL_DRAWN));
            float fade = kept ? t.models[0].instance.axisX[3] : 0;
            printf("eye case %d kept %d fade %.3f\n", k, kept, fade);
            CHECK(kept == cases[k].kept && (!kept || fabsf(fade - cases[k].fade) < 0.02f));
            free(t.models);
        }
        /* shadow casters: a mesh tree within HLE_TREE_SHADOW_RADIUS of the eye across the ground; one beyond it with the sun
         * overhead casts none; the same tree with a low sun behind it, its shadow (100 tall: 333 long) toward the eye, casts */
        for (int k = 0; k < 3; k++) {
            DrawTrees t;
            memset(&t, 0, sizeof t);
            float persp[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0 };
            t.M = persp; t.eye = v3(0, 50, 0);
            t.sun = k == 2 ? v3(0, 0.287348f, 0.957826f) : v3(0, 1, 0);
            HleTreeModelInstance moved = mi;
            moved.base[2] = k ? 1300 : 300;
            add_model(&t, 0, fir, &moved, k ? 1000 : 100, 0, 0);   /* the far one taller: it still takes a mesh level */
            int level = t.nmodels > 0 ? t.models[0].level : -1, casts = t.nmodels > 0 && t.models[0].casts;
            printf("shadow case %d level %d casts %d\n", k, level, casts);
            CHECK(level >= 0 && level < 2 && casts == (k != 1));
            free(t.models);
        }
        /* the track's paths (game units): a tree whose foot is on the road (within HLE_TREE_ROAD_CLEARANCE frame units) or past
         * HLE_TREE_BACKDROP_DISTANCE is not planted; one beside the road is. The frame's positions are the eye's ((game - eye) * 16, x
         * negated): the same game point gets the same verdict from any eye */
        HleForest road;
        memset(&road, 0, sizeof road);
        float loop[80];   /* a square 625 across, a point every 62.5 (a route's points are close: a longer step is a jump) */
        for (int k = 0; k < 40; k++) {
            int side = k / 10, i = k % 10;
            float s0 = -312.5f + 62.5f * (float)i;
            loop[2 * k] = side == 0 ? s0 : side == 1 ? 312.5f : side == 2 ? -s0 : -312.5f;
            loop[2 * k + 1] = side == 0 ? -312.5f : side == 1 ? s0 : side == 2 ? 312.5f : -s0;
        }
        const float *paths[1] = { loop };
        int counts[1] = { 40 };
        hle_forest_set_track_paths(&road, paths, counts, 1);
        float d = -1;
        CHECK(hle_track_paths_nearest(&road.paths, 0, -300, 100, NULL, NULL, &d) && fabsf(d - 12.5f) < 1e-3f);
        static const float feetGame[3] = { 312.5f + 300 / 16.0f, 312.5f + 1000 / 16.0f, 312.5f + 9000 / 16.0f };   /* on the road, beside it, a backdrop */
        static const float eyes[2][3] = { { 300, 5, 0 }, { -100, 40, 200 } };
        for (int e = 0; e < 2; e++)
            for (int k = 0; k < 3; k++) {
                HleFrameSpace space = { { eyes[e][0], eyes[e][1], eyes[e][2] }, -1 };
                float g[3] = { feetGame[k], eyes[e][1] - 2, 18.75f }, foot[3];
                hle_frame_space_frame(&space, g, foot);
                float back[3];
                hle_frame_space_game(&space, foot, back);
                CHECK(fabsf(back[0] - g[0]) < 1e-2f && fabsf(back[2] - g[2]) < 1e-2f);
                DrawTrees t;
                memset(&t, 0, sizeof t);
                float persp[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0 };
                persp[12] = -foot[0]; persp[14] = persp[15] = 300 - foot[2];   /* the view centred on the tree, 300 in front of it */
                t.F = &road; t.M = persp; t.eye = v3(foot[0], 50, foot[2] - 300); t.sun = v3(0, 1, 0);
                t.paths.paths = &road.paths; t.paths.space = &space;
                HleTreeModelInstance moved = mi;
                moved.base[0] = foot[0]; moved.base[1] = foot[1]; moved.base[2] = foot[2];
                add_model(&t, 0, fir, &moved, 100, 0, 1);
                printf("road case eye %d foot %d planted %d\n", e, k, t.nmodels > 0);
                CHECK((t.nmodels > 0) == (k == 1));
                /* a game tree's model (not planted) stands where the game's card does, road or not */
                int before = t.nmodels;
                CHECK(add_model(&t, 0, fir, &moved, 100, 0, 0) == MODEL_DRAWN && t.nmodels > before);
                free(t.models);
            }
        /* no frame space (the host gave no views): no path test */
        {
            DrawTrees t;
            memset(&t, 0, sizeof t);
            t.paths.paths = &road.paths; t.paths.space = NULL;
            CHECK(beside_track(&t.paths, 0, 0));
        }
        /* the kept wall trees stood on this track: the same paths again keep them, another track's drop them */
        road.wallTreeColumns = calloc(1, sizeof *road.wallTreeColumns);
        road.wallTreeColumns[0].trees = calloc(1, sizeof *road.wallTreeColumns[0].trees);
        road.nwallTreeColumns = road.capwallTreeColumns = 1;
        hle_forest_set_track_paths(&road, paths, counts, 1);
        CHECK(road.nwallTreeColumns == 1);
        for (int k = 0; k < 80; k++) loop[k] += 1000;
        hle_forest_set_track_paths(&road, paths, counts, 1);
        CHECK(road.nwallTreeColumns == 0);
        free(road.wallTreeColumns);
        track_paths_free(&road.paths);
    }
    /* the strip art's opaque top (wall_canopy): a 4-texel strip whose columns' tops are 10, 20, 0, 30 over a quad of t 0..40 (s 0..8:
     * the texels repeat twice); u at texel 1 (top 20) alone and with the next column (30 at s 3, wrapping) */
    {
        static const float tops[4] = { 10, 20, 0, 30 };
        WallQuad q = wall_quad(v3(0, 0, 0), v3(800, 0, 0), 400, 0, 40);
        q.bottom[0].st = v2(0, 0); q.bottom[1].st = v2(8, 0);
        TexelMap tm = { { 1, 1 }, { 0.5f, 0.5f } };   /* texel s = st.x (texel_of adds the half texel back) */
        float one = wall_canopy(&q, tops, 4, &tm, 1.5f / 8, 0), two = wall_canopy(&q, tops, 4, &tm, 2.5f / 8, 1.0f / 8), none = wall_canopy(&q, NULL, 0, &tm, 0.5f, 0);
        printf("canopy %.3f %.3f %.3f\n", one, two, none);
        CHECK(fabsf(one - 0.5f) < 1e-6f && fabsf(two - 0.75f) < 1e-6f && none == 1);
        /* in front of another strip (its drawn face toward -z), or less than a crown behind it: turned away; well behind it, and past
         * its ends, not; its own column never counts */
        WallQuad other = wall_quad(v3(0, 0, 1000), v3(800, 0, 1000), 400, 0, 40);
        WallQuad both[2] = { q, other };
        V3 eye = v3(400, 50, -2000);
        CHECK(stands_before_strip(v3(400, 0, 900), &q, both, 2, eye, 100, 2000));     /* 100 in front of the other strip */
        CHECK(stands_before_strip(v3(400, 0, 1050), &q, both, 2, eye, 100, 2000));    /* 50 behind it: within the crown */
        CHECK(!stands_before_strip(v3(400, 0, 1200), &q, both, 2, eye, 100, 2000));   /* 200 behind it */
        CHECK(!stands_before_strip(v3(900, 0, 900), &q, both, 2, eye, 100, 2000));    /* past its end */
        CHECK(!stands_before_strip(v3(400, 0, 900), &other, both + 1, 1, eye, 100, 2000));   /* its own column */
    }
    HleWallTreeColumn cached = { 0 };
    cached.a[0] = 0; cached.a[1] = 0; cached.b[0] = 300; cached.b[1] = 0;
    HleFrameSpace still = { { 10, 0, 20 }, -1 }, moved = { { 10 + 50, 0, 20 }, -1 };   /* the eye 50 game units (800 frame units) along x since */
    cached.space = still;
    CHECK(column_covered(&cached, &still, columns, nc));          /* column 0 stands where it does */
    CHECK(!column_covered(&cached, &moved, columns, nc));         /* the eye has moved: the kept column is 800 units off where column 0 is now */
    {
        float p[2] = { 0, 0 }, q[2];
        column_point_in(&cached, p, &moved, q);
        CHECK(fabsf(q[0] - 800) < 1e-2f && fabsf(q[1]) < 1e-2f);   /* the eye 50 game units on in x, x negated: the point is 800 frame units along +x */
    }
    cached.a[0] = 2000; cached.b[0] = 2300;
    CHECK(!column_covered(&cached, &still, columns, nc));
    float inv[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    CHECK(wall_column_key(&columns[0], 1, inv, 7) == wall_column_key(&columns[0], 1, inv, 7) && wall_column_key(&columns[0], 1, inv, 7) != wall_column_key(&columns[0], 2, inv, 7));
    free(F.wallSides);
    hle_tree_models_free(lib);
}

int main(int argc, char **argv)
{
    /* the generator and hash: exactly the Swift's */
    HleForestRandom r;
    hle_forest_random_init(&r, 12345);
    CHECK(hle_forest_random_next(&r) == 3778200017661327597ull);
    CHECK(hle_forest_random_next(&r) == 2205171434679333405ull);
    CHECK(hle_forest_random_next(&r) == 3248800117070709450ull);
    CHECK(bits(hle_forest_random_unit(&r)) == 1057080038u);
    CHECK(bits(hle_forest_random_range(&r, -3, 5)) == 3197862320u);
    int64_t values[5] = { 1, -2, 3, INT64_MAX, (int64_t)0xDF104537324CEF21ull };
    CHECK(hle_forest_hash(values, 5) == 10839578122979441910ull);

    /* the game's own 32 x 64 texture as a pine and as a leafy tree (no core), and a replacement image twice its size */
    static const Expected gamePine = { 32, HLE_TREE_PINE, 1, 16, 3.1f, 10, 56, { 2, 31 }, { 12.55f, 19.45f }, { 36864, 8760, 1800 },
                                       16838727.361946, 825106095.987652, { 33, 23, 16, 56 } };
    /* a leafy tree: its art cards (buildArtCards, 747d5bd28) */
    static const Expected gameLeafy = { 32, HLE_TREE_LEAFY, 1, 16, 3.1f, 10, 56, { 2, 31 }, { 12.55f, 19.45f }, { 3456, 432, 96 },
                                        1640085.848149, 80412362.912171, { 33, 23, 16, 56 } };
    static const Expected replacementPine = { 64, HLE_TREE_PINE, 2, 16, 2, 10, 60.5f, { 0, 32 }, { 12.55f, 19.45f }, { 39936, 9360, 1872 },
                                              18797094.832900, 921117900.842197, { 35.25f, 25.25f, 16, 60.5f } };
    static const Expected replacementLeafy = { 64, HLE_TREE_LEAFY, 2, 16, 2, 10, 60.5f, { 0, 32 }, { 12.55f, 19.45f }, { 3456, 432, 96 },
                                               1644382.086644, 80622672.430554, { 35.25f, 25.25f, 16, 60.5f } };
    check_species(&gamePine);
    check_species(&gameLeafy);
    check_species(&replacementPine);
    check_species(&replacementLeafy);

    if (argc > 1 && argv[1][0]) model_trees(argv[1]);
    if (failures) { fprintf(stderr, "hle_forest_test: %d failure(s)\n", failures); return 1; }
    printf("hle_forest_test: ok\n");
    return 0;
}
