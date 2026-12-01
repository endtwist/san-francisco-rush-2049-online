/* Rush2049-Win/src/hle_forest.c — volumetric trees and forest walls for the GL / WebGL 2 renderer (high quality, view only;
 * port of Rush2049-Mac/Sources/RenderHLE/RHLEForest.swift, whose header explains it, and RHLEForestShaders.swift, whose GLSL
 * twin is in hle_shaders.c).
 *
 * The game's crossed-card trees and forest-wall strips (tracks 1-6) are recognised by their tile-0 texture key. With high quality
 * (HleConfig.trees3D) each tree is drawn as the game's own picture made solid at the same place, height and width: a surface of
 * revolution through the texture's rows (from the pack's larger art when there is one), the picture projected along the view and
 * alpha-cut, inner shells slid for parallax round an opaque core. A species' meshes (4 variants x 3 levels of detail, 14 floats
 * a vertex) are built once from its texture's alpha; a frame fills an instance buffer (10 vec4 a tree, drawn instanced with
 * per-instance attributes). Each wall is its strip plus 3 layers of itself behind it (shifted, taller, darker, open ends stepping
 * in), vertex records appended after the frame's. The generator and the meshes are the Swift's to the bit where the float maths
 * allows (same operations in the same order, no contraction), so the trees stand in the same places with the same shapes on Metal
 * and GL.
 *
 * hle_render.c calls hle_forest_prepare once per encode (with the pass's draw filter), draws a tree draw with hle_forest_draw
 * instead of the game's cards and a wall draw with its layers after it; hle_look.c adds the forest draws to the shadow pass and
 * sets the sun. */
#include "hle_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF   /* the Swift does not fuse a * b + c: neither may this file (the same meshes, the same trees) */

#define FOREST_PI 0x1.921fb4p+1f   /* Swift's Float.pi: pi rounded toward zero (3.1415925), not to nearest */

/* ---- the catalogue (RHLEForestCatalog) ---- */

typedef struct { uint64_t key; int shape; } ForestKey;
/* crossed-card tree textures (tile-0 key) and their shape */
static const ForestKey TREE_KEYS[] = {
    { 0xDF104537324CEF21ull, HLE_TREE_PINE }, { 0x72D269A74C4B9EEBull, HLE_TREE_PINE }, { 0xA800C505A3A256D7ull, HLE_TREE_PINE },
    { 0x8B44DF6C1EE7798Dull, HLE_TREE_PINE }, { 0xDC68FEB75B32EAE2ull, HLE_TREE_PINE }, { 0x910605771435C1BAull, HLE_TREE_PINE },
    { 0x507FA5BC03278EA3ull, HLE_TREE_LEAFY }, { 0x173F77FCFE18CB4Eull, HLE_TREE_LEAFY }, { 0x6BD125F20FA15D86ull, HLE_TREE_LEAFY },
    { 0x04C48B7E06843C40ull, HLE_TREE_LEAFY }, { 0x934F6F1C0AC1E1ABull, HLE_TREE_LEAFY }, { 0xA16C85AF7ED681EAull, HLE_TREE_LEAFY },
    { 0x403F415644727DD5ull, HLE_TREE_LEAFY }, { 0x737C77ABE8C6D1A4ull, HLE_TREE_LEAFY }, { 0xB5253340A1D833B3ull, HLE_TREE_LEAFY },
    { 0x97253C1C14F9CA21ull, HLE_TREE_LEAFY }, { 0x0389603161FC28EBull, HLE_TREE_LEAFY }, { 0x751E15ADFD210AE3ull, HLE_TREE_LEAFY },
    { 0x3B6DA6709950890Dull, HLE_TREE_LEAFY }, { 0x74F74F02E76E112Bull, HLE_TREE_LEAFY },
    { 0x27CA0C8AA8FF80C2ull, HLE_TREE_PINE }, { 0x6928450A9B9B7C24ull, HLE_TREE_PINE },   /* cypresses */
    { 0xE7FD813C8AC981EFull, HLE_TREE_LEAFY },
};
/* forest-wall strip textures and the shape of the trees grown along them */
static const ForestKey WALL_KEYS[] = {
    { 0x18BA175BA2D14107ull, HLE_TREE_PINE },    /* tracks 1, 2, 4, 6 */
    { 0x4264D711BA707EF1ull, HLE_TREE_PINE },    /* track 2 */
    { 0xA5E1CFEBE70D763Dull, HLE_TREE_PINE },    /* track 3 (a wall's end piece) */
    { 0x958D91694FFC4166ull, HLE_TREE_PINE },    /* track 3 */
    { 0x38F27B8E8A824DEAull, HLE_TREE_LEAFY },   /* track 2 */
    { 0x37FA2D82FB78C85Bull, HLE_TREE_PINE }, { 0xC66A8D09260BA875ull, HLE_TREE_PINE }, { 0xD20126E512688591ull, HLE_TREE_LEAFY },
};

int hle_forest_kind(const HleFrame *f, const HleDraw *d, int *shape)
{
    if (d->kind != 0 || d->n < 3 || d->tex[0] < 0 || d->tex[0] >= f->ntex) return HLE_FOREST_NONE;
    uint64_t key = f->tex[d->tex[0]].key;
    for (size_t k = 0; k < sizeof TREE_KEYS / sizeof TREE_KEYS[0]; k++)
        if (TREE_KEYS[k].key == key) { if (shape) *shape = TREE_KEYS[k].shape; return HLE_FOREST_TREE; }
    for (size_t k = 0; k < sizeof WALL_KEYS / sizeof WALL_KEYS[0]; k++)
        if (WALL_KEYS[k].key == key) { if (shape) *shape = WALL_KEYS[k].shape; return HLE_FOREST_WALL; }
    return HLE_FOREST_NONE;
}

/* ---- the generator (RHLEForestRandom): SplitMix64, and an FNV-style hash of a few integers ---- */

void hle_forest_random_init(HleForestRandom *r, uint64_t seed) { r->state = seed + 0x9E3779B97F4A7C15ull; }
uint64_t hle_forest_random_next(HleForestRandom *r)
{
    r->state += 0x9E3779B97F4A7C15ull;
    uint64_t z = r->state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
/* 0 ..< 1 */
float hle_forest_random_unit(HleForestRandom *r) { return (float)(hle_forest_random_next(r) >> 40) / (float)(1 << 24); }
float hle_forest_random_range(HleForestRandom *r, float a, float b) { return a + (b - a) * hle_forest_random_unit(r); }
uint64_t hle_forest_hash(const int64_t *values, int n)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (int k = 0; k < n; k++) { h = (h ^ (uint64_t)values[k]) * 0x100000001B3ull; h ^= h >> 29; }
    return h;
}

static HleForestRandom random_from(uint64_t seed) { HleForestRandom r; hle_forest_random_init(&r, seed); return r; }
#define UNIT(r) hle_forest_random_unit(r)
#define RANGE(r, a, b) hle_forest_random_range(r, a, b)

/* ---- small vectors (the Swift's SIMD3 / SIMD2 operations, in its order) ---- */

typedef struct { float x, y, z; } V3;
typedef struct { float x, y; } V2;
static V3 v3(float x, float y, float z) { V3 v = { x, y, z }; return v; }
static V2 v2(float x, float y) { V2 v = { x, y }; return v; }
static V3 add3(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static V3 sub3(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static V3 mul3(V3 a, float k) { return v3(a.x * k, a.y * k, a.z * k); }
static V3 div3(V3 a, float k) { return v3(a.x / k, a.y / k, a.z / k); }
static V3 neg3(V3 a) { return v3(-a.x, -a.y, -a.z); }
static float dot3(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static float length3(V3 a) { return sqrtf(dot3(a, a)); }
static float distance3(V3 a, V3 b) { return length3(sub3(a, b)); }
static V3 normalize3(V3 a) { return mul3(a, 1.0f / length3(a)); }
static float length2(float x, float y) { return sqrtf(x * x + y * y); }
static float minf(float a, float b) { return b < a ? b : a; }   /* Swift min / max */
static float maxf(float a, float b) { return b > a ? b : a; }

/* ---- a tree texture's silhouette (RHLETreeSilhouette) ---- */

int hle_tree_silhouette_from_rgba(HleTreeSilhouette *s, const uint8_t *rgba, size_t bytes, int w, int h, float scale)
{
    memset(s, 0, sizeof *s);
    if (w <= 0 || h <= 0 || !(scale > 0)) return 0;
    s->width = w; s->height = h; s->scale = scale;
    int *minX = malloc(sizeof(int) * (size_t)h), *maxX = malloc(sizeof(int) * (size_t)h), *count = calloc((size_t)h, sizeof(int));
    float *r = calloc((size_t)h, sizeof(float));
    s->radius = calloc((size_t)h, sizeof(float));
    s->rowMin = calloc((size_t)h, sizeof(float)); s->rowMax = calloc((size_t)h, sizeof(float));
    int ok = minX && maxX && count && r && s->radius && s->rowMin && s->rowMax;
    if (ok) {
        for (int y = 0; y < h; y++) { minX[y] = 0x7FFFFFFF; maxX[y] = -1; }
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                size_t a = ((size_t)y * (size_t)w + (size_t)x) * 4 + 3;
                if (a < bytes && rgba[a] > 127) {
                    if (x < minX[y]) minX[y] = x;
                    if (x > maxX[y]) maxX[y] = x;
                    count[y]++;
                }
            }
        int widest = 0;
        for (int y = 0; y < h; y++) if (count[y] > widest) widest = count[y];
        /* the canopy: the rows with at least a quarter of the widest row's texels (the trunk rows are narrower) */
        int bottom = h, top = 0;
        for (int y = 0; y < h; y++)
            if (widest > 0 && count[y] * 4 >= widest) { if (y < bottom) bottom = y; if (y > top) top = y; }
        if (bottom > top) { bottom = 0; top = h - 1; }
        /* the trunk: the opaque texels' mean column below the canopy (else the canopy's middle) */
        int trunkSum = 0, trunkCount = 0, trunkRows = 0, trunkWidth = 0;
        for (int y = 0; y < bottom; y++)
            if (maxX[y] >= 0) { trunkSum += minX[y] + maxX[y] + 1; trunkCount += 2; trunkRows++; trunkWidth += maxX[y] - minX[y] + 1; }
        float mid = (float)w / 2;
        int middle = (bottom + top) / 2;
        if (maxX[middle] >= 0) mid = (float)(minX[middle] + maxX[middle] + 1) / 2;
        float trunkS = trunkCount > 0 ? (float)trunkSum / (float)trunkCount : mid;
        float trunkRadius = trunkRows > 0 ? maxf(1, minf(4, (float)trunkWidth / (float)trunkRows / 2)) : 1.5f;
        for (int y = 0; y < h; y++) if (maxX[y] >= 0 && y >= bottom) r[y] = (float)(maxX[y] - minX[y] + 1) / 2;
        /* smoothed over 3 rows (the texture's ragged rows are the shells' business) */
        for (int y = 0; y < h; y++) {
            float sum = 0;
            int n = 0;
            for (int k = y - 1; k <= y + 1; k++) if (k >= 0 && k < h && r[k] > 0) { sum += r[k]; n++; }
            s->radius[y] = n == 0 ? 0 : sum / (float)n;
        }
        /* a row's span: its opaque texels' extent, narrowed to their count about its middle where they are scattered (a few
         * branch tips in a trunk row would make a wide skirt); -1 an empty row */
        for (int y = 0; y < h; y++) {
            if (maxX[y] < 0) { s->rowMin[y] = -1; s->rowMax[y] = -1; continue; }
            float rowMid = (float)(minX[y] + maxX[y] + 1) / 2, half = minf((float)(maxX[y] - minX[y] + 1), (float)count[y] * 1.15f) / 2;
            s->rowMin[y] = rowMid - half;
            s->rowMax[y] = rowMid + half;
        }
        /* a replacement image `scale` times the game texture's size: its rows stay its rows, every width and height in game texels */
        s->trunkS = trunkS / scale; s->trunkRadius = trunkRadius / scale;
        s->canopyBottom = (float)bottom / scale; s->canopyTop = (float)(top + 1) / scale;
        if (scale != 1)
            for (int y = 0; y < h; y++) {
                s->radius[y] /= scale;
                if (!(s->rowMin[y] < 0)) s->rowMin[y] /= scale;
                if (!(s->rowMax[y] < 0)) s->rowMax[y] /= scale;
            }
    }
    free(minX); free(maxX); free(count); free(r);
    if (!ok) hle_tree_silhouette_free(s);
    return ok;
}

void hle_tree_silhouette_free(HleTreeSilhouette *s)
{
    free(s->radius); free(s->rowMin); free(s->rowMax);
    s->radius = s->rowMin = s->rowMax = NULL;
}

static float silhouette_max_radius(const HleTreeSilhouette *s)
{
    if (s->height <= 0) return 1;
    float m = s->radius[0];
    for (int y = 1; y < s->height; y++) m = maxf(m, s->radius[y]);
    return m;
}
/* the game texel height of row r's middle */
static float row_t(const HleTreeSilhouette *s, int r) { return ((float)r + 0.5f) / s->scale; }

/* ---- a species' meshes (RHLETreeMeshBuilder.buildRevolved) ---- */

/* vertex kinds (hle_shaders.c): a revolved shell of a game tree's texture, its opaque core, a leafy tree's art card
 * (RHLETreeMeshVertex) */
enum { KIND_REVOLVED_SHELL = 6, KIND_REVOLVED_CORE = 7, KIND_ART_CARD = 8 };

typedef struct { V3 pos, normal; V2 texel, card; float ao, kind, seed, size; } MeshVertex;

typedef struct {
    int shape;
    const HleTreeSilhouette *silhouette;
    HleTreeMeshes *out;
    int counting;           /* 1: count the floats only (the first pass: the array is then allocated once, at its size) */
    int failed;
} MeshBuilder;

static float canopy_centre(const MeshBuilder *b) { return (b->silhouette->canopyBottom + b->silhouette->canopyTop) / 2; }
static V2 canopy_radii(const MeshBuilder *b)
{
    return v2(maxf(1, silhouette_max_radius(b->silhouette)), maxf(1, (b->silhouette->canopyTop - b->silhouette->canopyBottom) / 2));
}
/* the canopy ellipsoid's outward normal at p (shading uses the volume) */
static V3 volume_normal(const MeshBuilder *b, V3 p)
{
    V2 r = canopy_radii(b);
    V3 q = v3(p.x / (r.x * r.x), (p.y - canopy_centre(b)) / (r.y * r.y), p.z / (r.x * r.x));
    return length3(q) > 1e-6f ? normalize3(q) : v3(0, 1, 0);
}

static void emit(MeshBuilder *b, const MeshVertex *v)
{
    HleTreeMeshes *m = b->out;
    if (b->failed) return;
    if (b->counting) { m->nfloats += HLE_TREE_VERTEX_FLOATS; return; }
    if (m->nfloats + HLE_TREE_VERTEX_FLOATS > m->cap) { b->failed = 1; return; }
    float *o = m->floats + m->nfloats;
    o[0] = v->pos.x; o[1] = v->pos.y; o[2] = v->pos.z; o[3] = v->normal.x; o[4] = v->normal.y; o[5] = v->normal.z;
    o[6] = v->texel.x; o[7] = v->texel.y; o[8] = v->card.x; o[9] = v->card.y; o[10] = v->ao; o[11] = v->kind; o[12] = v->seed;
    o[13] = v->size;
    m->nfloats += HLE_TREE_VERTEX_FLOATS;
}
static void quad(MeshBuilder *b, MeshVertex a, MeshVertex bb, MeshVertex c, MeshVertex d)
{
    emit(b, &a); emit(b, &bb); emit(b, &c); emit(b, &a); emit(b, &c); emit(b, &d);
}

/* the mean of value(row) over the opaque rows within `radius` of r (0 none) */
typedef float (*RowValue)(const HleTreeSilhouette *s, int row, float about);
static float smoothed(const HleTreeSilhouette *s, int r, int radius, RowValue value, float about)
{
    float sum = 0;
    int n = 0;
    for (int k = r - radius; k <= r + radius; k++)
        if (k >= 0 && k < s->height && s->rowMax[k] > 0) { sum += value(s, k, about); n++; }
    return n == 0 ? 0 : sum / (float)n;
}
static float row_middle(const HleTreeSilhouette *s, int k, float about) { (void)about; return (s->rowMin[k] + s->rowMax[k]) / 2; }
static float row_reach(const HleTreeSilhouette *s, int k, float middle) { return maxf(middle - s->rowMin[k], s->rowMax[k] - middle); }
/* each row's span: its middle smoothed over a few rows (a leaning canopy leans, but the picture does not zigzag row by row), its
 * half width over 3, covering the row's texels about the middle */
static float revolved_middle(const HleTreeSilhouette *s, int r)
{
    int window = (int)(3 * s->scale);
    return smoothed(s, r, window > 2 ? window : 2, row_middle, 0);
}
static float revolved_half_width(const HleTreeSilhouette *s, int r) { return smoothed(s, r, 1, row_reach, revolved_middle(s, r)); }

typedef struct { V3 p, n; int row; } RingPoint;
typedef struct { float scale, ao, kind; } Shell;

typedef struct { float b, add, z, scale, shift; int canopyOnly; float ao; int extra; } ArtCard;

/* A leafy tree (RHLETreeMeshBuilder.buildArtCards): the game's own crossed cards, alpha-cut with the art's holes, plus more cards of
 * the same art round the trunk (every card fixed in the world). The two game cards keep their angles (the second card's angle is
 * the instance's: the vertex shader turns a card by normal.x times it plus normal.y); two cards between them fill the canopy from
 * other angles, and narrower copies of the game cards set in front of and behind them show depth through the gaps (parallax).
 * Each card's texels are the card's picture, so its outline and gaps are the art's; the light uses the canopy sphere's normal.
 * Only the game cards reach the ground (one trunk); the others cover the canopy rows. */
static void build_art_cards(MeshBuilder *b, int level, HleForestRandom *rng)
{
    const HleTreeSilhouette *s = b->silhouette;
    float width = (float)s->width / s->scale, height = (float)s->height / s->scale;
    static const int GRID[3] = { 6, 3, 2 };
    int grid = GRID[level];
    float depth = maxf(1.5f, silhouette_max_radius(s) * 0.22f);
    /* (weight of the second card's angle, added angle, depth offset, width scale, art shift, canopy only, ao, extra card) */
    ArtCard cards[8];
    int n = 0;
    cards[n++] = (ArtCard){ 0, 0, 0, 1, 0, 0, 0.05f, 0 };
    cards[n++] = (ArtCard){ 1, 0, 0, 1, 0, 0, 0.05f, 0 };
    if (level < 2) {
        float s1 = RANGE(rng, -2, 2);
        cards[n++] = (ArtCard){ 0.5f, 0, 0, 0.66f, s1, 1, 0.3f, 1 };
        float s2 = RANGE(rng, -2, 2);
        cards[n++] = (ArtCard){ 0.5f, FOREST_PI / 2, 0, 0.66f, s2, 1, 0.3f, 1 };
    }
    if (level == 0)
        for (int game = 0; game < 2; game++)
            for (int side = -1; side <= 1; side += 2) {
                float shift = RANGE(rng, -3, 3);
                cards[n++] = (ArtCard){ (float)game, 0, (float)side * depth, 0.66f, shift, 1, 0.4f, 1 };
            }
    float bottom = maxf(0, s->canopyBottom - 1), top = height, centre = (s->canopyBottom + s->canopyTop) / 2;
    for (int k = 0; k < n; k++) {
        const ArtCard *c = &cards[k];
        float t0 = c->canopyOnly ? bottom : 0;
        /* the card's texel rectangle (the whole texture across; its rows), its place: u across the trunk, scaled; an added card is
         * smaller about the canopy's middle (inside the game cards' outline) */
        MeshVertex v[7][7];
        for (int i = 0; i <= grid; i++)
            for (int j = 0; j <= grid; j++) {
                float sTex = width * (float)i / (float)grid, tTex = t0 + (top - t0) * (float)j / (float)grid;
                float u = (sTex - s->trunkS) * c->scale, y = c->extra ? centre + (tTex - centre) * (0.5f + 0.5f * c->scale) : tTex;
                MeshVertex mv = { v3(u, y, c->z), v3(c->b, c->add, 0), v2(sTex + c->shift, tTex), v2(sTex / width, tTex / height), c->ao,
                                  KIND_ART_CARD, c->extra ? 10 : 0, 0 };
                v[i][j] = mv;
            }
        for (int i = 0; i < grid; i++)
            for (int j = 0; j < grid; j++) {
                quad(b, v[i][j], v[i + 1][j], v[i + 1][j + 1], v[i][j + 1]);   /* both faces: the art from behind is its mirror */
                quad(b, v[i][j], v[i][j + 1], v[i + 1][j + 1], v[i + 1][j]);
            }
    }
}

/* The game's tree texture as a solid: a surface of revolution round the trunk whose radius at each texture row reaches that row's
 * farthest opaque texel. Its texels are the card's picture projected flat along the view (the vertex shader takes s from the
 * vertex's place across the view, t from its height), alpha-cut with the texture's own alpha, so from any side the tree shows the
 * game's picture and exactly its jagged outline, on a solid body lit round its volume. Smaller, darker shells inside, their texels
 * slid a little, show depth through the gaps, round an opaque core. A leafy tree is its art cards instead (build_art_cards). */
static void build_revolved(MeshBuilder *b, int level, HleForestRandom *rng)
{
    if (b->shape == HLE_TREE_LEAFY) { build_art_cards(b, level, rng); return; }
    const HleTreeSilhouette *s = b->silhouette;
    static const int SEGMENTS[3] = { 32, 20, 12 }, ROW_STEP[3] = { 1, 2, 4 };
    int segments = SEGMENTS[level], rowStep = (int)((float)ROW_STEP[level] * s->scale);
    if (rowStep < 1) rowStep = 1;
    /* shells: the hull, inner ones turned and shifted so the gaps show other texels (parallax), and an opaque dark core so the sky
     * never shows through the middle */
    static const Shell SHELLS[3][4] = {
        { { 1, 0.05f, KIND_REVOLVED_SHELL }, { 0.8f, 0.25f, KIND_REVOLVED_SHELL }, { 0.6f, 0.45f, KIND_REVOLVED_SHELL }, { 0.45f, 0.6f, KIND_REVOLVED_CORE } },
        { { 1, 0.05f, KIND_REVOLVED_SHELL }, { 0.72f, 0.3f, KIND_REVOLVED_SHELL }, { 0.45f, 0.6f, KIND_REVOLVED_CORE } },
        { { 1, 0.1f, KIND_REVOLVED_SHELL }, { 0.5f, 0.6f, KIND_REVOLVED_CORE } },
    };
    static const int SHELL_COUNT[3] = { 4, 3, 2 };
    /* rings at the row centres, every rowStep rows, over the rows that have opaque texels (and the last of those) */
    int *rows = malloc(sizeof(int) * (size_t)(s->height + 1)), *shellRows = malloc(sizeof(int) * (size_t)(s->height + 1));
    RingPoint *rings = NULL;
    if (!rows || !shellRows) { b->failed = 1; free(rows); free(shellRows); return; }
    int nrows = 0, last = -1;
    for (int y = 0; y < s->height; y += rowStep) if (s->rowMax[y] > 0) rows[nrows++] = y;
    for (int y = 0; y < s->height; y++) if (s->rowMax[y] > 0) last = y;
    if (last >= 0 && (nrows == 0 || rows[nrows - 1] != last)) rows[nrows++] = last;
    if (nrows < 2) { free(rows); free(shellRows); return; }
    rings = malloc(sizeof *rings * (size_t)nrows * (size_t)(segments + 1));
    if (!rings) { b->failed = 1; free(rows); free(shellRows); return; }
    float maxRadius = silhouette_max_radius(s);
    for (int shellIndex = 0; shellIndex < SHELL_COUNT[level]; shellIndex++) {
        const Shell *shell = &SHELLS[level][shellIndex];
        float turn = RANGE(rng, 0, 1);
        float shift = shellIndex == 0 ? 0 : RANGE(rng, -0.25f, 0.25f) * maxRadius;   /* the inner shells' texels slide a little */
        /* the inner shells and the core fill the canopy only (the trunk below it is the hull's alone: one trunk) */
        int core = shell->kind == KIND_REVOLVED_CORE;
        int lowest = (int)(s->canopyBottom * s->scale) + (core ? (int)(2 * s->scale) : 0);
        int highest = (int)(s->canopyTop * s->scale) - (core ? (int)(3 * s->scale) : 0);
        if (b->shape == HLE_TREE_LEAFY && core) continue;   /* a leafy tree keeps its texture's holes: no opaque core (its gaps show through) */
        int nshell = 0;
        for (int k = 0; k < nrows; k++) if (shellIndex == 0 || (rows[k] >= lowest && rows[k] < highest)) shellRows[nshell++] = rows[k];
        if (nshell < 2) continue;
        for (int ri = 0; ri < nshell; ri++) {
            int r = shellRows[ri], rPrev = shellRows[ri > 0 ? ri - 1 : 0], rNext = shellRows[ri + 1 < nshell ? ri + 1 : nshell - 1];
            /* below the canopy only the trunk (its few branch-tip texels are no part of the hull) */
            float radius = ((float)r < s->canopyBottom * s->scale ? minf(revolved_half_width(s, r), s->trunkRadius) : revolved_half_width(s, r))
                           * shell->scale;
            float slope = (revolved_half_width(s, rNext) - revolved_half_width(s, rPrev)) * shell->scale / maxf(1e-3f, row_t(s, rNext) - row_t(s, rPrev));
            V3 centre = v3(revolved_middle(s, r) - s->trunkS, row_t(s, r), 0);
            for (int j = 0; j <= segments; j++) {
                float a = ((float)j / (float)segments + turn) * 2 * FOREST_PI;
                V3 dir = v3(cosf(a), 0, sinf(a));
                RingPoint *q = &rings[ri * (segments + 1) + j];
                q->p = add3(mul3(dir, radius), centre);
                q->n = normalize3(sub3(dir, v3(0, slope, 0)));
                q->row = r;
            }
        }
        for (int ri = 0; ri + 1 < nshell; ri++) {
            /* a see-through shell leaves a sudden step in width open (a trunk row under the canopy: no flat skirt of bark) */
            float w0 = revolved_half_width(s, shellRows[ri]), w1 = revolved_half_width(s, shellRows[ri + 1]);
            if (!core && maxf(w0, w1) > 2.5f * maxf(1, minf(w0, w1))) continue;
            for (int j = 0; j < segments; j++) {
                /* the texel is chosen in the vertex shader: the trunk's column (card.x) plus the vertex's place across the view,
                 * plus the shell's slide (card.y) */
                const RingPoint *corner[4] = { &rings[ri * (segments + 1) + j], &rings[ri * (segments + 1) + j + 1],
                                               &rings[(ri + 1) * (segments + 1) + j + 1], &rings[(ri + 1) * (segments + 1) + j] };
                MeshVertex v[4];
                for (int c = 0; c < 4; c++) {
                    MeshVertex mv = { corner[c]->p, normalize3(add3(mul3(corner[c]->n, 0.3f), mul3(volume_normal(b, corner[c]->p), 0.7f))),
                                      v2(0, row_t(s, corner[c]->row)), v2(s->trunkS, shift), shell->ao, shell->kind, 0, 0 };
                    v[c] = mv;
                }
                quad(b, v[0], v[1], v[2], v[3]);
            }
        }
    }
    free(rows); free(shellRows); free(rings);
}

int hle_tree_meshes_build(HleTreeMeshes *m, int shape, const HleTreeSilhouette *s, uint64_t seed)
{
    memset(m, 0, sizeof *m);
    MeshBuilder b = { shape, s, m, 1, 0 };
    /* twice: counting, then into an array of that size (a 128 px replacement's meshes are megabytes: no growing copies) */
    for (int pass = 0; pass < 2 && !b.failed; pass++) {
        if (pass == 1) {
            m->cap = m->nfloats;
            m->floats = malloc(sizeof(float) * (size_t)(m->cap > 0 ? m->cap : 1));
            m->nfloats = 0;
            b.counting = 0;
            if (!m->floats) { b.failed = 1; break; }
        }
        for (int v = 0; v < HLE_TREE_VARIANTS; v++)
            for (int l = 0; l < HLE_TREE_LEVELS; l++) {
                int first = m->nfloats / HLE_TREE_VERTEX_FLOATS;
                HleForestRandom rng = random_from(seed + (uint64_t)v * 0x51ED2701ull);
                build_revolved(&b, l, &rng);
                m->first[v][l] = first;
                m->count[v][l] = m->nfloats / HLE_TREE_VERTEX_FLOATS - first;
            }
    }
    V2 radii = canopy_radii(&b);
    m->canopy[0] = canopy_centre(&b); m->canopy[1] = radii.y; m->canopy[2] = radii.x; m->canopy[3] = s->canopyTop;
    if (b.failed) { free(m->floats); memset(m, 0, sizeof *m); return 0; }
    return 1;
}

/* ---- species (RHLEForestSpecies), cached by key ---- */

static HleForestSpecies *find_species(HleForest *F, uint64_t key)
{
    for (int k = 0; k < F->nspecies; k++) if (F->species[k].key == key) return &F->species[k];
    return NULL;
}

/* A tree texture's species: its silhouette from the replacement art's own alpha when there is a larger one (the remaster pack's
 * 128 px Dreamcast / arcade trees: trunks and limbs), else from the game texture's. */
static int tree_species(HleForest *F, HleTexCache *textures, const HleFrame *f, int ti, int shape)
{
    uint64_t key = f->tex[ti].key;
    HleForestSpecies *found = find_species(F, key);
    if (found) return (int)(found - F->species);
    const HleTexInfo *info = &f->tex[ti];
    HleTreeSilhouette sil;
    int iw = 0, ih = 0, made = 0;
    unsigned char *img = textures ? hle_tex_image(textures, ti, f, &iw, &ih) : NULL;
    if (img && iw > info->w && iw * info->h == ih * info->w)
        made = hle_tree_silhouette_from_rgba(&sil, img, (size_t)iw * (size_t)ih * 4, iw, ih, (float)iw / (float)info->w) ? 1 : -1;
    free(img);
    if (made == 0) {
        uint32_t bytes = 0;
        const uint8_t *px = hle_frame_pixels(f, ti, &bytes);
        if (!px || (size_t)bytes < (size_t)info->w * (size_t)info->h * 4) return -1;
        made = hle_tree_silhouette_from_rgba(&sil, px, bytes, info->w, info->h, 1) ? 1 : -1;
    }
    if (made < 0) return -1;
    if (F->nspecies == F->capspecies) {
        int cap = F->capspecies ? F->capspecies * 2 : 8;
        HleForestSpecies *grown = realloc(F->species, sizeof *grown * (size_t)cap);
        if (!grown) { hle_tree_silhouette_free(&sil); return -1; }
        F->species = grown; F->capspecies = cap;
    }
    HleForestSpecies *sp = &F->species[F->nspecies];
    memset(sp, 0, sizeof *sp);
    sp->key = key; sp->shape = shape; sp->silhouette = sil;
    if (!hle_tree_meshes_build(&sp->meshes, shape, &sp->silhouette, key)) { hle_tree_silhouette_free(&sp->silhouette); return -1; }
    /* the meshes into their vertex buffer now; the CPU copy goes (the web build's view memory is small) */
    glGenBuffers(1, &sp->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, sp->vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(float) * (size_t)(sp->meshes.nfloats > 4 ? sp->meshes.nfloats : 4)), sp->meshes.floats,
                 GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    free(sp->meshes.floats);
    sp->meshes.floats = NULL;
    return F->nspecies++;
}

/* ---- per frame ---- */

typedef struct { V3 world, gameWorld; V2 st; float rgba[4]; } ForestVertex;

static float vertex_float(const uint8_t *verts, int v, int k)
{
    float x;
    memcpy(&x, verts + (size_t)v * HLE_VERTEX_STRIDE + (size_t)k * 4, 4);
    return x;
}
static ForestVertex read_vertex(const uint8_t *cur, const uint8_t *game, int v)
{
    ForestVertex o;
    o.world = v3(vertex_float(cur, v, 6), vertex_float(cur, v, 7), vertex_float(cur, v, 8));
    o.gameWorld = v3(vertex_float(game, v, 6), vertex_float(game, v, 7), vertex_float(game, v, 8));
    o.st = v2(vertex_float(cur, v, 4), vertex_float(cur, v, 5));
    const uint8_t *c = cur + (size_t)v * HLE_VERTEX_STRIDE + 36;
    for (int k = 0; k < 4; k++) o.rgba[k] = (float)c[k] / 255;
    return o;
}

/* column-major 4 x 4 (m[col * 4 + row]) times (x, y, z, 1) */
static void m4_point(const float m[16], V3 p, float out[4])
{
    for (int r = 0; r < 4; r++) out[r] = m[r] * p.x + m[4 + r] * p.y + m[8 + r] * p.z + m[12 + r];
}
static int m4_invert(const float m[16], float out[16])
{
    double a[4][8];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { a[r][c] = m[c * 4 + r]; a[r][c + 4] = r == c; }
    for (int c = 0; c < 4; c++) {
        int piv = c;
        for (int r = c; r < 4; r++) if (fabs(a[r][c]) > fabs(a[piv][c])) piv = r;
        if (fabs(a[piv][c]) < 1e-20) return 0;
        for (int k = 0; k < 8; k++) { double t = a[c][k]; a[c][k] = a[piv][k]; a[piv][k] = t; }
        for (int r = 0; r < 4; r++) if (r != c) {
            double q = a[r][c] / a[c][c];
            for (int k = 0; k < 8; k++) a[r][k] -= q * a[c][k];
        }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) out[c * 4 + r] = (float)(a[r][c + 4] / a[r][r]);
    return 1;
}

/* The world -> framebuffer clip map of a call, fitted by least squares from its vertices (`input` world positions to `output`
 * clip positions), column-major; 0 when the call's vertices do not fit one projection (RHLEForest.fitClip). */
static int fit_clip(const HleFrame *f, int call, const uint8_t *input, const uint8_t *output, float M[16])
{
    const HleCall *c = &f->calls[call];
    double ata[16] = { 0 }, atb[4][4] = { { 0 } };
    int n = 0, nsamples = 0;
    float sampleWorld[64][3], sampleClip[64][4];
    int end = c->firstDraw + c->drawCount < f->ndraws ? c->firstDraw + c->drawCount : f->ndraws;
    for (int di = c->firstDraw; di < end; di++) {
        const HleDraw *d = &f->draws[di];
        if (d->kind != 0 || d->n == 0 || d->first + d->n > (uint32_t)f->nverts) continue;
        int step = d->n / 24 > 1 ? (int)(d->n / 24) : 1;
        for (int v = (int)d->first; v < (int)(d->first + d->n); v += step) {
            double x[4] = { vertex_float(input, v, 6), vertex_float(input, v, 7), vertex_float(input, v, 8), 1.0 };
            double y[4] = { vertex_float(output, v, 0), vertex_float(output, v, 1), vertex_float(output, v, 2), vertex_float(output, v, 3) };
            for (int a = 0; a < 4; a++) {
                for (int b = 0; b < 4; b++) ata[a * 4 + b] += x[a] * x[b];
                for (int r = 0; r < 4; r++) atb[r][a] += x[a] * y[r];
            }
            n++;
            if (nsamples < 64) {
                for (int k = 0; k < 3; k++) sampleWorld[nsamples][k] = (float)x[k];
                for (int k = 0; k < 4; k++) sampleClip[nsamples][k] = (float)y[k];
                nsamples++;
            }
        }
    }
    if (n < 8) return 0;
    for (int r = 0; r < 4; r++) {
        double A[16], b[4];
        memcpy(A, ata, sizeof A);
        memcpy(b, atb[r], sizeof b);
        for (int col = 0; col < 4; col++) {
            int piv = col;
            for (int q = col; q < 4; q++) if (fabs(A[q * 4 + col]) > fabs(A[piv * 4 + col])) piv = q;
            if (!(fabs(A[piv * 4 + col]) > 1e-9 * (fabs(A[0]) > 1 ? fabs(A[0]) : 1))) return 0;
            if (piv != col) {
                for (int k = 0; k < 4; k++) { double t = A[col * 4 + k]; A[col * 4 + k] = A[piv * 4 + k]; A[piv * 4 + k] = t; }
                double t = b[col]; b[col] = b[piv]; b[piv] = t;
            }
            for (int q = 0; q < 4; q++) if (q != col) {
                double k = A[q * 4 + col] / A[col * 4 + col];
                for (int j = 0; j < 4; j++) A[q * 4 + j] -= k * A[col * 4 + j];
                b[q] -= k * b[col];
            }
        }
        for (int k = 0; k < 4; k++) M[k * 4 + r] = (float)(b[k] / A[k * 4 + k]);
    }
    /* it must give the vertices' own positions */
    for (int s = 0; s < nsamples; s++) {
        float p[4];
        m4_point(M, v3(sampleWorld[s][0], sampleWorld[s][1], sampleWorld[s][2]), p);
        float d2 = 0;
        for (int k = 0; k < 4; k++) d2 += (p[k] - sampleClip[s][k]) * (p[k] - sampleClip[s][k]);
        if (sqrtf(d2) > 0.05f * maxf(1, fabsf(sampleClip[s][3]))) return 0;
    }
    return 1;
}

/* Whether M maps every vertex of the call's triangle draws (`input` world positions) to its clip position in `output`
 * (RHLEForest.clipFits). */
static int clip_fits(const HleFrame *f, int call, const float M[16], const uint8_t *input, const uint8_t *output)
{
    const HleCall *c = &f->calls[call];
    int n = 0;
    int end = c->firstDraw + c->drawCount < f->ndraws ? c->firstDraw + c->drawCount : f->ndraws;
    for (int di = c->firstDraw; di < end; di++) {
        const HleDraw *d = &f->draws[di];
        if (d->kind != 0 || d->n == 0 || d->first + d->n > (uint32_t)f->nverts) continue;
        for (int v = (int)d->first; v < (int)(d->first + d->n); v++) {
            float p[4];
            m4_point(M, v3(vertex_float(input, v, 6), vertex_float(input, v, 7), vertex_float(input, v, 8)), p);
            float clip[4] = { vertex_float(output, v, 0), vertex_float(output, v, 1), vertex_float(output, v, 2), vertex_float(output, v, 3) };
            float d2 = 0;
            for (int k = 0; k < 4; k++) d2 += (p[k] - clip[k]) * (p[k] - clip[k]);
            if (sqrtf(d2) > 0.05f * maxf(1, fabsf(clip[3]))) return 0;
            n++;
        }
    }
    return n >= 3;
}

/* The camera of a world -> clip map (RHLECamera(projection:)): where clip x, y and w vanish; 0 when degenerate. */
static int camera_eye(const float M[16], float eye[3])
{
    float x[4] = { M[0], M[4], M[8], M[12] }, y[4] = { M[1], M[5], M[9], M[13] }, w[4] = { M[3], M[7], M[11], M[15] };
    float det = x[0] * (y[1] * w[2] - y[2] * w[1]) - x[1] * (y[0] * w[2] - y[2] * w[0]) + x[2] * (y[0] * w[1] - y[1] * w[0]);
    if (fabsf(det) <= 1e-12f) return 0;
    float bx = -x[3], by = -y[3], bw = -w[3];
    eye[0] = (bx * (y[1] * w[2] - y[2] * w[1]) - x[1] * (by * w[2] - y[2] * bw) + x[2] * (by * w[1] - y[1] * bw)) / det;
    eye[1] = (x[0] * (by * w[2] - y[2] * bw) - bx * (y[0] * w[2] - y[2] * w[0]) + x[2] * (y[0] * bw - by * w[0])) / det;
    eye[2] = (x[0] * (y[1] * bw - by * w[1]) - x[1] * (y[0] * bw - by * w[0]) + bx * (y[0] * w[1] - y[1] * w[0])) / det;
    V3 fwd = normalize3(v3(w[0], w[1], w[2])), r = v3(x[0], x[1], x[2]), u = v3(y[0], y[1], y[2]);
    r = sub3(r, mul3(fwd, dot3(r, fwd)));
    u = sub3(u, mul3(fwd, dot3(u, fwd)));
    return length3(r) > 1e-9f && length3(u) > 1e-9f;
}

/* The model-space position (the call's model -> world inverted) of a world point of the game frame's own vertices, in half
 * units: the game's model coordinates are whole or half numbers, so this is exact and stable frame to frame. */
static void model_key(V3 world, const float inverse[16], int32_t out[3])
{
    float m[4];
    m4_point(inverse, world, m);
    for (int k = 0; k < 3; k++) out[k] = (int32_t)roundf(m[k] * 2);
}

/* a tree to add to the draw's list: its species, variant, level, instance */
typedef struct { int species, variant, level; HleTreeInstance instance; } TreeEntry;

/* a model tree to add: its model, level, instance; whether it casts a shadow */
typedef struct { int model, level, casts; HleTreeModelInstance instance; } ModelEntry;

typedef struct {
    HleForest *F;
    const float *M;
    TreeEntry *list;
    int n, cap, failed;
    ModelEntry *models;     /* the draw's model trees */
    int nmodels, capmodels;
    V3 eye;                 /* the camera (the clearance dissolve, the shadow casters) */
    V3 sun;                 /* toward the sun, unit (the shadow casters) */
    HleWallTreeColumn *collect;   /* a wall column being planted: every tree offered, as planted (the cache) */
    HleTrackPathsInView paths;    /* the track's paths as the draw's view sees them */
    int offered, offScreen, atEye, onRoad;   /* RUSH_TREE_DEBUG counts */
#ifdef HLE_FOREST_TEST
    int capture, ncaptured, *capturedModel;   /* hle_forest_test: every model tree as planted, before add_model's culling */
    HleTreeModelInstance *captured;
    float *capturedHeight;
#endif
} DrawTrees;

static void push_entry(DrawTrees *t, const TreeEntry *e)
{
    if (t->failed) return;
    if (t->n == t->cap) {
        int cap = t->cap ? t->cap * 2 : 256;
        TreeEntry *grown = realloc(t->list, sizeof *grown * (size_t)cap);
        if (!grown) { t->failed = 1; return; }
        t->list = grown; t->cap = cap;
    }
    t->list[t->n++] = *e;
}

/* Add a tree: its level of detail by screen height; just above each switch the finer level dissolves into the coarser one (a
 * dither: the finer keeps the clusters / pixels whose hash is under `fade`, the coarser the others). */
static void add_tree(DrawTrees *t, int species, uint64_t seed, const HleTreeInstance *instance, float height)
{
    const float *M = t->M;
    V3 base = v3(instance->base[0], instance->base[1], instance->base[2]);
    float w = M[3] * base.x + M[7] * base.y + M[11] * base.z + M[15];
    float yScale = length3(v3(M[1], M[5], M[9]));
    float size = height * yScale / maxf(1, w) / 2;
    int variant = (int)(seed % (uint64_t)HLE_TREE_VARIANTS);
    int level = 2;
    if (size > HLE_FOREST_LOD_NEAR) level = 0; else if (size > HLE_FOREST_LOD_FAR) level = 1;
    float fade = 1;
    if (level < 2) {
        float x = logf(size / (level == 0 ? HLE_FOREST_LOD_NEAR : HLE_FOREST_LOD_FAR)) / logf(HLE_FOREST_LOD_BAND);
        if (x < 1) fade = maxf(0, x);
    }
    TreeEntry e = { species, variant, level, *instance };
    e.instance.axisX[3] = fade;
    push_entry(t, &e);
    if (fade < 1) {
        TreeEntry c = { species, variant, level + 1, *instance };
        c.instance.axisX[3] = fade + 2;
        push_entry(t, &c);
    }
}

static int grow_array(void **p, int *cap, int need, size_t size)
{
    if (need <= *cap) return 1;
    int c = *cap ? *cap : 16;
    while (c < need) c *= 2;
    void *grown = realloc(*p, size * (size_t)c);
    if (!grown) return 0;
    *p = grown; *cap = c;
    return 1;
}

/* ---- model trees (RHLEForestModels.swift: hle_forest_models.c holds the library, textures and draws) ---- */

static void push_model(DrawTrees *t, int model, int level, int casts, const HleTreeModelInstance *instance)
{
    if (t->failed) return;
    if (!grow_array((void **)&t->models, &t->capmodels, t->nmodels + 1, sizeof *t->models)) { t->failed = 1; return; }
    ModelEntry *e = &t->models[t->nmodels++];
    e->model = model; e->level = level; e->casts = casts; e->instance = *instance;
}

static int beside_track(const HleTrackPathsInView *p, float x, float z);

/* Whether a tree's shadow on the ground (its foot to where the sun puts its top; `up` foot to top, `sun` toward the sun) comes
 * within HLE_TREE_SHADOW_RADIUS of `eye` across the ground (RHLEForest.shadowNearEye). */
static int shadow_near_eye(V3 base, V3 up, V3 sun, V3 eye)
{
    float rx = up.x, rz = up.z;
    if (sun.y > 1e-3f) { rx -= sun.x * (up.y / sun.y); rz -= sun.z * (up.y / sun.y); }
    float length = length2(rx, rz);
    if (length > HLE_TREE_SHADOW_REACH) { rx *= HLE_TREE_SHADOW_REACH / length; rz *= HLE_TREE_SHADOW_REACH / length; }
    float ex = eye.x - base.x, ez = eye.z - base.z, rr = rx * rx + rz * rz;
    float along = rr > 0 ? minf(1, maxf(0, (ex * rx + ez * rz) / rr)) : 0;
    return length2(ex - rx * along, ez - rz * along) <= HLE_TREE_SHADOW_RADIUS;
}

/* Add a model tree (RHLEForest.prepare addModel): off screen (the game's view, a margin for the shadows and the widescreen
 * placement) not drawn; its level by screen height (LOD0 above modelNear, LOD1 above modelFar, else the impostor), the finer level
 * dissolving into the coarser over lodBand above each switch, no finer than `finest`; a tree whose crown reaches the eye dissolves
 * away. */
/* what became of a model tree offered for a frame (RHLEForest.ModelVerdict) */
enum { MODEL_DRAWN, MODEL_DISSOLVING, MODEL_OFF_SCREEN, MODEL_AT_EYE, MODEL_OFF_TRACK };

/* `planted`: a wall's row or a kept one (the road and backdrop rule is theirs; a game tree's model stands where the game's card does) */
static int add_model(DrawTrees *t, int model, const HleTreeModel *m, const HleTreeModelInstance *instance, float height, int finest, int planted)
{
    if (t->collect && grow_array((void **)&t->collect->trees, &t->collect->cap, t->collect->n + 1, sizeof *t->collect->trees)) {
        HleWallTree *w = &t->collect->trees[t->collect->n++];
        w->model = model; w->instance = *instance; w->height = height; w->finest = finest;
    }
    t->offered++;
#ifdef HLE_FOREST_TEST
    if (t->capture) {
        t->captured = realloc(t->captured, sizeof *t->captured * (size_t)(t->ncaptured + 1));
        t->capturedHeight = realloc(t->capturedHeight, sizeof(float) * (size_t)(t->ncaptured + 1));
        t->capturedModel = realloc(t->capturedModel, sizeof(int) * (size_t)(t->ncaptured + 1));
        t->captured[t->ncaptured] = *instance; t->capturedHeight[t->ncaptured] = height; t->capturedModel[t->ncaptured] = model;
        t->ncaptured++;
        return MODEL_DRAWN;
    }
#endif
    const float *M = t->M;
    V3 base = v3(instance->base[0], instance->base[1], instance->base[2]);
    V3 axisY = v3(instance->axisY[0], instance->axisY[1], instance->axisY[2]);
    float yScale = length3(v3(M[1], M[5], M[9]));
    float c[4];
    m4_point(M, add3(base, mul3(axisY, 0.5f)), c);
    float reach = height * 0.8f * yScale;
    if (c[3] + reach < 0 || c[0] - reach > c[3] * 1.6f || c[0] + reach < -c[3] * 1.6f || c[1] - reach > c[3] * 1.3f || c[1] + reach < -c[3] * 1.3f) {
        t->offScreen++;
        return MODEL_OFF_SCREEN;
    }
    float w = M[3] * base.x + M[7] * base.y + M[11] * base.z + M[15];
    float size = height * yScale / maxf(1, w) / 2;
    int level = 2;
    if (size > HLE_TREE_MODEL_NEAR) level = 0; else if (size > HLE_TREE_MODEL_FAR) level = 1;
    if (level < finest) level = finest;   /* (a wall's back two rows never take LOD0) */
    float fade = 1;
    if (level < 2) {
        float x = logf(size / (level == 0 ? HLE_TREE_MODEL_NEAR : HLE_TREE_MODEL_FAR)) / logf(HLE_FOREST_LOD_BAND);
        if (x < 1) fade = maxf(0, x);
    }
    /* a tree the camera passes through (the eye inside its crown or trunk: the game's card was beside the view or off it, e.g. the
     * attract demo's low flyby) dissolves away from the reach of its outermost leaves (and the near plane's) in to its crown radius; any
     * tree the eye is not inside stays whole */
    float scale = length3(v3(instance->axisX[0], instance->axisX[1], instance->axisX[2]));
    float crown = m->crownRadius * scale, leafEdge = maxf(crown * 1.2f, m->radius * scale * HLE_TREE_LEAF_REACH);
    float eyeHeight = dot3(sub3(t->eye, base), axisY) / maxf(1e-3f, dot3(axisY, axisY));
    float clearance = eyeHeight < -0.05f || eyeHeight > 1.05f ? 1 : (length2(t->eye.x - base.x, t->eye.z - base.z) - crown) / (leafEdge - crown);
    if (clearance <= 0) { t->atEye++; return MODEL_AT_EYE; }
    /* off the road (no foot within HLE_TREE_ROAD_CLEARANCE of the track's paths), and not past HLE_TREE_BACKDROP_DISTANCE (planted
     * trees only) */
    if (planted && t->F && !beside_track(&t->paths, base.x, base.z)) { t->onRoad++; return MODEL_OFF_TRACK; }
    /* shadows from the meshes whose shadow comes within HLE_TREE_SHADOW_RADIUS of the camera only */
    int casts = level < 2 && shadow_near_eye(base, axisY, t->sun, t->eye);
    HleTreeModelInstance a = *instance;
    if (clearance < 1) { a.axisX[3] = clearance * fade; push_model(t, model, level, casts, &a); return MODEL_DISSOLVING; }
    a.axisX[3] = fade;
    push_model(t, model, level, casts, &a);
    if (fade < 1) { HleTreeModelInstance b = *instance; b.axisX[3] = fade + 2; push_model(t, model, level + 1, casts && level + 1 < 2, &b); }
    return MODEL_DRAWN;
}

/* A model tree's instance (RHLEForest.modelInstance): its foot at base, height tall along up, width times its own width, turned by
 * angle; tinted toward the palette (the palette colour, and the model's mean brightness its texels are measured against). */
static void model_instance(HleTreeModelInstance *t, const HleTreeModel *m, V3 base, V3 up, float height, float width, float angle,
                           float seed, const HleTreePalette *palette, const float bottom[4], const float top[4])
{
    V3 u = normalize3(up);
    V3 x = v3(cosf(angle), 0, sinf(angle));
    x = normalize3(sub3(x, mul3(u, dot3(x, u))));
    V3 z = v3(x.y * u.z - x.z * u.y, x.z * u.x - x.x * u.z, x.x * u.y - x.y * u.x);
    memset(t, 0, sizeof *t);
    t->base[0] = base.x; t->base[1] = base.y; t->base[2] = base.z; t->base[3] = seed;
    V3 ax = mul3(mul3(x, height), width), ay = mul3(u, height), az = mul3(mul3(z, height), width);
    t->axisX[0] = ax.x; t->axisX[1] = ax.y; t->axisX[2] = ax.z; t->axisX[3] = 0;
    t->axisY[0] = ay.x; t->axisY[1] = ay.y; t->axisY[2] = ay.z; t->axisY[3] = m->crownBottom;
    t->axisZ[0] = az.x; t->axisZ[1] = az.y; t->axisZ[2] = az.z; t->axisZ[3] = m->radius;
    float lf = m->foliageMean[0] * 0.3f + m->foliageMean[1] * 0.59f + m->foliageMean[2] * 0.11f;
    float lb = m->barkMean[0] * 0.3f + m->barkMean[1] * 0.59f + m->barkMean[2] * 0.11f;
    for (int k = 0; k < 3; k++) { t->foliage[k] = palette->foliage[k]; t->bark[k] = palette->bark[k]; }
    t->foliage[3] = maxf(0.02f, lf); t->bark[3] = maxf(0.02f, lb);
    memcpy(t->colourBottom, bottom, sizeof t->colourBottom);
    memcpy(t->colourTop, top, sizeof t->colourTop);
}

/* The palette of a tree or strip texture (RHLEForest.palette): the replacement art when there is one, else the game's texels,
 * cached by key; NULL none. band < 0: a tree. */
static const HleTreePalette *texture_palette(HleForest *F, HleTexCache *textures, const HleFrame *f, int ti, float band)
{
    uint64_t key = f->tex[ti].key;
    for (int k = 0; k < F->npalettes; k++) if (F->palettes[k].key == key) return F->palettes[k].ok ? &F->palettes[k].p : NULL;
    if (!grow_array((void **)&F->palettes, &F->cappalettes, F->npalettes + 1, sizeof *F->palettes)) return NULL;
    struct HleForestPalette *e = &F->palettes[F->npalettes++];
    memset(e, 0, sizeof *e);
    e->key = key;
    int w = 0, h = 0;
    unsigned char *img = textures ? hle_tex_image(textures, ti, f, &w, &h) : NULL;
    if (!img) {   /* (no texture cache: the frame's texels) */
        uint32_t bytes = 0;
        const uint8_t *px = hle_frame_pixels(f, ti, &bytes);
        if (px && (size_t)bytes >= (size_t)f->tex[ti].w * (size_t)f->tex[ti].h * 4) {
            hle_tree_palette(&e->p, px, f->tex[ti].w, f->tex[ti].h, band);
            e->ok = 1;
        }
        return e->ok ? &e->p : NULL;
    }
    hle_tree_palette(&e->p, img, w, h, band >= 0 ? band * (float)h / (float)f->tex[ti].h : -1);
    free(img);
    e->ok = 1;
    return &e->p;
}

static int debug_models(void)
{
    static int known, on;
    if (!known) { const char *e = getenv("RUSH_TREE_DEBUG"); on = e && strcmp(e, "1") == 0; known = 1; }
    return on;
}

/* RUSH_TREE_FORCE=ID (dev): every mapped game tree drawn as that model (the trunk close-up sheet); -2 not set */
static int forced_model(const HleTreeModelLibrary *lib)
{
    const char *e = getenv("RUSH_TREE_FORCE");
    return e && *e ? hle_tree_model_index(lib, e) : -2;
}

/* ---- walls ---- */

/* A wall quad: its two ends (bottom and top corners), texel t at each corner, the vertex colours. */
typedef struct {
    ForestVertex bottom[2], top[2];   /* [end A, end B] */
    float tBottom[2], tTop[2];
    V3 face;                          /* the face's normal by its first triangle's winding (the side the game draws it from: it culls back faces) */
} WallQuad;

typedef struct { float shift[2], origin[2]; } TexelMap;
static V2 texel_of(const TexelMap *m, V2 st) { return v2(st.x * m->shift[0] - m->origin[0] + 0.5f, st.y * m->shift[1] - m->origin[1] + 0.5f); }

static int same_corner(const ForestVertex *a, const ForestVertex *b) { return distance3(a->world, b->world) < 0.5f; }

/* stable insertion sort of a few vertices by texel s (axis 0) or t (axis 1) */
static void sort_by_texel(ForestVertex *v, int n, const TexelMap *m, int axis)
{
    for (int i = 1; i < n; i++) {
        ForestVertex x = v[i];
        V2 tx = texel_of(m, x.st);
        float key = axis ? tx.y : tx.x;
        int j = i - 1;
        while (j >= 0) {
            V2 ty = texel_of(m, v[j].st);
            if (!((axis ? ty.y : ty.x) > key)) break;
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = x;
    }
}

/* The strip draw's quads: triangles paired by a shared edge (a lone triangle is completed as a parallelogram); each end is the
 * pair of corners at one end of the texture's s. */
static int wall_quads(const ForestVertex *tris, int ntris, const TexelMap *tm, WallQuad *out)
{
    unsigned char *used = calloc((size_t)(ntris > 0 ? ntris : 1), 1);
    if (!used) return 0;
    int nq = 0;
    for (int i = 0; i < ntris; i++) {
        if (used[i]) continue;
        used[i] = 1;
        ForestVertex corners[4];
        int nc = 3;
        memcpy(corners, &tris[i * 3], sizeof(ForestVertex) * 3);
        for (int j = 0; j < ntris; j++) {
            if (used[j]) continue;
            int shared = 0;
            for (int k = 0; k < 3; k++) {
                int in = 0;
                for (int c = 0; c < 3; c++) if (same_corner(&corners[c], &tris[j * 3 + k])) in = 1;
                shared += in;
            }
            if (shared != 2) continue;
            used[j] = 1;
            for (int k = 0; k < 3; k++) {
                int in = 0;
                for (int c = 0; c < 3; c++) if (same_corner(&corners[c], &tris[j * 3 + k])) in = 1;
                if (!in) { corners[nc++] = tris[j * 3 + k]; break; }
            }
            break;
        }
        if (nc == 3) {   /* the 4th corner: across the longest edge (the quad's diagonal) */
            static const int EDGES[3][3] = { { 0, 1, 2 }, { 1, 2, 0 }, { 0, 2, 1 } };
            int e = 0;
            for (int k = 1; k < 3; k++)
                if (distance3(corners[EDGES[e][0]].world, corners[EDGES[e][1]].world) <
                    distance3(corners[EDGES[k][0]].world, corners[EDGES[k][1]].world)) e = k;
            const ForestVertex *a = &corners[EDGES[e][0]], *c = &corners[EDGES[e][1]], *b = &corners[EDGES[e][2]];
            ForestVertex d;
            d.world = sub3(add3(a->world, c->world), b->world);
            d.gameWorld = sub3(add3(a->gameWorld, c->gameWorld), b->gameWorld);
            d.st = v2(a->st.x + c->st.x - b->st.x, a->st.y + c->st.y - b->st.y);
            for (int k = 0; k < 4; k++) d.rgba[k] = (a->rgba[k] + c->rgba[k]) / 2;
            corners[nc++] = d;
        }
        if (nc != 4) continue;
        sort_by_texel(corners, 4, tm, 0);
        ForestVertex endA[2] = { corners[0], corners[1] }, endB[2] = { corners[2], corners[3] };
        sort_by_texel(endA, 2, tm, 1);
        sort_by_texel(endB, 2, tm, 1);
        if (!(distance3(endA[0].world, endB[0].world) > 1)) continue;
        WallQuad *q = &out[nq++];
        q->bottom[0] = endA[0]; q->bottom[1] = endB[0]; q->top[0] = endA[1]; q->top[1] = endB[1];
        q->tBottom[0] = texel_of(tm, endA[0].st).y; q->tBottom[1] = texel_of(tm, endB[0].st).y;
        q->tTop[0] = texel_of(tm, endA[1].st).y; q->tTop[1] = texel_of(tm, endB[1].st).y;
        V3 e1 = sub3(tris[i * 3 + 1].world, tris[i * 3].world), e2 = sub3(tris[i * 3 + 2].world, tris[i * 3].world);
        q->face = v3(e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x);
    }
    free(used);
    return nq;
}

static int wall_end_joined(HleForest *F, const WallQuad *q, int e, const int32_t model[3], int64_t entry, const WallQuad *all, int nall)
{
    int32_t key[4] = { model[0], model[1], model[2], (int32_t)entry };
    for (int k = 0; k < F->njoined; k++)
        if (memcmp(F->joinedEnds[k], key, sizeof key) == 0) return 1;
    V3 p = q->bottom[e].world;
    int hit = 0;
    for (int k = 0; k < nall && !hit; k++) {
        const WallQuad *o = &all[k];
        int other = o->bottom[0].world.x != q->bottom[0].world.x || o->bottom[0].world.y != q->bottom[0].world.y ||
                    o->bottom[0].world.z != q->bottom[0].world.z || o->bottom[1].world.x != q->bottom[1].world.x ||
                    o->bottom[1].world.y != q->bottom[1].world.y || o->bottom[1].world.z != q->bottom[1].world.z;
        if (other && (distance3(o->bottom[0].world, p) < 2 || distance3(o->bottom[1].world, p) < 2)) hit = 1;
    }
    if (hit && grow_array((void **)&F->joinedEnds, &F->capjoined, F->njoined + 1, sizeof *F->joinedEnds))
        memcpy(F->joinedEnds[F->njoined++], key, sizeof key);
    return hit;
}

/* one wall-layer vertex as an RDLF record (40 bytes: framebuffer clip through m, st, world, rgba) */
static void layer_record(uint8_t *out, const float m[16], V3 w, V2 st, const float rgba[4])
{
    float p[4];
    m4_point(m, w, p);
    float floats[9] = { p[0], p[1], p[2], p[3], st.x, st.y, w.x, w.y, w.z };
    memcpy(out, floats, sizeof floats);
    for (int k = 0; k < 4; k++) out[36 + k] = (uint8_t)minf(255, maxf(0, rgba[k] * 255));
}

/* a point of a wall layer: its world position, st and colour */
typedef struct { V3 w; V2 st; float rgba[4]; } LayerPoint;
static LayerPoint layer_lerp(const LayerPoint *p, const LayerPoint *r, float u)
{
    LayerPoint o;
    o.w = add3(p->w, mul3(sub3(r->w, p->w), u));
    o.st = v2(p->st.x + (r->st.x - p->st.x) * u, p->st.y + (r->st.y - p->st.y) * u);
    for (int k = 0; k < 4; k++) o.rgba[k] = p->rgba[k] + (r->rgba[k] - p->rgba[k]) * u;
    return o;
}
/* a slow wave along a wall in model space (the same at a shared end: continuous across quads) */
static float wall_wave(const int32_t m[3], int k)
{
    float x = (float)m[0] * 0.5f, z = (float)m[2] * 0.5f, phase = (float)k * 2.1f;
    return 0.5f + 0.5f * (0.6f * sinf(x * 0.0013f + z * 0.0009f + 1.7f + phase) + 0.4f * sinf(x * 0.0031f - z * 0.0027f + 0.3f + phase));
}
/* the wall's height at end e: its whole column (a wall can be quads stacked in bands of t) */
static float wall_column_height(const WallQuad *q, int e, const WallQuad *all, int nall)
{
    V3 p = q->bottom[e].world;
    float low = minf(p.y, q->top[e].world.y), high = maxf(p.y, q->top[e].world.y);
    for (int k = 0; k < nall; k++)
        for (int oe = 0; oe < 2; oe++) {
            const WallQuad *o = &all[k];
            if (!(length2(o->bottom[oe].world.x - p.x, o->bottom[oe].world.z - p.z) < 2)) continue;
            low = minf(minf(low, o->bottom[oe].world.y), o->top[oe].world.y);
            high = maxf(maxf(high, o->bottom[oe].world.y), o->top[oe].world.y);
        }
    return high - low;
}

/* A wall's depth (RHLEForest.wallLayers): 3 layers of its own strip close behind it, each a little further back and darker, its
 * texture shifted along (the repeats do not line up; one shift per wall and layer, so joined quads stay continuous) and its canopy
 * band raised a little, by an amount that wanders along the wall. A layer is the strip in two parts: its opaque body (t below
 * `band`, the texture's lowest row with sky in it), stretched to meet the raised band and hidden behind the strip in front, and the
 * band itself at its own size with its own alpha cut-out, so the sky shows between the treetops of every layer. An open end steps in
 * from layer to layer (a taper, no slab). Appends up to 36 records to F's layer records (positions through M) and their previous
 * positions (through P). */
static int wall_layers(HleForest *F, const WallQuad *q, const WallQuad *all, int nall, const float M[16], const float P[16],
                       const TexelMap *tm, float textureWidth, float band, const float inverse[16], int64_t entry, uint64_t textureKey,
                       const float eye[3], V3 sun)
{
    V3 a = q->bottom[0].world, b = q->bottom[1].world;
    V3 along = sub3(b, a);
    float length = length2(along.x, along.z);
    /* the wall's height at each end: its whole column, so stacked quads' layers move back and rise together */
    float height = (wall_column_height(q, 0, all, nall) + wall_column_height(q, 1, all, nall)) / 2;
    if (!(length > 1) || !(height > 1)) return 1;
    V3 behind = normalize3(v3(-along.z, 0, along.x));
    if (dot3(behind, sub3(div3(add3(a, b), 2), v3(eye[0], eye[1], eye[2]))) < 0) behind = neg3(behind);
    int32_t modelA[3], modelB[3];
    model_key(q->bottom[0].gameWorld, inverse, modelA);
    model_key(q->bottom[1].gameWorld, inverse, modelB);
    int openA = !wall_end_joined(F, q, 0, modelA, entry, all, nall);
    int openB = !wall_end_joined(F, q, 1, modelB, entry, all, nall);
    float lit = 1 + 0.2f * (dot3(neg3(behind), sun) - 0.2f);   /* the gentle sun on the wall's face (toward the road) */
    size_t need = F->nlayerBytes + 3 * 2 * 6 * HLE_VERTEX_STRIDE;
    if (need > F->caplayerBytes) {
        size_t cap = F->caplayerBytes ? F->caplayerBytes * 2 : 64 * 1024;
        while (cap < need) cap *= 2;
        uint8_t *grown = realloc(F->layerBytes, cap), *grownPrev = grown ? realloc(F->layerPrevBytes, cap) : NULL;
        if (grown) F->layerBytes = grown;
        if (!grown || !grownPrev) return 0;
        F->layerPrevBytes = grownPrev; F->caplayerBytes = cap;
    }
    static const float DEPTH[4] = { 0, 0.25f, 0.5f, 0.8f };
    for (int k = 1; k <= 3; k++) {
        float layer = (float)k;
        float depth = height * DEPTH[k];
        int64_t values[3] = { entry, (int64_t)textureKey, k };
        HleForestRandom rng = random_from(hle_forest_hash(values, 3));
        float sShift = RANGE(&rng, 0.2f, 0.8f) * textureWidth / maxf(tm->shift[0], 1e-6f);
        float shade = powf(0.84f, layer) * lit;
        float inset = minf(0.45f, height * 0.15f * layer / length);
        float u0 = openA ? inset : 0, u1 = openB ? 1 - inset : 1;
        float raise[2] = { height * (0.025f * layer - 0.05f + 0.12f * wall_wave(modelA, k)),
                           height * (0.025f * layer - 0.05f + 0.12f * wall_wave(modelB, k)) };
        /* rows: the ground, the band's foot (raised), the top (raised) */
        LayerPoint rows[3][2];
        for (int r = 0; r < 3; r++)
            for (int e = 0; e < 2; e++) {
                float t = r == 0 ? q->tBottom[e] : r == 1 ? minf(band, q->tTop[e]) : q->tTop[e];
                int raised = r > 0;
                float span = q->tTop[e] - q->tBottom[e];
                float f = span > 1e-3f ? minf(1, maxf(0, (t - q->tBottom[e]) / span)) : 1;
                const ForestVertex *bottom = &q->bottom[e], *top = &q->top[e];
                V3 up = sub3(top->world, bottom->world);
                LayerPoint *pt = &rows[r][e];
                pt->w = add3(add3(add3(bottom->world, mul3(up, f)), mul3(normalize3(up), raised ? raise[e] : 0)), mul3(behind, depth));
                float rgba[4];
                for (int i = 0; i < 4; i++) rgba[i] = bottom->rgba[i] + (top->rgba[i] - bottom->rgba[i]) * f;
                pt->st = v2(bottom->st.x + (top->st.x - bottom->st.x) * f + sShift, bottom->st.y + (top->st.y - bottom->st.y) * f + 0);
                pt->rgba[0] = rgba[0] * shade; pt->rgba[1] = rgba[1] * shade; pt->rgba[2] = rgba[2] * shade; pt->rgba[3] = rgba[3];
            }
        for (int r = 0; r < 2; r++) {
            LayerPoint c[4];   /* end A low, end B low, end B high, end A high */
            c[0] = layer_lerp(&rows[r][0], &rows[r][1], u0);
            c[1] = layer_lerp(&rows[r][0], &rows[r][1], u1);
            c[2] = layer_lerp(&rows[r + 1][0], &rows[r + 1][1], u1);
            c[3] = layer_lerp(&rows[r + 1][0], &rows[r + 1][1], u0);
            if (distance3(c[3].w, c[0].w) < 1e-3f && distance3(c[2].w, c[1].w) < 1e-3f) continue;
            static const int ORDER[6] = { 0, 1, 2, 0, 2, 3 };
            for (int i = 0; i < 6; i++) {
                const LayerPoint *pt = &c[ORDER[i]];
                layer_record(F->layerBytes + F->nlayerBytes, M, pt->w, pt->st, pt->rgba);
                layer_record(F->layerPrevBytes + F->nlayerBytes, P, pt->w, pt->st, pt->rgba);
                F->nlayerBytes += HLE_VERTEX_STRIDE;
            }
        }
    }
    return 1;
}

/* A forest strip texture's canopy band: the lowest texel row with sky in it (more than 2% of the row clear; rows below are the
 * opaque body), cached by key (RHLEForest.wallBand). */
static float wall_band(HleForest *F, const HleFrame *f, int ti)
{
    uint64_t key = f->tex[ti].key;
    for (int k = 0; k < F->nwallBands; k++) if (F->wallBands[k].key == key) return F->wallBands[k].band;
    const HleTexInfo *info = &f->tex[ti];
    float band = (float)info->h;
    uint32_t bytes = 0;
    const uint8_t *px = hle_frame_pixels(f, ti, &bytes);
    if (px && (size_t)bytes >= (size_t)info->w * (size_t)info->h * 4)
        for (int y = 0; y < info->h; y++) {
            int clear = 0;
            for (int x = 0; x < info->w; x++) if (px[((size_t)y * (size_t)info->w + (size_t)x) * 4 + 3] <= 127) clear++;
            if (clear * 50 > info->w) { band = (float)y; break; }
        }
    if (grow_array((void **)&F->wallBands, &F->capwallBands, F->nwallBands + 1, sizeof *F->wallBands)) {
        F->wallBands[F->nwallBands].key = key; F->wallBands[F->nwallBands].band = band; F->nwallBands++;
    }
    return band;
}

/* A strip texture's opaque top per texel column (RHLEForest.wallTops), cached by key; NULL (n 0) when its texels are not known. */
static const float *wall_tops(HleForest *F, const HleFrame *f, int ti, int *n)
{
    uint64_t key = f->tex[ti].key;
    for (int k = 0; k < F->nwallTops; k++) if (F->wallTops[k].key == key) { *n = F->wallTops[k].n; return F->wallTops[k].tops; }
    const HleTexInfo *info = &f->tex[ti];
    uint32_t bytes = 0;
    const uint8_t *px = hle_frame_pixels(f, ti, &bytes);
    float *tops = NULL;
    int w = 0;
    if (px && (size_t)bytes >= (size_t)info->w * (size_t)info->h * 4 && (tops = calloc((size_t)info->w, sizeof *tops)) != NULL) {
        w = info->w;
        for (int x = 0; x < info->w; x++)
            for (int y = info->h - 1; y >= 0; y--)
                if (px[((size_t)y * (size_t)info->w + (size_t)x) * 4 + 3] > 127) { tops[x] = (float)(y + 1); break; }
    }
    if (grow_array((void **)&F->wallTops, &F->capwallTops, F->nwallTops + 1, sizeof *F->wallTops)) {
        F->wallTops[F->nwallTops].key = key; F->wallTops[F->nwallTops].tops = tops; F->wallTops[F->nwallTops].n = w; F->nwallTops++;
    } else { free(tops); tops = NULL; w = 0; }
    *n = w;
    return tops;
}

/* The strip art's opaque top over u +- halfWidth along column q (texel map tm), as a share of the column's height
 * (RHLEForest.wallCanopy): the highest of the columns' tops (texel s wraps), 1 when the texels are not known. */
static float wall_canopy(const WallQuad *q, const float *tops, int n, const TexelMap *tm, float u, float halfWidth)
{
    if (!tops || n <= 0) return 1;
    float tb = q->tBottom[0] + (q->tBottom[1] - q->tBottom[0]) * u, tt = q->tTop[0] + (q->tTop[1] - q->tTop[0]) * u;
    if (!(tt - tb > 1e-3f)) return 1;
    float sA = texel_of(tm, q->bottom[0].st).x, sB = texel_of(tm, q->bottom[1].st).x;
    float s0 = sA + (sB - sA) * maxf(0, u - halfWidth), s1 = sA + (sB - sA) * minf(1, u + halfWidth);
    int lo = (int)floorf(minf(s0, s1)), hi = (int)floorf(maxf(s0, s1));
    int stride = (hi - lo) / 64 > 1 ? (hi - lo) / 64 : 1;
    float top = 0;
    for (int s = lo; s <= hi; s += stride) top = maxf(top, tops[((s % n) + n) % n]);
    return minf(1, maxf(0, (top - tb) / (tt - tb)));
}

/* Whether ground point p stands in front of a strip column of all other than q, or less than clearance behind it (its drawn face's
 * side is the front: the game culls a strip's back faces, so that is the side toward the eye), within reach of it and across its
 * length (RHLEForest.standsBeforeStrip). */
static int stands_before_strip(V3 p, const WallQuad *q, const WallQuad *all, int nall, V3 eye, float clearance, float reach)
{
    for (int k = 0; k < nall; k++) {
        const WallQuad *o = &all[k];
        V3 a = o->bottom[0].world, b = o->bottom[1].world;
        if (a.x == q->bottom[0].world.x && a.y == q->bottom[0].world.y && a.z == q->bottom[0].world.z &&
            b.x == q->bottom[1].world.x && b.y == q->bottom[1].world.y && b.z == q->bottom[1].world.z) continue;
        float ax = b.x - a.x, az = b.z - a.z, length = length2(ax, az);
        if (!(length > 1)) continue;
        float dx = ax / length, dz = az / length, rx = p.x - a.x, rz = p.z - a.z;
        float u = rx * dx + rz * dz;
        if (!(u > 0) || !(u < length)) continue;
        float nx = -dz, nz = dx;
        float fx = o->face.x, fz = o->face.z;
        float tx = eye.x - (a.x + b.x) / 2, tz = eye.z - (a.z + b.z) / 2;
        if (fx * tx + fz * tz < 0) { fx = -fx; fz = -fz; }
        if (nx * fx + nz * fz < 0) { nx = -nx; nz = -nz; }
        float side = rx * nx + rz * nz;
        if (side > -clearance && side < reach) return 1;
    }
    return 0;
}

/* The draw's own triangles (its vertex records as the game gave them) that stand on one of the columns (their middle within a
 * column's length and a few units of its line, plus its lean): the game's whole strip there, appended to the layer records
 * (RHLEForest.stripTriangles). */
static int strip_triangles(HleForest *F, const HleDraw *d, const WallQuad *columns, int ncolumns, const uint8_t *cur, const uint8_t *prev)
{
    for (uint32_t v = d->first; v + 2 < d->first + d->n; v += 3) {
        float mx = 0, mz = 0;
        for (int k = 0; k < 3; k++) { mx += vertex_float(cur, (int)v + k, 6) / 3; mz += vertex_float(cur, (int)v + k, 8) / 3; }
        int on = 0;
        for (int c = 0; c < ncolumns && !on; c++) {
            const WallQuad *q = &columns[c];
            float ax = q->bottom[0].world.x, az = q->bottom[0].world.z, bx = q->bottom[1].world.x, bz = q->bottom[1].world.z;
            float lx = bx - ax, lz = bz - az, length = length2(lx, lz);
            if (!(length > 1)) continue;
            float u = ((mx - ax) * lx + (mz - az) * lz) / (length * length);
            float lean = maxf(length2(q->top[0].world.x - ax, q->top[0].world.z - az), length2(q->top[1].world.x - bx, q->top[1].world.z - bz));
            on = u > -0.01f && u < 1.01f && fabsf(((mx - ax) * -lz + (mz - az) * lx) / length) < 8 + lean;
        }
        if (!on) continue;
        size_t need = F->nlayerBytes + 3 * HLE_VERTEX_STRIDE;
        if (need > F->caplayerBytes) {
            size_t cap = F->caplayerBytes ? F->caplayerBytes * 2 : 64 * 1024;
            while (cap < need) cap *= 2;
            uint8_t *grown = realloc(F->layerBytes, cap), *grownPrev = grown ? realloc(F->layerPrevBytes, cap) : NULL;
            if (grown) F->layerBytes = grown;
            if (!grown || !grownPrev) return 0;
            F->layerPrevBytes = grownPrev; F->caplayerBytes = cap;
        }
        memcpy(F->layerBytes + F->nlayerBytes, cur + (size_t)v * HLE_VERTEX_STRIDE, 3 * HLE_VERTEX_STRIDE);
        memcpy(F->layerPrevBytes + F->nlayerBytes, (prev ? prev : cur) + (size_t)v * HLE_VERTEX_STRIDE, 3 * HLE_VERTEX_STRIDE);
        F->nlayerBytes += 3 * HLE_VERTEX_STRIDE;
    }
    return 1;
}

/* ---- walls of model trees ---- */

static int ends_meet(const ForestVertex a[2], const ForestVertex b[2])
{
    return distance3(a[0].world, b[0].world) < 2 && distance3(a[1].world, b[1].world) < 2;
}

/* A wall's columns (RHLEForest.wallColumns): each quad that stands on no other (its bottom edge is no other quad's top edge),
 * reaching up through the quads stacked on it (a strip built in bands of t is one wall). out: room for nq. */
static int wall_columns(const WallQuad *quads, int nq, WallQuad *out)
{
    int n = 0;
    for (int i = 0; i < nq; i++) {
        int onOther = 0;
        for (int k = 0; k < nq && !onOther; k++) if (ends_meet(quads[k].top, quads[i].bottom)) onOther = 1;
        if (onOther) continue;
        WallQuad column = quads[i];
        for (int steps = 0; steps < nq; steps++) {
            int above = -1;
            for (int k = 0; k < nq && above < 0; k++) if (ends_meet(column.top, quads[k].bottom)) above = k;
            if (above < 0) break;
            memcpy(column.top, quads[above].top, sizeof column.top);
            memcpy(column.tTop, quads[above].tTop, sizeof column.tTop);
        }
        out[n++] = column;
    }
    return n;
}

/* whether column c stands on one of quads (a draw's own columns, the bands of other draws included) */
static int column_of(const WallQuad *c, const WallQuad *quads, int nq)
{
    for (int k = 0; k < nq; k++)
        if (distance3(quads[k].bottom[0].world, c->bottom[0].world) < 0.01f && distance3(quads[k].bottom[1].world, c->bottom[1].world) < 0.01f)
            return 1;
    return 0;
}

/* a wall column's key in the cache (RHLEForest.wallColumnKey): its texture, its object and its foot's corners in model space (half
 * units: exact and the same every frame, whatever the refresh's world positions round to) */
static uint64_t wall_column_key(const WallQuad *q, uint64_t texture, const float inverse[16], int64_t entry)
{
    int32_t a[3], b[3];
    model_key(q->bottom[0].gameWorld, inverse, a);
    model_key(q->bottom[1].gameWorld, inverse, b);
    int64_t values[8] = { (int64_t)texture, entry, a[0], a[1], a[2], b[0], b[1], b[2] };
    return hle_forest_hash(values, 8);
}
static HleWallTreeColumn *cached_column(HleForest *F, uint64_t key)
{
    for (int k = 0; k < F->nwallTreeColumns; k++) if (F->wallTreeColumns[k].key == key) return &F->wallTreeColumns[k];
    return NULL;
}
static int has_key(const uint64_t *keys, int n, uint64_t key)
{
    for (int k = 0; k < n; k++) if (keys[k] == key) return 1;
    return 0;
}
/* whether a column of this frame stands where cached column c does: its middle within a quarter of its length of a column's foot */
/* moves a point (x, z) kept in column c's space into `here` (the eye has moved since it was planted) */
static void column_point_in(const HleWallTreeColumn *c, const float p[2], const HleFrameSpace *here, float out[2])
{
    float in[3] = { p[0], 0, p[1] }, g[3], q[3];
    hle_frame_space_game(&c->space, in, g);
    hle_frame_space_frame(here, g, q);
    out[0] = q[0]; out[1] = q[2];
}
static int column_covered(const HleWallTreeColumn *c, const HleFrameSpace *here, const WallQuad *columns, int ncolumns)
{
    float a[2], b[2];
    column_point_in(c, c->a, here, a);
    column_point_in(c, c->b, here, b);
    float mid[2] = { (a[0] + b[0]) / 2, (a[1] + b[1]) / 2 };
    float reach = maxf(1, length2(a[0] - b[0], a[1] - b[1]) * 0.25f);
    for (int k = 0; k < ncolumns; k++) {
        float s0[2] = { columns[k].bottom[0].world.x, columns[k].bottom[0].world.z }, s1[2] = { columns[k].bottom[1].world.x, columns[k].bottom[1].world.z };
        float d[2] = { s1[0] - s0[0], s1[1] - s0[1] }, dd = d[0] * d[0] + d[1] * d[1];
        float t = dd > 1e-6f ? minf(1, maxf(0, ((mid[0] - s0[0]) * d[0] + (mid[1] - s0[1]) * d[1]) / dd)) : 0;
        if (length2(s0[0] + d[0] * t - mid[0], s0[1] + d[1] * t - mid[1]) < reach) return 1;
    }
    return 0;
}
static int compare_column_key(const void *a, const void *b)
{
    uint64_t x = (*(HleWallTreeColumn *const *)a)->key, y = (*(HleWallTreeColumn *const *)b)->key;
    return x < y ? -1 : x > y ? 1 : 0;
}

static int same_end(V3 a, V3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

/* A wall draw all of whose column ends are past HLE_TREE_BACKDROP_DISTANCE from the track's paths: a backdrop, it keeps the game's
 * strip (no model trees). */
static int backdrop_wall(const HleTrackPathsInView *p, const WallQuad *quads, int nq)
{
    if (hle_track_paths_in_view_empty(p)) return 0;
    for (int k = 0; k < nq; k++)
        for (int e = 0; e < 2; e++)
            if (hle_track_paths_in_view_nearest(p, quads[k].bottom[e].world.x, quads[k].bottom[e].world.z, HLE_TREE_BACKDROP_DISTANCE, NULL, NULL, NULL)) return 0;
    return 1;
}

/* What wall_trees did with a column (RHLEForest.WallTreesResult): the trees it offered and those add_model drew (or is dissolving),
 * those it turned away (toward the road, in front of another strip), and whether the column is a piece of strip on its own (neither
 * end joined to another: its rows taper away to a few trees). */
typedef struct { int offered, kept, turnedAway, isolated; } WallTreesResult;

/* The forest strip's rows of trees along wall column q (RHLEForest.wallTrees): 4 rows a crown's reach behind its foot and then
 * (0.1 / 0.32 / 0.55 / 0.8 of the wall's visible height) x 0.8 further back, trees about the strip's visible height (its art's
 * opaque top: tops / tm; taller further back, none over the art's top where it stands and HLE_WALL_CANOPY_MARGIN), spaced well inside
 * their crowns' width (dense), each row offset half a step from the one in front, the back two rows from the far ids when given; an
 * open end (no column of any wall draw within 4 units of it across the ground) tapers: shorter, back rows stopping earlier, crowns
 * kept mostly inside the strip; no tree in front of another strip or within a crown of it. Everything comes from the quad's model
 * position (the same trees every frame and on every machine). */
static WallTreesResult wall_trees(DrawTrees *t, const WallQuad *q, const WallQuad *all, int nall, const HleTreeModelMap *ids, const HleTreeModelMap *farIds,
                                  HleTreeModelLibrary *lib, const HleTreePalette *palette, const float inverse[16], int64_t entry, V3 eye,
                                  const float *tops, int ntops, const TexelMap *tm)
{
    WallTreesResult result = { 0, 0, 0, 0 };
    HleForest *F = t->F;
    V3 a = q->bottom[0].world, b = q->bottom[1].world;
    V3 along = sub3(b, a);
    float length = length2(along.x, along.z);
    float quadHeight = (distance3(q->top[0].world, a) + distance3(q->top[1].world, b)) / 2;
    /* the rows are sized by the strip's visible height: its art's highest opaque top along the quad */
    float visible = 0;
    for (int k = 0; k < 10; k++) visible = maxf(visible, wall_canopy(q, tops, ntops, tm, 0.05f + 0.1f * (float)k, 0.05f));
    float height = quadHeight * visible;
    if (!(length > 1) || !(height > 1)) return result;
    int32_t modelA[3], modelB[3];
    model_key(q->bottom[0].gameWorld, inverse, modelA);
    model_key(q->bottom[1].gameWorld, inverse, modelB);
    int64_t values[7] = { entry, modelA[0], modelA[1], modelA[2], modelB[0], modelB[1], modelB[2] };
    uint64_t quadSeed = hle_forest_hash(values, 7);
    /* the strip's back: away from the face the game draws (it culls a strip's back faces, so the face seen is its front: toward the
     * road it lines, even where the nearest stretch of track is behind it), decided once and kept */
    V3 behind = normalize3(v3(-along.z, 0, along.x));
    int known = -1;
    for (int k = 0; k < F->nwallSides && known < 0; k++) if (F->wallSides[k].seed == quadSeed) known = k;
    if (known >= 0) behind = mul3(behind, F->wallSides[known].side);
    else {
        V3 mid = div3(add3(a, b), 2);
        V3 front = dot3(q->face, sub3(eye, mid)) >= 0 ? q->face : neg3(q->face);
        float side = dot3(behind, front) > 0 ? -1.0f : 1.0f;
        if (grow_array((void **)&F->wallSides, &F->capwallSides, F->nwallSides + 1, sizeof *F->wallSides)) {
            F->wallSides[F->nwallSides].seed = quadSeed; F->wallSides[F->nwallSides].side = side; F->nwallSides++;
        }
        behind = mul3(behind, side);
    }
    /* an end another column (of any wall draw) continues from: within a few units across the ground (stacked or stepped strips
     * meet at different heights) */
    int open[2];
    for (int e = 0; e < 2; e++) {
        V3 p = e == 0 ? a : b;
        int joined = 0;
        for (int k = 0; k < nall && !joined; k++) {
            const WallQuad *o = &all[k];
            if (same_end(o->bottom[0].world, a) && same_end(o->bottom[1].world, b)) continue;
            if (length2(o->bottom[0].world.x - p.x, o->bottom[0].world.z - p.z) < 4 || length2(o->bottom[1].world.x - p.x, o->bottom[1].world.z - p.z) < 4)
                joined = 1;
        }
        open[e] = !joined;
    }
    int openA = open[0], openB = open[1];
    result.isolated = openA && openB;
    V3 up = normalize3(div3(sub3(add3(sub3(q->top[0].world, a), q->top[1].world), b), 2));
    int nearIds[64], farList[64], nnear = 0, nfar = 0;
    for (int k = 0; ids && k < ids->n && nnear < 64; k++) if (hle_tree_model(lib, ids->models[k])) nearIds[nnear++] = ids->models[k];
    for (int k = 0; farIds && k < farIds->n && nfar < 64; k++) if (hle_tree_model(lib, farIds->models[k])) farList[nfar++] = farIds->models[k];
    if (nnear == 0) return result;
    static const float DEPTH[4] = { 0.1f, 0.32f, 0.55f, 0.8f }, STEP[4] = { 0.22f, 0.24f, 0.26f, 0.3f };
    static const float SIZE[4][2] = { { 0.72f, 1.0f }, { 0.85f, 1.12f }, { 0.95f, 1.25f }, { 1.05f, 1.4f } };
    for (int row = 0; row < 4; row++) {
        const int *models = row >= 2 && nfar > 0 ? farList : nearIds;
        int nmodels = row >= 2 && nfar > 0 ? nfar : nnear;
        HleForestRandom rng = random_from(quadSeed + (uint64_t)row * 0x9E37ull);
        float depth = height * DEPTH[row];
        float step = height * STEP[row];
        float x = step * (0.5f * (float)row + RANGE(&rng, 0, 0.4f));
        while (x < length) {
            float distEnd = minf(openA ? x : INFINITY, openB ? length - x : INFINITY);
            float taperLength = height * (0.6f + 0.5f * (float)row);
            float taper = isinf(distEnd) ? 1 : minf(1, distEnd / taperLength);
            int model = models[(int)(hle_forest_random_next(&rng) % (uint64_t)nmodels)];
            const HleTreeModel *m = &lib->models[model];
            float h = height * RANGE(&rng, SIZE[row][0], SIZE[row][1]) * (0.55f + 0.45f * taper);
            /* no taller than the strip's art where the tree stands, and a margin (the strip is what the game shows: the buildings and
             * landmarks above it stay in sight) */
            float u = x / length;
            float heightHere = distance3(q->top[0].world, a) * (1 - u) + distance3(q->top[1].world, b) * u;   /* a trapezoid's */
            h = minf(h, heightHere * wall_canopy(q, tops, ntops, tm, u, m->crownRadius * h * 0.5f / length) * HLE_WALL_CANOPY_MARGIN);
            /* the far rows' ready-made trees are slim: wider, so their crowns meet */
            float angle = RANGE(&rng, 0, 2 * FOREST_PI);
            float width = RANGE(&rng, 0.9f, 1.12f) * (row >= 2 && nfar > 0 ? 1.4f : 1);
            float seed = UNIT(&rng);
            float lateral = RANGE(&rng, -0.08f, 0.08f) * height;
            /* at an open end the crown stays mostly inside the strip: past its end the strip no longer hides the trunk and the leaves
             * would float against the sky (a 40% overhang is the crown's thin edge) */
            float crown = m->crownRadius * h * width * 0.6f;
            int inside = (!openA || x >= crown) && (!openB || x <= length - crown);
            /* where the strip's art is clear (a gap in its trees) or low, no tree */
            if (inside && (row == 0 || taper > 0.3f) && h > height * 0.25f) {
                /* the whole crown behind the strip: what the game stands in front of the strip (a building against it) stays in front
                 * of the trees */
                float crownReach = m->crownRadius * h * width;
                V3 foot = sub3(add3(add3(a, mul3(along, u)), mul3(behind, crownReach + maxf(0, depth * 0.8f + lateral))), mul3(up, 0.04f * h));
                /* and behind every strip near it, not only its own: past a bend of the wall a row would stand in front of the next
                 * strip, and of what the game puts in the bend */
                if (stands_before_strip(foot, q, all, nall, eye, crownReach, height * 1.2f + crownReach)) {
                    result.turnedAway++; x += step * RANGE(&rng, 0.7f, 1.3f); continue;
                }
                /* behind the strip means no nearer the road than the strip: a row that reaches round a curve toward the track (or
                 * across it) is cut there */
                if (!hle_track_paths_in_view_empty(&t->paths)) {
                    V3 strip = add3(a, mul3(along, u));
                    float stripRoad = HLE_TREE_BACKDROP_DISTANCE;
                    hle_track_paths_in_view_nearest(&t->paths, strip.x, strip.z, HLE_TREE_BACKDROP_DISTANCE, NULL, NULL, &stripRoad);
                    if (hle_track_paths_in_view_nearest(&t->paths, foot.x, foot.z, stripRoad - 50, NULL, NULL, NULL)) {
                        result.turnedAway++; x += step * RANGE(&rng, 0.7f, 1.3f); continue;
                    }
                }
                float shade = powf(0.9f, (float)row);
                float bottom[4], top[4];
                for (int k = 0; k < 4; k++) {
                    bottom[k] = (q->bottom[0].rgba[k] + (q->bottom[1].rgba[k] - q->bottom[0].rgba[k]) * u) * (k < 3 ? shade : 1);
                    top[k] = (q->top[0].rgba[k] + (q->top[1].rgba[k] - q->top[0].rgba[k]) * u) * (k < 3 ? shade : 1);
                }
                HleTreeModelInstance inst;
                model_instance(&inst, m, foot, up, h, width, angle, seed, palette, bottom, top);
                int verdict = add_model(t, model, m, &inst, h, row >= 2 ? 1 : 0, 1);
                result.offered++;
                if (verdict == MODEL_DRAWN || verdict == MODEL_DISSOLVING) result.kept++;
            }
            x += step * RANGE(&rng, 0.7f, 1.3f);
        }
    }
    return result;
}

/* ---- trees (crossed cards) ---- */

/* a draw's texel map (its tile 0's shifts and origin) */
static TexelMap draw_texel_map(const HleDraw *d)
{
    const HleTile *tile = d->ntiles > 0 ? &d->tiles[0] : NULL;
    TexelMap tm;
    tm.shift[0] = tile ? (tile->shifts == 0 ? 1 : tile->shifts <= 10 ? 1.0f / (float)(1 << tile->shifts) : (float)(1 << (16 - tile->shifts))) : 1;
    tm.shift[1] = tile ? (tile->shiftt == 0 ? 1 : tile->shiftt <= 10 ? 1.0f / (float)(1 << tile->shiftt) : (float)(1 << (16 - tile->shiftt))) : 1;
    tm.origin[0] = tile ? (float)tile->uls / 4 : 0;
    tm.origin[1] = tile ? (float)tile->ult / 4 : 0;
    return tm;
}

/* a card: its triangle's texel -> world map, its trunk at the ground (world and model key), its colours at the bottom and top, its
 * corners' colours (bottom left, bottom right, top left, top right; known[k] 0: no triangle reached corner k) */
typedef struct { V3 base, ts, tt; int32_t model[3]; float bottom[4], top[4]; float corners[4][4]; int known[4]; } Card;

static int card_before(const Card *a, const Card *b)
{
    if (a->model[0] != b->model[0]) return a->model[0] < b->model[0];
    if (a->model[1] != b->model[1]) return a->model[1] < b->model[1];
    return a->model[2] < b->model[2];
}

/* the corner of the card a vertex is at, by its texel: bottom left, bottom right, top left, top right */
static int corner_index(const TexelMap *tm, const ForestVertex *v, float texW, float texH)
{
    V2 t = texel_of(tm, v->st);
    return (t.x < texW / 2 ? 0 : 1) + (t.y < texH / 2 ? 0 : 2);
}

/* a card's corner colours as RGBA8 (r in the low byte); a corner no triangle reached: the mean of the others */
static void pack_corners(const Card *c, uint32_t out[4])
{
    float mean[4] = { 0, 0, 0, 0 };
    int n = 0;
    for (int k = 0; k < 4; k++) if (c->known[k]) { for (int i = 0; i < 4; i++) mean[i] += c->corners[k][i]; n++; }
    if (n == 0) memcpy(mean, c->bottom, sizeof mean);
    else for (int i = 0; i < 4; i++) mean[i] /= (float)n;
    for (int k = 0; k < 4; k++) {
        const float *v = c->known[k] ? c->corners[k] : mean;
        uint32_t packed = 0;
        for (int i = 0; i < 4; i++) packed |= (uint32_t)roundf(minf(255, maxf(0, v[i] * 255))) << (8 * i);
        out[k] = packed;
    }
}

/* A draw's trees: its cards (a card's two triangles give the same texel -> world map) grouped by trunk; the canonical card (smallest
 * model position) places each tree. */
static void plant_trees(DrawTrees *t, const ForestVertex *tris, int ntris, const TexelMap *tm, int species, const float inverse[16],
                        int64_t entry, uint64_t textureKey, float texW, float texH, const HleTreeModelMap *modelIds, const HleTreePalette *palette)
{
    HleForest *F = t->F;
    const HleForestSpecies *sp = &F->species[species];
    const HleTreeSilhouette *sil = &sp->silhouette;
    Card *cards = malloc(sizeof *cards * (size_t)(ntris > 0 ? ntris : 1));
    unsigned char *used = calloc((size_t)(ntris > 0 ? ntris : 1), 1);
    int *group = malloc(sizeof(int) * (size_t)(ntris > 0 ? ntris : 1));
    if (!cards || !used || !group) { free(cards); free(used); free(group); t->failed = 1; return; }
    int ncards = 0;
    /* each triangle's texel -> world map (a card's two triangles give the same one), the card's trunk at the ground */
    for (int i = 0; i < ntris; i++) {
        const ForestVertex *tri = &tris[i * 3];
        V2 ta = texel_of(tm, tri[0].st), tb = texel_of(tm, tri[1].st), tc = texel_of(tm, tri[2].st);
        V2 e1 = v2(tb.x - ta.x, tb.y - ta.y), e2 = v2(tc.x - ta.x, tc.y - ta.y);
        float det = e1.x * e2.y - e1.y * e2.x;
        if (!(fabsf(det) > 1e-3f)) continue;
        V3 w1 = sub3(tri[1].world, tri[0].world), w2 = sub3(tri[2].world, tri[0].world);
        V3 ts = div3(sub3(mul3(w1, e2.y), mul3(w2, e1.y)), det), tt = div3(sub3(mul3(w2, e1.x), mul3(w1, e2.x)), det);
        V3 o = sub3(sub3(tri[0].world, mul3(ts, ta.x)), mul3(tt, ta.y));
        V3 g1 = sub3(tri[1].gameWorld, tri[0].gameWorld), g2 = sub3(tri[2].gameWorld, tri[0].gameWorld);
        V3 gts = div3(sub3(mul3(g1, e2.y), mul3(g2, e1.y)), det), gtt = div3(sub3(mul3(g2, e1.x), mul3(g1, e2.x)), det);
        V3 go = sub3(sub3(tri[0].gameWorld, mul3(gts, ta.x)), mul3(gtt, ta.y));
        if (!(length3(tt) > 1e-3f) || !(length3(ts) > 1e-3f)) continue;
        V3 base = add3(o, mul3(ts, sil->trunkS));
        int same = -1;
        for (int k = 0; k < ncards && same < 0; k++) if (distance3(cards[k].base, base) < 1) same = k;
        if (same >= 0) {   /* the card's other triangle: its corners' colours */
            for (int v = 0; v < 3; v++) {
                int ci = corner_index(tm, &tri[v], texW, texH);
                memcpy(cards[same].corners[ci], tri[v].rgba, sizeof tri[v].rgba);
                cards[same].known[ci] = 1;
            }
            continue;
        }
        ForestVertex sorted[3] = { tri[0], tri[1], tri[2] };
        sort_by_texel(sorted, 3, tm, 1);
        Card *c = &cards[ncards++];
        memset(c, 0, sizeof *c);
        c->base = base; c->ts = ts; c->tt = tt;
        model_key(add3(go, mul3(gts, sil->trunkS)), inverse, c->model);
        memcpy(c->bottom, sorted[0].rgba, sizeof c->bottom);
        memcpy(c->top, sorted[2].rgba, sizeof c->top);
        for (int v = 0; v < 3; v++) {
            int ci = corner_index(tm, &tri[v], texW, texH);
            memcpy(c->corners[ci], tri[v].rgba, sizeof tri[v].rgba);
            c->known[ci] = 1;
        }
    }
    /* trees: cards whose trunks meet; the canonical card (smallest model position) places it */
    for (int k = 0; k < ncards; k++) {
        if (used[k]) continue;
        float halfWidth = length3(cards[k].ts) * texW / 2;
        int ng = 0;
        group[ng++] = k;
        used[k] = 1;
        for (int m = 0; m < ncards; m++) {
            if (used[m]) continue;
            V3 dd = sub3(cards[m].base, cards[k].base);
            if (length2(dd.x, dd.z) < halfWidth * 0.3f) { group[ng++] = m; used[m] = 1; }
        }
        Card canonical = cards[group[0]];
        for (int g = 1; g < ng; g++) if (card_before(&cards[group[g]], &canonical)) canonical = cards[group[g]];
        /* a pine's trunk: where the cards' trunks are, on average (the game's cards cross a little off the trunk); a leafy tree's
         * cards each stand where the game's do */
        if (sp->shape == HLE_TREE_PINE) {
            V3 sum = v3(0, 0, 0);
            for (int g = 0; g < ng; g++) sum = add3(sum, cards[group[g]].base);
            canonical.base = div3(sum, (float)ng);
        }
        const Card *c = &canonical;
        int64_t values[5] = { entry, c->model[0], c->model[1], c->model[2], (int64_t)textureKey };
        uint64_t seed = hle_forest_hash(values, 5);
        HleForestRandom rng = random_from(seed);
        /* the tree's axes are the canonical card's: x along its s, z along its normal */
        float hs = sp->shape == HLE_TREE_PINE ? RANGE(&rng, 0.97f, 1.03f) : 1;   /* a leafy tree is its cards: their size exactly */
        V3 across = v3(c->ts.x, 0, c->ts.z);
        /* a leafy tree's second game card: its s direction's angle from the canonical card's (a lone card: square) */
        float secondAngle = FOREST_PI / 2;
        V3 nx = normalize3(across), nz = v3(-nx.z, 0, nx.x);
        float best = 0;
        const Card *second = c;
        for (int g = 0; g < ng; g++) {
            V3 ts = cards[group[g]].ts;
            float a = atan2f(dot3(ts, nz), dot3(ts, nx));
            if (fabsf(sinf(a)) > best + 1e-3f) { best = fabsf(sinf(a)); secondAngle = a; second = &cards[group[g]]; }
        }
        if (F->library && modelIds && modelIds->n > 0 && palette) {
            /* a model tree at the cards' trunk: the art's canopy height, its canopy width, a seeded model and turn */
            V3 foot = v3(0, 0, 0);
            for (int g = 0; g < ng; g++) foot = add3(foot, cards[group[g]].base);
            foot = div3(foot, (float)ng);
            int pick = modelIds->models[(int)(hle_forest_random_next(&rng) % (uint64_t)modelIds->n)];
            int forced = forced_model(F->library);
            if (forced != -2) pick = forced;
            const HleTreeModel *m = hle_tree_model(F->library, pick);
            if (m) {
                float height = length3(c->tt) * sil->canopyTop * RANGE(&rng, 0.94f, 1.06f);
                float gameWidth = 2 * silhouette_max_radius(sil) * length3(c->ts);
                /* a leafy tree of crossed cards at its art's full width (a broad card can be twice its model's own width); a lone
                 * card (the game shows it flat, often edge-on beside the view) no wider than a pine, or its round crown reaches far
                 * into a view the card never entered */
                float widest = sp->shape == HLE_TREE_PINE || ng == 1 ? 1.35f : 2.3f;
                float width = minf(widest, maxf(0.75f, gameWidth / maxf(1e-3f, 2 * m->crownRadius * height)));
                /* upright in the world (the game's trees are; a card's t can lean with its texel map) */
                V3 up = fabsf(c->tt.y) > 0.5f * length3(c->tt) ? v3(0, c->tt.y < 0 ? -1.0f : 1.0f, 0) : c->tt;
                float angle = RANGE(&rng, 0, 2 * FOREST_PI);
                float seedUnit = UNIT(&rng);
                HleTreeModelInstance mi;
                model_instance(&mi, m, foot, up, height, width, angle, seedUnit, palette, c->bottom, c->top);
                int verdict = add_model(t, pick, m, &mi, height, 0, 0);
                if (debug_models()) {   /* RUSH_TREE_DEBUG=1: each mapped game tree's model, size and screen place (stderr) */
                    float footClip[4];
                    m4_point(t->M, foot, footClip);
                    fprintf(stderr, "[trees] %s key %016llX cards %d height %.0f width %.2f foot %.2f,%.2f\n", m->id, (unsigned long long)textureKey, ng,
                            height, width, footClip[0] / footClip[3], footClip[1] / footClip[3]);
                }
                /* a model the camera passes through (dissolving, or gone) leaves the game's own cards: the view never loses the tree
                 * the game shows */
                if (verdict == MODEL_DRAWN || verdict == MODEL_OFF_SCREEN) continue;
            }
        }
        HleTreeInstance inst;
        memset(&inst, 0, sizeof inst);
        inst.base[0] = c->base.x; inst.base[1] = c->base.y; inst.base[2] = c->base.z; inst.base[3] = UNIT(&rng);
        inst.axisX[0] = across.x; inst.axisX[1] = across.y; inst.axisX[2] = across.z;
        inst.axisY[0] = c->tt.x * hs; inst.axisY[1] = c->tt.y * hs; inst.axisY[2] = c->tt.z * hs;
        /* pines: the art projected along the view (axisY.w 1); leafy trees: the game's cards and more of them */
        inst.axisY[3] = sp->shape == HLE_TREE_PINE ? 1 : 0;
        inst.axisZ[0] = -across.z; inst.axisZ[2] = across.x;
        /* the second card's trunk point in the tree's texel units (the axes are orthogonal, |x| = |z|) */
        V3 toSecond = sub3(second->base, c->base), axisZ = v3(inst.axisZ[0], inst.axisZ[1], inst.axisZ[2]);
        float unit = dot3(across, across);
        inst.secondCard[0] = dot3(toSecond, across) / unit; inst.secondCard[1] = dot3(toSecond, axisZ) / unit;
        inst.secondCard[2] = secondAngle;
        memcpy(inst.colourBottom, c->bottom, sizeof inst.colourBottom);
        memcpy(inst.colourTop, c->top, sizeof inst.colourTop);
        pack_corners(c, inst.cornersA);
        pack_corners(second, inst.cornersB);
        memcpy(inst.canopy, sp->meshes.canopy, sizeof inst.canopy);
        add_tree(t, species, seed >> 8, &inst, length3(c->tt) * sil->canopyTop);
    }
    free(cards); free(used); free(group);
}

static int entry_before(const TreeEntry *a, const TreeEntry *b)
{
    return a->variant != b->variant ? a->variant < b->variant : a->level < b->level;
}

/* stable merge sort of a draw's trees by (variant, level) */
static void sort_entries(TreeEntry *v, TreeEntry *tmp, int n)
{
    if (n < 2) return;
    int h = n / 2;
    sort_entries(v, tmp, h);
    sort_entries(v + h, tmp, n - h);
    int i = 0, j = h, k = 0;
    while (i < h && j < n) tmp[k++] = entry_before(&v[j], &v[i]) ? v[j++] : v[i++];
    while (i < h) tmp[k++] = v[i++];
    while (j < n) tmp[k++] = v[j++];
    memcpy(v, tmp, sizeof *v * (size_t)n);
}


/* a call's own world -> clip map (fit_clip from its vertices), fitted once per prepare: ownFitted[call] 0 not yet, 1 fits, -1 not */
static int own_fit(const HleFrame *f, int call, const uint8_t *vertices, signed char *ownFitted, float (*ownClips)[16])
{
    if (ownFitted[call] == 0) ownFitted[call] = fit_clip(f, call, vertices, vertices, ownClips[call]) ? 1 : -1;
    return ownFitted[call] == 1;
}

static int model_before(const HleTreeModelLibrary *lib, const ModelEntry *a, const ModelEntry *b)
{
    int c = strcmp(lib->models[a->model].id, lib->models[b->model].id);
    if (c != 0) return c < 0;
    return a->level != b->level ? a->level < b->level : a->casts > b->casts;
}
/* stable merge sort of a draw's model trees by (model id, level, the shadow casters first: the shadow pass draws those only) */
static void sort_models(const HleTreeModelLibrary *lib, ModelEntry *v, ModelEntry *tmp, int n)
{
    if (n < 2) return;
    int h = n / 2;
    sort_models(lib, v, tmp, h);
    sort_models(lib, v + h, tmp, n - h);
    int i = 0, j = h, k = 0;
    while (i < h && j < n) tmp[k++] = model_before(lib, &v[j], &v[i]) ? v[j++] : v[i++];
    while (i < h) tmp[k++] = v[i++];
    while (j < n) tmp[k++] = v[j++];
    memcpy(v, tmp, sizeof *v * (size_t)n);
}

int hle_forest_prepare(HleForest *F, HleTexCache *textures, const HleFrame *f, const uint8_t *vertices, const uint8_t *previous, const unsigned char *filter,
                       int filterKeep, const HleWidePlacement *placements, float squeeze)
{
    if (F->failed || !vertices) return 0;
    /* the candidates: the tree and wall draws the pass draws */
    uint64_t key = 0;
    int ncandidates = 0;
    for (int i = 0; i < f->ndraws; i++) {
        const HleDraw *d = &f->draws[i];
        if (d->call < 0 || d->call >= f->ncalls) continue;
        if (filter && (filter[i] != 0) != (filterKeep != 0)) continue;
        if (hle_forest_kind(f, d, NULL) != HLE_FOREST_NONE && d->first + d->n <= (uint32_t)f->nverts) ncandidates++;
    }
    if (ncandidates == 0) return 0;
    /* the same frame and vertices as the last pass: the same instances */
    key = (uint64_t)ncandidates * 31 + (uint64_t)(previous ? (size_t)f->nverts * HLE_VERTEX_STRIDE : 0);
    for (int i = 0; i < f->ndraws; i++) {
        const HleDraw *d = &f->draws[i];
        if (d->call < 0 || d->call >= f->ncalls) continue;
        if (filter && (filter[i] != 0) != (filterKeep != 0)) continue;
        if (hle_forest_kind(f, d, NULL) == HLE_FOREST_NONE || d->first + d->n > (uint32_t)f->nverts) continue;
        int step = d->n / 4 > 1 ? (int)(d->n / 4) : 1;
        for (int v = (int)d->first; v < (int)(d->first + d->n); v += step) {
            uint32_t w0, w6;
            memcpy(&w0, vertices + (size_t)v * HLE_VERTEX_STRIDE, 4);
            memcpy(&w6, vertices + (size_t)v * HLE_VERTEX_STRIDE + 24, 4);
            key = (key ^ (uint64_t)(w0 ^ (w6 << 1))) * 0x100000001B3ull;
        }
    }
    if (F->cacheValid && F->cacheSerial == f->serial && F->cacheKey == key) return F->nplans > 0;
    F->cacheValid = 0;
    if (!grow_array((void **)&F->planOf, &F->capPlanOf, f->ndraws, sizeof(int))) return 0;
    memset(F->planOf, 0, sizeof(int) * (size_t)f->ndraws);
    F->nplans = 0; F->nbatches = 0; F->ninstances = 0; F->nlayerBytes = 0; F->nmodelInstances = 0; F->nmodelBatches = 0;
    if (!F->libraryTried) {   /* the model trees: the pack's models/trees/ when it has trees.json, else the resources folder's */
        F->libraryTried = 1;
        const char *off = getenv("RUSH_TREE_MODELS");
        const char *roots[2] = { F->pack, F->resources };
        for (int k = 0; k < 2 && !F->library && !(off && strcmp(off, "0") == 0); k++) {
            if (!roots[k] || !*roots[k]) continue;
            char folder[1200];
            snprintf(folder, sizeof folder, "%s/models/trees", roots[k]);
            F->library = hle_tree_models_open(folder, 1);
            if (F->library) fprintf(stderr, "[trees] model trees: %s (%d models)\n", folder, F->library->nmodels);
        }
    }
    float sunLength = sqrtf(F->sunDirection[0] * F->sunDirection[0] + F->sunDirection[1] * F->sunDirection[1] + F->sunDirection[2] * F->sunDirection[2]);
    V3 sun = sunLength > 0 ? v3(F->sunDirection[0] / sunLength, F->sunDirection[1] / sunLength, F->sunDirection[2] / sunLength) : v3(0, 1, 0);
    float brightest = maxf(F->sunColor[0], maxf(F->sunColor[1], F->sunColor[2]));
    if (brightest <= 0) brightest = 1;
    /* the clip maps per call: 0 not fitted yet, 1 fitted, -1 does not fit */
    signed char *fitted = calloc((size_t)(f->ncalls > 0 ? f->ncalls : 1), 1);
    float (*clips)[2][16] = malloc(sizeof *clips * (size_t)(f->ncalls > 0 ? f->ncalls : 1));
    signed char *ownFitted = calloc((size_t)(f->ncalls > 0 ? f->ncalls : 1), 1);   /* calls' own fits (the fallback's search) */
    float (*ownClips)[16] = malloc(sizeof *ownClips * (size_t)(f->ncalls > 0 ? f->ncalls : 1));
    unsigned char *hasPrevious = calloc((size_t)(f->ncalls > 0 ? f->ncalls : 1), 1);
    ForestVertex *tris = NULL;
    int captris = 0;
    WallQuad *quads = NULL;
    DrawTrees trees;
    memset(&trees, 0, sizeof trees);
    trees.F = F;
    TreeEntry *scratch = NULL;
    ModelEntry *modelScratch = NULL;
    int capscratch = 0, capmodelScratch = 0, ok = fitted && clips && hasPrevious && ownFitted && ownClips;
    /* model trees: every wall draw's quads first (a wall's trees stand on its columns, bands of t stacked into one, and an end
     * joined to a column of another draw is no open end) */
    WallQuad *allQuads = NULL, *columns = NULL;
    int nallQuads = 0, ncolumns = 0, capallQuads = 0;
    int *quadFirst = NULL, *quadCount = NULL, nwallDraws = 0;
    uint64_t *drawnKeys = NULL;   /* the wall columns drawn this frame (cache keys) */
    int ndrawnKeys = 0;
    HleWallTreeColumn *orphans = NULL;  /* the cached wall columns whose strip is not drawn: with each view's first plan (trees copied) */
    int norphans = 0, caporphans = 0;
    unsigned orphanViews = 0;           /* the views whose first planned draw has offered the kept trees */
    if (F->library && ok) {
        quadFirst = calloc((size_t)f->ndraws, sizeof(int));
        quadCount = calloc((size_t)f->ndraws, sizeof(int));
        ok = quadFirst && quadCount;
        for (int i = 0; ok && i < f->ndraws; i++) {
            const HleDraw *d = &f->draws[i];
            if (d->call < 0 || d->call >= f->ncalls) continue;
            if (filter && (filter[i] != 0) != (filterKeep != 0)) continue;
            if (hle_forest_kind(f, d, NULL) != HLE_FOREST_WALL || d->first + d->n > (uint32_t)f->nverts) continue;
            int ntris = 0;
            for (uint32_t v = d->first; v + 2 < d->first + d->n; v += 3) ntris++;
            if (!grow_array((void **)&tris, &captris, ntris * 3 > 0 ? ntris * 3 : 1, sizeof *tris) ||
                !grow_array((void **)&allQuads, &capallQuads, nallQuads + (ntris > 0 ? ntris : 1), sizeof *allQuads)) { ok = 0; break; }
            for (int k = 0; k < ntris * 3; k++) tris[k] = read_vertex(vertices, f->verts, (int)d->first + k);
            TexelMap tm = draw_texel_map(d);
            nwallDraws++;
            quadFirst[i] = nallQuads;
            quadCount[i] = wall_quads(tris, ntris, &tm, allQuads + nallQuads);
            nallQuads += quadCount[i];
        }
        columns = malloc(sizeof *columns * (size_t)(nallQuads > 0 ? nallQuads : 1));
        if (ok && columns) ncolumns = wall_columns(allQuads, nallQuads, columns); else ok = 0;
        /* the columns drawn this frame (their cache keys) and the cached ones that are not: those are drawn with the first forest
         * draw's plan, unless a column of this frame stands where they do */
        drawnKeys = malloc(sizeof *drawnKeys * (size_t)(ncolumns > 0 ? ncolumns : 1));
        ok = ok && drawnKeys;
        for (int i = 0; ok && i < f->ndraws; i++) {
            if (quadCount[i] == 0) continue;
            const HleDraw *d = &f->draws[i];
            float inverse[16];
            if (!m4_invert(f->calls[d->call].mv, inverse)) memset(inverse, 0, sizeof inverse);
            int oi = f->calls[d->call].objectIndex;
            int64_t entry = oi >= 0 && oi < f->nobjs ? (int64_t)f->objects[oi].entry : 0;
            for (int k = 0; k < ncolumns; k++)
                if (column_of(&columns[k], allQuads + quadFirst[i], quadCount[i])) {
                    uint64_t ck = wall_column_key(&columns[k], f->tex[d->tex[0]].key, inverse, entry);
                    if (!has_key(drawnKeys, ndrawnKeys, ck) && ndrawnKeys < ncolumns) drawnKeys[ndrawnKeys++] = ck;
                }
        }
        int kept = 0;   /* eviction: away for more than the life, and not drawn */
        for (int k = 0; ok && k < F->nwallTreeColumns; k++) {
            HleWallTreeColumn *c = &F->wallTreeColumns[k];
            if (F->frameNumber - c->inView <= HLE_WALL_TREE_LIFE || has_key(drawnKeys, ndrawnKeys, c->key)) F->wallTreeColumns[kept++] = *c;
            else free(c->trees);
        }
        if (ok) F->nwallTreeColumns = kept;
        /* (a pass that draws only some of the frame's draws and none of its walls, e.g. the reflections', takes none) */
        if (ok && !(filter && nwallDraws == 0)) {
            HleWallTreeColumn **list = malloc(sizeof *list * (size_t)(F->nwallTreeColumns > 0 ? F->nwallTreeColumns : 1));
            int n = 0;
            ok = list != NULL;
            for (int k = 0; ok && k < F->nwallTreeColumns; k++) {
                HleWallTreeColumn *c = &F->wallTreeColumns[k];
                if (!has_key(drawnKeys, ndrawnKeys, c->key)) list[n++] = c;
            }
            if (ok) qsort(list, (size_t)n, sizeof *list, compare_column_key);
            int ntrees = 0;
            for (int k = 0; ok && k < n; k++) {   /* copied: this frame's walls may move the cache */
                if (!grow_array((void **)&orphans, &caporphans, norphans + 1, sizeof *orphans)) { ok = 0; break; }
                HleWallTreeColumn *o = &orphans[norphans];
                *o = *list[k];
                o->trees = malloc(sizeof *o->trees * (size_t)(o->n > 0 ? o->n : 1));
                if (!o->trees) { ok = 0; break; }
                memcpy(o->trees, list[k]->trees, sizeof *o->trees * (size_t)o->n);
                o->cap = o->n;
                norphans++; ntrees += o->n;
            }
            if (debug_models())
                fprintf(stderr, "[trees] cache frame %d columns %d drawn %d cached %d orphans %d (%d trees)\n", F->frameNumber, ncolumns, ndrawnKeys,
                        F->nwallTreeColumns, n, ntrees);
            free(list);
        }
    }
    /* each call's view: the frame's viewports in the order its calls first set them (render_view draws the views in order) */
    int *callViews = malloc(sizeof(int) * (size_t)(f->ncalls > 0 ? f->ncalls : 1));
    int16_t viewports[4][4];
    int nviewports = 0;
    ok = ok && callViews;
    for (int c = 0; ok && c < f->ncalls; c++) {
        int k = 0;
        while (k < nviewports && memcmp(viewports[k], f->calls[c].vpTrans, sizeof viewports[k]) != 0) k++;
        if (k == nviewports && nviewports < 4) memcpy(viewports[nviewports++], f->calls[c].vpTrans, sizeof viewports[0]);
        callViews[c] = k;
    }
    for (int i = 0; ok && i < f->ndraws; i++) {
        const HleDraw *d = &f->draws[i];
        if (d->call < 0 || d->call >= f->ncalls) continue;
        if (filter && (filter[i] != 0) != (filterKeep != 0)) continue;
        int shape = 0, kind = hle_forest_kind(f, d, &shape);
        if (kind == HLE_FOREST_NONE || d->first + d->n > (uint32_t)f->nverts) continue;
        if (fitted[d->call] == 0) {
            if (own_fit(f, d->call, vertices, ownFitted, ownClips)) {
                memcpy(clips[d->call][0], ownClips[d->call], sizeof clips[d->call][0]);
                fitted[d->call] = 1;
                if (previous) hasPrevious[d->call] = (unsigned char)fit_clip(f, d->call, vertices, previous, clips[d->call][1]);
            } else {
                /* too few vertices, or one plane (a lone wall quad or card): its world -> clip map is not determined by its own
                 * vertices. World positions share one camera per view, so a nearby call's map that gives this call's vertices exactly
                 * is its map. */
                fitted[d->call] = -1;
                for (int k = 1; k < (f->ncalls > 2 ? f->ncalls : 2) && fitted[d->call] < 0; k++)
                    for (int side = 0; side < 2 && fitted[d->call] < 0; side++) {
                        int other = side == 0 ? d->call - k : d->call + k;
                        if (other < 0 || other >= f->ncalls) continue;
                        if (!own_fit(f, other, vertices, ownFitted, ownClips) || !clip_fits(f, d->call, ownClips[other], vertices, vertices)) continue;
                        memcpy(clips[d->call][0], ownClips[other], sizeof clips[d->call][0]);
                        fitted[d->call] = 1;
                        if (previous)
                            hasPrevious[d->call] = (unsigned char)(fit_clip(f, other, vertices, previous, clips[d->call][1]) &&
                                                                   clip_fits(f, d->call, clips[d->call][1], vertices, previous));
                    }
            }
        }
        if (fitted[d->call] != 1) continue;
        const float *M = clips[d->call][0];
        float eye[3], prevEye[3];
        if (!camera_eye(M, eye)) continue;
        TexelMap tm = draw_texel_map(d);
        HleForestU u;
        memset(&u, 0, sizeof u);
        memcpy(u.clip, M, sizeof u.clip);
        if (hasPrevious[d->call]) { memcpy(u.prevClip, clips[d->call][1], sizeof u.prevClip); u.xform[2] = 1; }
        else memcpy(u.prevClip, M, sizeof u.prevClip);
        if (!(hasPrevious[d->call] && camera_eye(clips[d->call][1], prevEye))) memcpy(prevEye, eye, sizeof eye);
        u.prevEye[0] = prevEye[0]; u.prevEye[1] = prevEye[1]; u.prevEye[2] = prevEye[2];
        const HleWidePlacement *wp = placements ? &placements[i] : NULL;
        u.xform[0] = wp && wp->hasScale ? wp->scale : squeeze;
        u.xform[1] = wp ? wp->offset : 0;
        u.xform[3] = (float)(F->frameNumber % 1024);
        u.sun[0] = sun.x; u.sun[1] = sun.y; u.sun[2] = sun.z; u.sun[3] = 0.75f;
        for (int k = 0; k < 3; k++) { float tint = F->sunColor[k] / brightest; u.sunTint[k] = 1 + (tint - 1) * 0.6f; }
        u.sunTint[3] = 0.45f;
        u.sky[0] = 1.22f; u.sky[1] = 1.22f; u.sky[2] = 1.24f; u.sky[3] = 0.3f;
        u.ground[0] = 1.0f; u.ground[1] = 0.98f; u.ground[2] = 0.94f; u.ground[3] = 0.4f;
        u.tile0[0] = tm.shift[0]; u.tile0[1] = tm.shift[1]; u.tile0[2] = tm.origin[0]; u.tile0[3] = tm.origin[1];
        u.eye[0] = eye[0]; u.eye[1] = eye[1]; u.eye[2] = eye[2];
        int ntris = 0;
        for (uint32_t v = d->first; v + 2 < d->first + d->n; v += 3) ntris++;
        if (!grow_array((void **)&tris, &captris, ntris * 3 > 0 ? ntris * 3 : 1, sizeof *tris)) { ok = 0; break; }
        for (int k = 0; k < ntris * 3; k++) tris[k] = read_vertex(vertices, f->verts, (int)d->first + k);
        float inverse[16];
        if (!m4_invert(f->calls[d->call].mv, inverse)) memset(inverse, 0, sizeof inverse);
        int oi = f->calls[d->call].objectIndex;
        int64_t entry = oi >= 0 && oi < f->nobjs ? (int64_t)f->objects[oi].entry : 0;
        int ti = d->tex[0];
        trees.M = M;
        trees.n = 0;
        trees.nmodels = 0;
        trees.eye = v3(eye[0], eye[1], eye[2]);
        trees.sun = sun;
        HleFrameSpace here;
        int known = hle_frame_space(f, f->nviewEyes == 1 ? 0 : callViews[d->call], F->nshownEyes ? (const float (*)[3])F->shownEyes : NULL, F->nshownEyes, &here);
        trees.paths.paths = &F->paths;
        trees.paths.space = known ? &here : NULL;
        const HleTreeModelMap *modelIds = F->library ? hle_tree_models_map(F->library, kind == HLE_FOREST_WALL ? HLE_TREE_MAP_WALLS : HLE_TREE_MAP_TREES, f->tex[ti].key) : NULL;
        if (modelIds && modelIds->n == 0) modelIds = NULL;
        int understory = 0;
        int wall = kind == HLE_FOREST_WALL;
        size_t layerStart = F->nlayerBytes;
        if (!wall) {
            int sp = tree_species(F, textures, f, ti, shape);
            if (sp < 0) continue;
            const HleTreePalette *pal = modelIds ? texture_palette(F, textures, f, ti, -1) : NULL;
            plant_trees(&trees, tris, ntris, &tm, sp, inverse, entry, f->tex[ti].key, (float)f->tex[ti].w, (float)f->tex[ti].h, modelIds, pal);
        } else if (modelIds && !backdrop_wall(&trees.paths, allQuads + quadFirst[i], quadCount[i]) && texture_palette(F, textures, f, ti, wall_band(F, f, ti))) {
            /* the wall's model trees on its columns; its strip drawn as the understory at their feet: its dense body kept to the trunks
             * under the front row's crowns (a third of its canopy band), darker toward its ragged top */
            float band = wall_band(F, f, ti);
            const HleTreePalette *pal = texture_palette(F, textures, f, ti, band);
            const HleTreeModelMap *farIds = hle_tree_models_map(F->library, HLE_TREE_MAP_WALLS_FAR, f->tex[ti].key);
            int ntops = 0;
            const float *tops = wall_tops(F, f, ti, &ntops);
            int nwhole = 0;   /* the columns that keep the game's whole strip: collected at the front of `quads` */
            free(quads);
            quads = malloc(sizeof *quads * (size_t)(ncolumns > 0 ? ncolumns : 1));
            if (!quads) { ok = 0; break; }
            for (int k = 0; k < ncolumns && ok; k++)
                if (column_of(&columns[k], allQuads + quadFirst[i], quadCount[i])) {
                    HleWallTreeColumn column;
                    memset(&column, 0, sizeof column);
                    trees.collect = &column;
                    WallTreesResult planted = wall_trees(&trees, &columns[k], columns, ncolumns, modelIds, farIds, F->library, pal, inverse, entry,
                                                         trees.eye, tops, ntops, &tm);
                    trees.collect = NULL;
                    /* a column that lost most of its trees (to the road, in front of another strip, out of the view), got none, or is a
                     * piece of strip on its own (its rows taper away to a few trees) keeps the game's whole strip: never a bare
                     * understory where the game shows a forest */
                    if (planted.kept == 0 || planted.offered - planted.kept + planted.turnedAway > planted.kept || planted.isolated)
                        quads[nwhole++] = columns[k];
                    column.key = wall_column_key(&columns[k], f->tex[ti].key, inverse, entry);
                    column.inView = F->frameNumber;
                    column.a[0] = columns[k].bottom[0].world.x; column.a[1] = columns[k].bottom[0].world.z;
                    column.b[0] = columns[k].bottom[1].world.x; column.b[1] = columns[k].bottom[1].world.z;
                    column.space = here;
                    if (!known) { free(column.trees); continue; }   /* (kept only where the frame's place in the world is known) */
                    HleWallTreeColumn *slot = cached_column(F, column.key);
                    if (slot) free(slot->trees);
                    else if (grow_array((void **)&F->wallTreeColumns, &F->capwallTreeColumns, F->nwallTreeColumns + 1, sizeof *F->wallTreeColumns))
                        slot = &F->wallTreeColumns[F->nwallTreeColumns++];
                    if (slot) *slot = column; else { free(column.trees); ok = 0; }
                }
            u.strip[0] = band * 0.32f; u.strip[1] = band * 0.08f; u.strip[2] = 0.45f; u.strip[3] = 0;
            understory = 1;
            if (ok && nwhole > 0) ok = strip_triangles(F, d, quads, nwhole, vertices, previous);
            if (!ok) break;
        } else {   /* the strip as the game draws it, and its layers behind it */
            free(quads);
            quads = malloc(sizeof *quads * (size_t)(ntris > 0 ? ntris : 1));
            if (!quads) { ok = 0; break; }
            int nq = wall_quads(tris, ntris, &tm, quads);
            const float *P = hasPrevious[d->call] ? clips[d->call][1] : M;
            float band = wall_band(F, f, ti);
            for (int k = 0; k < nq && ok; k++)
                ok = wall_layers(F, &quads[k], quads, nq, M, P, &tm, (float)f->tex[ti].w, band, inverse, entry, f->tex[ti].key, eye, sun);
            if (!ok) break;
        }
        /* the cached wall trees whose strip is not drawn this frame: with the plan of each view's first planned draw, every tree tested
         * against that view as any model tree is (moved by how far the eye has gone since they were planted: the frame's positions are the
         * eye's), unless a column of this frame stands where they do; a column with a tree in a view stays kept */
        int view = f->nviewEyes == 1 ? 0 : callViews[d->call];
        if (known && norphans > 0 && !(orphanViews & (1u << view))) {
            orphanViews |= 1u << view;
            for (int k = 0; k < norphans; k++) {
                const HleWallTreeColumn *c = &orphans[k];
                if (column_covered(c, &here, columns, ncolumns)) continue;
                int shown = 0;
                for (int j = 0; j < c->n; j++) {
                    const HleWallTree *w = &c->trees[j];
                    const HleTreeModel *m = hle_tree_model(F->library, w->model);
                    if (!m) continue;
                    HleTreeModelInstance moved = w->instance;
                    float g[3];
                    hle_frame_space_game(&c->space, moved.base, g);
                    hle_frame_space_frame(&here, g, moved.base);
                    int verdict = add_model(&trees, w->model, m, &moved, w->height, w->finest, 1);
                    if (verdict == MODEL_DRAWN || verdict == MODEL_DISSOLVING) shown = 1;
                }
                HleWallTreeColumn *slot = shown ? cached_column(F, c->key) : NULL;
                if (slot) slot->inView = F->frameNumber;
            }
        }
        if (trees.failed) { ok = 0; break; }
        /* batches: by variant and level */
        if (!grow_array((void **)&scratch, &capscratch, trees.n > 0 ? trees.n : 1, sizeof *scratch)) { ok = 0; break; }
        sort_entries(trees.list, scratch, trees.n);
        if (!grow_array((void **)&F->plans, &F->capplans, F->nplans + 1, sizeof *F->plans) ||
            !grow_array((void **)&F->instances, &F->capinstances, F->ninstances + trees.n, sizeof *F->instances) ||
            !grow_array((void **)&F->batches, &F->capbatches, F->nbatches + trees.n, sizeof *F->batches)) { ok = 0; break; }
        HleForestPlan *plan = &F->plans[F->nplans];
        plan->u = u;
        plan->wall = wall;
        plan->layerFirst = (int)(layerStart / HLE_VERTEX_STRIDE);
        plan->layerCount = (int)((F->nlayerBytes - layerStart) / HLE_VERTEX_STRIDE);
        plan->firstBatch = F->nbatches;
        plan->nbatches = 0;
        plan->instances = trees.n + trees.nmodels;
        plan->understory = understory;
        plan->first = d->first; plan->n = d->n;
        /* model batches: by model and level */
        plan->firstModelBatch = F->nmodelBatches;
        plan->nmodelBatches = 0;
        if (trees.nmodels > 0) {
            if (!grow_array((void **)&modelScratch, &capmodelScratch, trees.nmodels, sizeof *modelScratch) ||
                !grow_array((void **)&F->modelInstances, &F->capmodelInstances, F->nmodelInstances + trees.nmodels, sizeof *F->modelInstances) ||
                !grow_array((void **)&F->modelBatches, &F->capmodelBatches, F->nmodelBatches + trees.nmodels, sizeof *F->modelBatches)) { ok = 0; break; }
            sort_models(F->library, trees.models, modelScratch, trees.nmodels);
            for (int k = 0; k < trees.nmodels; k++) {
                const ModelEntry *e = &trees.models[k];
                HleTreeModelBatch *last = plan->nmodelBatches ? &F->modelBatches[F->nmodelBatches - 1] : NULL;
                if (last && last->model == e->model && last->level == e->level) last->instanceCount++;
                else {
                    HleTreeModelBatch *nb = &F->modelBatches[F->nmodelBatches++];
                    nb->model = e->model; nb->level = e->level; nb->firstInstance = F->nmodelInstances; nb->instanceCount = 1;
                    nb->shadowCount = 0;
                    plan->nmodelBatches++;
                    last = nb;
                }
                if (e->casts) last->shadowCount++;
                F->modelInstances[F->nmodelInstances++] = e->instance;
            }
        }
        for (int k = 0; k < trees.n; k++) {
            const TreeEntry *e = &trees.list[k];
            HleForestBatch *last = plan->nbatches ? &F->batches[F->nbatches - 1] : NULL;
            if (last && last->variant == e->variant && last->level == e->level && last->species == e->species) {
                last->instanceCount++;
            } else {
                HleForestBatch *nb = &F->batches[F->nbatches++];
                nb->species = e->species; nb->variant = e->variant; nb->level = e->level;
                nb->firstInstance = F->ninstances; nb->instanceCount = 1;
                plan->nbatches++;
            }
            F->instances[F->ninstances++] = e->instance;
        }
        F->planOf[i] = ++F->nplans;
    }
    free(fitted); free(clips); free(ownFitted); free(ownClips); free(hasPrevious); free(tris); free(quads); free(trees.list); free(scratch);
    if (debug_models() && F->library)
        fprintf(stderr, "[trees] frame %d candidates %d plans %d models offered %d off-screen %d at the eye %d on the road %d drawn %d\n", F->frameNumber, ncandidates,
                F->nplans, trees.offered, trees.offScreen, trees.atEye, trees.onRoad, F->nmodelInstances);
    free(trees.models); free(modelScratch); free(allQuads); free(columns); free(quadFirst); free(quadCount);
    for (int k = 0; k < norphans; k++) free(orphans[k].trees);
    free(drawnKeys); free(orphans); free(callViews);
    if (!ok) { F->nplans = 0; F->nmodelInstances = 0; F->nmodelBatches = 0; memset(F->planOf, 0, sizeof(int) * (size_t)f->ndraws); return 0; }
    F->cacheValid = 1; F->cacheSerial = f->serial; F->cacheKey = key;
    return F->nplans > 0;
}

int hle_forest_plan(const HleForest *F, int draw) { return F->planOf ? F->planOf[draw] - 1 : -1; }

/* ---- GL ---- */

#ifndef APIENTRYP
#define APIENTRYP *
#endif
typedef void (APIENTRYP ForestAttribDivisorProc)(GLuint index, GLuint divisor);
typedef void (APIENTRYP ForestDrawArraysInstancedProc)(GLenum mode, GLint first, GLsizei count, GLsizei instances);
typedef void (APIENTRYP ForestBindBufferRangeProc)(GLenum target, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size);
static ForestAttribDivisorProc forest_glVertexAttribDivisor;
static ForestDrawArraysInstancedProc forest_glDrawArraysInstanced;
static ForestBindBufferRangeProc forest_glBindBufferRange;

enum { TREE_ATTRIB_FIRST_INSTANCE = 5, TREE_INSTANCE_ATTRIBS = 10 };

/* The forest's GL objects and programs, made on first use; 0 = the forest cannot be drawn here (the game's cards are). */
int hle_forest_gl_ready(HleRenderer *r)
{
    HleForest *F = &r->forest;
    if (F->failed) return 0;
    if (F->vao) return 1;
#ifdef __EMSCRIPTEN__
    forest_glVertexAttribDivisor = glVertexAttribDivisor;   /* WebGL 2: linked */
    forest_glDrawArraysInstanced = glDrawArraysInstanced;
    forest_glBindBufferRange = glBindBufferRange;
#else
    forest_glVertexAttribDivisor = (ForestAttribDivisorProc)SDL_GL_GetProcAddress("glVertexAttribDivisor");
    forest_glDrawArraysInstanced = (ForestDrawArraysInstancedProc)SDL_GL_GetProcAddress("glDrawArraysInstanced");
    forest_glBindBufferRange = (ForestBindBufferRangeProc)SDL_GL_GetProcAddress("glBindBufferRange");
#endif
    F->treeProg = hle_shaders_tree_program(0);
    F->treeLookProg = hle_shaders_tree_program(1);
    F->shadowProg = hle_shaders_tree_shadow_program();
    if (!forest_glVertexAttribDivisor || !forest_glDrawArraysInstanced || !forest_glBindBufferRange || !F->treeProg || !F->treeLookProg || !F->shadowProg) {
        fprintf(stderr, "[hle] volumetric trees unavailable (programs or entry points missing): the game's cards are drawn\n");
        F->failed = 1;
        return 0;
    }
    F->treeLookLoc[0] = glGetUniformLocation(F->treeLookProg, "u_viewKick");
    F->treeLookLoc[1] = glGetUniformLocation(F->treeLookProg, "u_viewJitter");
    F->shadowLightLoc = glGetUniformLocation(F->shadowProg, "u_light");
    glGenVertexArrays(1, &F->vao);
    glGenBuffers(1, &F->instanceVbo);
    glGenBuffers(1, &F->ubo);
    glBindVertexArray(F->vao);
    for (GLuint a = 0; a < (GLuint)(TREE_ATTRIB_FIRST_INSTANCE + TREE_INSTANCE_ATTRIBS); a++) glEnableVertexAttribArray(a);
    for (GLuint a = 0; a < TREE_INSTANCE_ATTRIBS; a++) forest_glVertexAttribDivisor(TREE_ATTRIB_FIRST_INSTANCE + a, 1);
    glBindVertexArray(0);
    size_t align = r->ubo_align > 0 ? (size_t)r->ubo_align : 256;   /* GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT (hle_renderer_init) */
    F->uboStride = (sizeof(HleForestU) + align - 1) / align * align;
    return 1;
}

/* This encode's instances and plan uniforms into their buffers (before the draws). */
void hle_forest_upload(HleRenderer *r)
{
    HleForest *F = &r->forest;
    if (!F->vao || F->nplans == 0) return;
    glBindBuffer(GL_ARRAY_BUFFER, F->instanceVbo);
    size_t ibytes = sizeof(HleTreeInstance) * (size_t)F->ninstances;
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(ibytes > 16 ? ibytes : 16), NULL, GL_STREAM_DRAW);   /* orphan */
    if (ibytes) glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)ibytes, F->instances);
    size_t ubytes = F->uboStride * (size_t)F->nplans;
    uint8_t *stage = calloc(1, ubytes);
    if (stage) {
        for (int k = 0; k < F->nplans; k++) memcpy(stage + F->uboStride * (size_t)k, &F->plans[k].u, sizeof(HleForestU));
        glBindBuffer(GL_UNIFORM_BUFFER, F->ubo);
        glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)ubytes, stage, GL_STREAM_DRAW);
        free(stage);
    }
}

/* Draw the trees of plan `planIndex` (a tree draw) in instanced batches, with the bound draw uniforms (binding 0), textures and
 * render state; in the look's shadow pass into the shadow map. Leaves the program and vertex array changed (the caller restores its
 * own). A wall's strip and layers are frame vertices: hle_render.c draws them. */
static void draw_batches(HleRenderer *r, const HleForestPlan *plan, int lookScene, int lookShadow);
void hle_forest_draw(HleRenderer *r, int planIndex)
{
    HleForest *F = &r->forest;
    if (!F->vao || planIndex < 0 || planIndex >= F->nplans) return;
    const HleForestPlan *plan = &F->plans[planIndex];
    const int lookScene = r->pass.pass == HLE_PASS_LOOK_SCENE, lookShadow = r->pass.pass == HLE_PASS_LOOK_SHADOW;
    if (plan->nbatches == 0 && plan->nmodelBatches == 0 && !plan->understory) return;
    forest_glBindBufferRange(GL_UNIFORM_BUFFER, 1, F->ubo, (GLintptr)(F->uboStride * (size_t)planIndex), (GLsizeiptr)sizeof(HleForestU));
    /* a wall with model trees: its strip cut down to the understory; the model trees last (they bind their own textures) */
    if (plan->understory && !lookShadow) hle_forest_draw_understory(r, plan);
    if (plan->nbatches > 0) draw_batches(r, plan, lookScene, lookShadow);
    hle_forest_draw_models(r, plan);
}

static void draw_batches(HleRenderer *r, const HleForestPlan *plan, int lookScene, int lookShadow)
{
    HleForest *F = &r->forest;
    if (lookShadow) {
        glUseProgram(F->shadowProg);
        glUniformMatrix4fv(F->shadowLightLoc, 1, GL_FALSE, r->pass.light);
    } else if (lookScene) {
        glUseProgram(F->treeLookProg);
        glUniform4fv(F->treeLookLoc[0], 1, r->pass.kick);
        glUniform4fv(F->treeLookLoc[1], 1, r->pass.jitter);
    } else {
        glUseProgram(F->treeProg);
    }
    glBindVertexArray(F->vao);
    int boundSpecies = -1;
    for (int b = 0; b < plan->nbatches; b++) {
        const HleForestBatch *batch = &F->batches[plan->firstBatch + b];
        const HleForestSpecies *sp = &F->species[batch->species];
        if (batch->species != boundSpecies) {   /* the mesh: position, normal, texel, card, (ao, kind, seed, size) */
            const GLsizei stride = HLE_TREE_VERTEX_FLOATS * sizeof(float);
            glBindBuffer(GL_ARRAY_BUFFER, sp->vbo);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (const void *)0);
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, (const void *)(3 * sizeof(float)));
            glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, (const void *)(6 * sizeof(float)));
            glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, (const void *)(8 * sizeof(float)));
            glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, stride, (const void *)(10 * sizeof(float)));
            boundSpecies = batch->species;
        }
        /* the batch's instances (no base instance in WebGL 2 / GLES 3.0: the attributes start at its first instance instead) */
        glBindBuffer(GL_ARRAY_BUFFER, F->instanceVbo);
        size_t first = sizeof(HleTreeInstance) * (size_t)batch->firstInstance;
        for (GLuint a = 0; a < TREE_INSTANCE_ATTRIBS; a++) {   /* 7 vec4, the corners' two uvec4 (RGBA8 words), the second card */
            const void *at = (const void *)(first + a * 4 * sizeof(float));
            if (a == 7 || a == 8) glVertexAttribIPointer(TREE_ATTRIB_FIRST_INSTANCE + a, 4, GL_UNSIGNED_INT, (GLsizei)sizeof(HleTreeInstance), at);
            else glVertexAttribPointer(TREE_ATTRIB_FIRST_INSTANCE + a, 4, GL_FLOAT, GL_FALSE, (GLsizei)sizeof(HleTreeInstance), at);
        }
        int count = sp->meshes.count[batch->variant][batch->level];
        forest_glDrawArraysInstanced(GL_TRIANGLES, sp->meshes.first[batch->variant][batch->level], count, batch->instanceCount);
        r->stats.triangles += count / 3 * batch->instanceCount;
    }
}

static void track_paths_free(HleTrackPaths *p)
{
    free(p->segments); free(p->cellStart); free(p->cellSegments);
    memset(p, 0, sizeof *p);
}

static int track_cell(float v, float origin) { return (int)floorf((v - origin) / HLE_TRACK_PATH_CELL); }

void hle_forest_set_track_paths(HleForest *F, const float *const *paths, const int *counts, int npaths)
{
    if (npaths < 1 || counts[0] < 2) npaths = 0;   /* a venue without a minimap route (an arena) has no track: no paths */
    uint64_t h = 1469598103934665603ull;
    for (int k = 0; k < npaths; k++)
        for (int i = 0; i < 2 * counts[k]; i++) { uint32_t b; memcpy(&b, &paths[k][i], 4); h = (h ^ b) * 1099511628211ull; }
    if (h == F->paths.signature) return;
    HleTrackPaths *p = &F->paths;
    track_paths_free(p);
    p->signature = h;
    F->nwallSides = 0;
    for (int k = 0; k < F->nwallTreeColumns; k++) free(F->wallTreeColumns[k].trees);   /* another track: the kept trees stood on the last one */
    F->nwallTreeColumns = 0;
    int cap = 0;
    for (int k = 0; k < npaths; k++) cap += counts[k];
    if (cap == 0 || !(p->segments = malloc(sizeof(float) * 4 * (size_t)cap))) return;
    float lo[2] = { INFINITY, INFINITY }, hi[2] = { -INFINITY, -INFINITY };
    for (int k = 0; k < npaths; k++) {
        int n = counts[k];
        if (n < 2) continue;
        for (int i = 0; i < (k == 0 ? n : n - 1); i++) {
            const float *a = &paths[k][2 * i], *b = &paths[k][2 * ((i + 1) % n)];
            if (length2(b[0] - a[0], b[1] - a[1]) > 4 * HLE_TRACK_PATH_CELL) continue;   /* a jump between pieces of a list, not road */
            float *s = &p->segments[4 * p->nsegments++];
            s[0] = a[0]; s[1] = a[1]; s[2] = b[0]; s[3] = b[1];
            for (int c = 0; c < 2; c++) { lo[c] = minf(lo[c], minf(a[c], b[c])); hi[c] = maxf(hi[c], maxf(a[c], b[c])); }
        }
    }
    if (p->nsegments == 0) return;
    p->x0 = lo[0]; p->z0 = lo[1];
    p->cellsX = track_cell(hi[0], p->x0) + 1; p->cellsZ = track_cell(hi[1], p->z0) + 1;
    int cells = p->cellsX * p->cellsZ, total = 0;
    p->cellStart = calloc((size_t)cells + 1, sizeof(int));
    if (!p->cellStart) { track_paths_free(p); p->signature = h; return; }
    for (int pass = 0; pass < 2; pass++) {
        int *fill = pass ? calloc((size_t)cells, sizeof(int)) : NULL;
        if (pass && !fill) { track_paths_free(p); p->signature = h; return; }
        for (int s = 0; s < p->nsegments; s++) {
            const float *g = &p->segments[4 * s];
            for (int x = track_cell(minf(g[0], g[2]), p->x0); x <= track_cell(maxf(g[0], g[2]), p->x0); x++)
                for (int z = track_cell(minf(g[1], g[3]), p->z0); z <= track_cell(maxf(g[1], g[3]), p->z0); z++) {
                    int c = z * p->cellsX + x;
                    if (pass) p->cellSegments[p->cellStart[c] + fill[c]++] = s; else p->cellStart[c + 1]++;
                }
        }
        if (!pass) {
            for (int c = 0; c < cells; c++) p->cellStart[c + 1] += p->cellStart[c];
            total = p->cellStart[cells];
            if (!(p->cellSegments = malloc(sizeof(int) * (size_t)(total > 0 ? total : 1)))) { track_paths_free(p); p->signature = h; return; }
        }
        free(fill);
    }
}

int hle_track_paths_nearest(const HleTrackPaths *p, float x, float z, float reach, float *px, float *pz, float *distance)
{
    if (!(reach >= 0) || p->nsegments == 0) return 0;
    int found = 0;
    float best = INFINITY;
    int x0 = track_cell(x - reach, p->x0), x1 = track_cell(x + reach, p->x0), z0 = track_cell(z - reach, p->z0), z1 = track_cell(z + reach, p->z0);
    if (x0 < 0) x0 = 0;
    if (z0 < 0) z0 = 0;
    if (x1 >= p->cellsX) x1 = p->cellsX - 1;
    if (z1 >= p->cellsZ) z1 = p->cellsZ - 1;
    for (int cz = z0; cz <= z1; cz++)
        for (int cx = x0; cx <= x1; cx++) {
            int c = cz * p->cellsX + cx;
            for (int k = p->cellStart[c]; k < p->cellStart[c + 1]; k++) {
                const float *g = &p->segments[4 * p->cellSegments[k]];
                float abx = g[2] - g[0], abz = g[3] - g[1], l2 = abx * abx + abz * abz;
                float t = l2 > 0 ? minf(1, maxf(0, ((x - g[0]) * abx + (z - g[1]) * abz) / l2)) : 0;
                float qx = g[0] + abx * t, qz = g[1] + abz * t, d = length2(x - qx, z - qz);
                if (d <= reach && d < best) { best = d; found = 1; if (px) *px = qx; if (pz) *pz = qz; }
            }
        }
    if (found && distance) *distance = best;
    return found;
}

int hle_frame_space(const HleFrame *f, int view, const float (*eyes)[3], int neyes, HleFrameSpace *out)
{
    if (!eyes) { eyes = (const float (*)[3])f->viewEyes; neyes = f->nviewEyes; }
    if (view < 0 || view >= neyes) return 0;
    for (int k = 0; k < 3; k++) out->eye[k] = eyes[view][k];
    out->xSign = f->mirrored ? 1.0f : -1.0f;
    return 1;
}
void hle_frame_space_game(const HleFrameSpace *s, const float p[3], float out[3])
{
    out[0] = s->eye[0] + p[0] * s->xSign / HLE_FRAME_SPACE_SCALE;
    out[1] = s->eye[1] + p[1] / HLE_FRAME_SPACE_SCALE;
    out[2] = s->eye[2] + p[2] / HLE_FRAME_SPACE_SCALE;
}
void hle_frame_space_frame(const HleFrameSpace *s, const float g[3], float out[3])
{
    out[0] = (g[0] - s->eye[0]) * HLE_FRAME_SPACE_SCALE * s->xSign;
    out[1] = (g[1] - s->eye[1]) * HLE_FRAME_SPACE_SCALE;
    out[2] = (g[2] - s->eye[2]) * HLE_FRAME_SPACE_SCALE;
}
int hle_track_paths_in_view_empty(const HleTrackPathsInView *p) { return !p->space || p->paths->nsegments == 0; }
int hle_track_paths_in_view_nearest(const HleTrackPathsInView *p, float x, float z, float reach, float *px, float *pz, float *distance)
{
    if (!p->space) return 0;
    float in[3] = { x, 0, z }, g[3], q[3];
    hle_frame_space_game(p->space, in, g);
    float gx, gz, d;
    if (!hle_track_paths_nearest(p->paths, g[0], g[2], reach / HLE_FRAME_SPACE_SCALE, &gx, &gz, &d)) return 0;
    float point[3] = { gx, p->space->eye[1], gz };
    hle_frame_space_frame(p->space, point, q);
    if (px) *px = q[0];
    if (pz) *pz = q[2];
    if (distance) *distance = d * HLE_FRAME_SPACE_SCALE;
    return 1;
}

/* Whether a tree's foot may stand there: roadClearance .. backdropDistance from the track's paths (RHLEForest.besideTrack); anywhere when
 * there are none or the frame's place in the world is not known. */
static int beside_track(const HleTrackPathsInView *p, float x, float z)
{
    if (hle_track_paths_in_view_empty(p)) return 1;
    float d;
    return hle_track_paths_in_view_nearest(p, x, z, HLE_TREE_BACKDROP_DISTANCE, NULL, NULL, &d) && d >= HLE_TREE_ROAD_CLEARANCE;
}

void hle_forest_free(HleForest *F)
{
    track_paths_free(&F->paths);
    for (int k = 0; k < F->nspecies; k++) {
        HleForestSpecies *sp = &F->species[k];
        if (sp->vbo) glDeleteBuffers(1, &sp->vbo);
        free(sp->meshes.floats);
        hle_tree_silhouette_free(&sp->silhouette);
    }
    free(F->species); free(F->joinedEnds); free(F->wallBands);
    for (int k = 0; k < F->nwallTops; k++) free(F->wallTops[k].tops);
    free(F->wallTops); free(F->planOf); free(F->plans); free(F->batches); free(F->instances);
    if (F->instanceVbo) glDeleteBuffers(1, &F->instanceVbo);
    if (F->ubo) glDeleteBuffers(1, &F->ubo);
    if (F->vao) glDeleteVertexArrays(1, &F->vao);
    GLuint progs[3] = { F->treeProg, F->treeLookProg, F->shadowProg };
    for (int k = 0; k < 3; k++) if (progs[k]) glDeleteProgram(progs[k]);
    free(F->layerBytes); free(F->layerPrevBytes);
    hle_forest_models_free(F);
    memset(F, 0, sizeof *F);
}
