/* Rush2049-Win/src/hle_smooth.c — rounded N64 car bodies, high quality only (port of
 * Rush2049-Mac/Sources/RenderHLE/RHLEBodySmoothing.swift).
 *
 * A car body the game draws with its own model (CAR<n>FRAME1 level 0, and its environment-map shell CAR<n>SHEEN over it) is drawn
 * as curved PN triangles (Vlachos, Peters, Boyd, Mitchell 2001): each triangle the game drew this frame becomes L x L
 * sub-triangles on a cubic patch through its corners, bent by the corners' normals. Everything but the position is the game's:
 * s, t, colour and fog of every sub-triangle vertex are interpolated linearly between the triangle's own three vertices, and the
 * sub-triangles are drawn with the triangle's draw state, tiles and textures.
 *
 * The normals and which edges curve come from the whole body: models/body_smoothing.json (tools/remaster/smooth_bodies.py). Per
 * body: each position with its normals, one per smoothing group, and the edges whose ends take the same normals from the faces on
 * both sides. A corner takes the normal of its position nearest its face normal; only listed edges curve, so the two triangles of
 * an edge always build the same curve. A triangle whose corners are not in the data is drawn subdivided but flat.
 *
 * The game's triangles are found in model space through the call's matrix (world = v * MV; the vertices are s16, so model positions
 * round to integers). The cars drawn so are an allowlist (the json's "allow"; RUSH_SMOOTH_CARS on the desktop), the renderer smooths
 * only those, only with high quality, and never a body the pack replaces with a model. Presentation only. */
#include "hle_internal.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct HleSmoothBody {
    char prefix[16];            /* "CAR4" */
    int64_t *keys;              /* open addressing: packed integer model position (KEY_EMPTY: free) */
    int *vertexOf;              /* the vertex of each key */
    int tableCap;               /* power of two */
    float (*normals)[3];        /* every vertex's normals, one per smoothing group, in a row */
    int *normalFirst, *normalCount;
    int nvertices;
    int64_t *curvedEdges;       /* open addressing set of packed (lower vertex, higher vertex) */
    int edgeCap;
};

#define KEY_EMPTY INT64_MIN

static int64_t position_key(int32_t x, int32_t y, int32_t z)
{
    return (int64_t)((uint64_t)((int64_t)x & 0xFFFFF) << 40 | (uint64_t)((int64_t)y & 0xFFFFF) << 20 | (uint64_t)((int64_t)z & 0xFFFFF));
}
static int64_t edge_key(int a, int b) { int lo = a < b ? a : b, hi = a < b ? b : a; return (int64_t)lo << 32 | (int64_t)hi; }
static uint32_t hash64(int64_t k) { uint64_t h = (uint64_t)k * 0x9E3779B97F4A7C15ull; return (uint32_t)(h >> 32); }
static int pow2_at_least(int n) { int c = 16; while (c < n * 2) c <<= 1; return c; }

static int lookup_vertex(const HleSmoothBody *b, int64_t key)
{
    if (!b->tableCap) return -1;
    for (uint32_t i = hash64(key) & (uint32_t)(b->tableCap - 1);; i = (i + 1) & (uint32_t)(b->tableCap - 1)) {
        if (b->keys[i] == KEY_EMPTY) return -1;
        if (b->keys[i] == key) return b->vertexOf[i];
    }
}

static int edge_curves(const HleSmoothBody *b, int64_t key)
{
    if (!b->edgeCap) return 0;
    for (uint32_t i = hash64(key) & (uint32_t)(b->edgeCap - 1);; i = (i + 1) & (uint32_t)(b->edgeCap - 1)) {
        if (b->curvedEdges[i] == KEY_EMPTY) return 0;
        if (b->curvedEdges[i] == key) return 1;
    }
}

static void body_free(HleSmoothBody *b)
{
    free(b->keys); free(b->vertexOf); free(b->normals); free(b->normalFirst); free(b->normalCount); free(b->curvedEdges);
    memset(b, 0, sizeof *b);
}

static void allowed_free(HleBodySmoothing *s)
{
    for (int i = 0; i < s->nallowed; i++) free(s->allowed[i]);
    free(s->allowed);
    s->allowed = NULL;
    s->nallowed = 0;
}

static void allow(HleBodySmoothing *s, const char *prefix, size_t len)
{
    char **g = realloc(s->allowed, sizeof *g * (size_t)(s->nallowed + 1));
    if (!g) return;
    s->allowed = g;
    char *p = malloc(len + 1);
    if (!p) return;
    memcpy(p, prefix, len);
    p[len] = 0;
    s->allowed[s->nallowed++] = p;
}

/* one body of the json ("object", "vertices": [[[x,y,z], [[nx,ny,nz], ...]], ...], "curved_edges": [[a,b], ...]) */
static int load_body(HleSmoothBody *b, const Js *j)
{
    const Js *object = json_get(j, "object"), *verts = json_get(j, "vertices"), *edges = json_get(j, "curved_edges");
    if (!object || object->type != JS_STR) return -1;
    const char *frame = strstr(object->str, "FRAME1");
    if (!frame || (size_t)(frame - object->str) >= sizeof b->prefix) return -1;
    memset(b, 0, sizeof *b);
    memcpy(b->prefix, object->str, (size_t)(frame - object->str));
    int nv = verts && verts->type == JS_ARR ? verts->n : 0;
    int nn = 0;
    for (int i = 0; i < nv; i++) {
        const Js *v = &verts->kids[i];
        if (v->type == JS_ARR && v->n == 2 && v->kids[1].type == JS_ARR) nn += v->kids[1].n;
    }
    b->nvertices = nv;
    b->tableCap = pow2_at_least(nv);
    b->keys = malloc(sizeof *b->keys * (size_t)b->tableCap);
    b->vertexOf = malloc(sizeof *b->vertexOf * (size_t)b->tableCap);
    b->normals = malloc(sizeof *b->normals * (size_t)(nn ? nn : 1));
    b->normalFirst = calloc((size_t)(nv ? nv : 1), sizeof *b->normalFirst);
    b->normalCount = calloc((size_t)(nv ? nv : 1), sizeof *b->normalCount);
    int ne = edges && edges->type == JS_ARR ? edges->n : 0;
    b->edgeCap = pow2_at_least(ne);
    b->curvedEdges = malloc(sizeof *b->curvedEdges * (size_t)b->edgeCap);
    if (!b->keys || !b->vertexOf || !b->normals || !b->normalFirst || !b->normalCount || !b->curvedEdges) { body_free(b); return -1; }
    for (int i = 0; i < b->tableCap; i++) b->keys[i] = KEY_EMPTY;
    for (int i = 0; i < b->edgeCap; i++) b->curvedEdges[i] = KEY_EMPTY;
    int at = 0;
    for (int i = 0; i < nv; i++) {
        const Js *v = &verts->kids[i];
        b->normalFirst[i] = at;
        if (v->type != JS_ARR || v->n != 2 || v->kids[0].type != JS_ARR || v->kids[0].n != 3 || v->kids[1].type != JS_ARR) continue;
        const Js *p = &v->kids[0];
        int64_t key = position_key((int32_t)p->kids[0].num, (int32_t)p->kids[1].num, (int32_t)p->kids[2].num);
        uint32_t h = hash64(key) & (uint32_t)(b->tableCap - 1);
        while (b->keys[h] != KEY_EMPTY && b->keys[h] != key) h = (h + 1) & (uint32_t)(b->tableCap - 1);
        b->keys[h] = key;            /* a repeated position: the later vertex, as the Swift dictionary keeps */
        b->vertexOf[h] = i;
        const Js *ns = &v->kids[1];
        for (int k = 0; k < ns->n; k++) {
            const Js *n = &ns->kids[k];
            if (n->type != JS_ARR || n->n != 3) continue;
            for (int c = 0; c < 3; c++) b->normals[at][c] = (float)n->kids[c].num;
            at++;
            b->normalCount[i]++;
        }
    }
    for (int i = 0; i < ne; i++) {
        const Js *e = &edges->kids[i];
        if (e->type != JS_ARR || e->n != 2) continue;
        int64_t key = edge_key((int)e->kids[0].num, (int)e->kids[1].num);
        uint32_t h = hash64(key) & (uint32_t)(b->edgeCap - 1);
        while (b->curvedEdges[h] != KEY_EMPTY && b->curvedEdges[h] != key) h = (h + 1) & (uint32_t)(b->edgeCap - 1);
        b->curvedEdges[h] = key;
    }
    return 0;
}

static void load(HleBodySmoothing *s, const char *path)
{
    char *text = (char *)read_file(path, NULL);
    if (!text) return;
    Js *doc = json_parse(text);
    free(text);
    if (!doc) { fprintf(stderr, "[smooth] unreadable %s\n", path); return; }
    for (int i = 0; i < s->nbodies; i++) body_free(&s->bodies[i]);
    free(s->bodies);
    s->bodies = NULL;
    s->nbodies = 0;
    const Js *bodies = json_get(doc, "bodies");
    if (bodies && bodies->type == JS_ARR && bodies->n > 0) {
        s->bodies = calloc((size_t)bodies->n, sizeof *s->bodies);
        for (int i = 0; s->bodies && i < bodies->n; i++)
            if (load_body(&s->bodies[s->nbodies], &bodies->kids[i]) == 0) s->nbodies++;
    }
    allowed_free(s);
    const Js *al = json_get(doc, "allow");
    for (int i = 0; al && al->type == JS_ARR && i < al->n; i++)
        if (al->kids[i].type == JS_STR) allow(s, al->kids[i].str, strlen(al->kids[i].str));
    json_free(doc);
}

void hle_smooth_init(HleBodySmoothing *s, const char *resources, const char *pack, int level)
{
    memset(s, 0, sizeof *s);
    s->level = level < 1 ? 1 : level;
    int L = s->level;
    s->verticesPerTriangle = (L + 1) * (L + 2) / 2;
    s->indicesPerTriangle = 3 * L * L;
    s->weights = malloc(sizeof *s->weights * (size_t)s->verticesPerTriangle);
    s->pattern = malloc(sizeof *s->pattern * (size_t)s->indicesPerTriangle);
    int *row = malloc(sizeof *row * (size_t)(L + 1) * (size_t)(L + 1));
    if (!s->weights || !s->pattern || !row) { free(row); hle_smooth_free(s); return; }
    int n = 0;
    for (int i = 0; i <= L; i++)                 /* i steps toward corner 1, j toward corner 2 */
        for (int j = 0; j <= L - i; j++) {
            row[i * (L + 1) + j] = n;
            float v = (float)i / (float)L, u = (float)j / (float)L;
            s->weights[n][0] = 1 - v - u; s->weights[n][1] = v; s->weights[n][2] = u;
            n++;
        }
    int p = 0;
    for (int i = 0; i < L; i++)
        for (int j = 0; j < L - i; j++) {
            s->pattern[p++] = (uint32_t)row[i * (L + 1) + j];
            s->pattern[p++] = (uint32_t)row[(i + 1) * (L + 1) + j];
            s->pattern[p++] = (uint32_t)row[i * (L + 1) + j + 1];
            if (j + 1 < L - i) {
                s->pattern[p++] = (uint32_t)row[(i + 1) * (L + 1) + j];
                s->pattern[p++] = (uint32_t)row[(i + 1) * (L + 1) + j + 1];
                s->pattern[p++] = (uint32_t)row[i * (L + 1) + j + 1];
            }
        }
    free(row);
    const char *roots[2] = { resources, pack };
    for (int r = 0; r < 2; r++) {         /* the pack's file, when it has one, wins */
        if (!roots[r] || !*roots[r]) continue;
        char path[1200];
        snprintf(path, sizeof path, "%s/models/body_smoothing.json", roots[r]);
        load(s, path);
    }
#ifndef __EMSCRIPTEN__
    const char *e = getenv("RUSH_SMOOTH_CARS");
    if (e) {
        allowed_free(s);
        if (!strcmp(e, "all")) { for (int i = 0; i < s->nbodies; i++) allow(s, s->bodies[i].prefix, strlen(s->bodies[i].prefix)); }
        else if (strcmp(e, "none") != 0) {
            for (const char *q = e; *q;) {
                const char *c = strchr(q, ',');
                size_t len = c ? (size_t)(c - q) : strlen(q);
                if (len) allow(s, q, len);
                q += len + (c ? 1 : 0);
            }
        }
    }
#endif
}

void hle_smooth_free(HleBodySmoothing *s)
{
    for (int i = 0; i < s->nbodies; i++) body_free(&s->bodies[i]);
    free(s->bodies);
    allowed_free(s);
    free(s->weights);
    free(s->pattern);
    memset(s, 0, sizeof *s);
}

int hle_smooth_empty(const HleBodySmoothing *s) { return s->nbodies == 0 || s->nallowed == 0 || !s->weights; }

int hle_smooth_body(const HleBodySmoothing *s, const char *name, int lod)
{
    if (lod != 0 || strncmp(name, "CAR", 3) != 0) return -1;
    size_t L = strlen(name), plen;
    const char *frame = strstr(name, "FRAME1");
    if (frame && frame + 6 == name + L) plen = (size_t)(frame - name);
    else if (L >= 5 && !strcmp(name + L - 5, "SHEEN")) plen = L - 5;
    else return -1;
    int allowed = 0;
    for (int i = 0; i < s->nallowed && !allowed; i++) allowed = strlen(s->allowed[i]) == plen && !strncmp(s->allowed[i], name, plen);
    if (!allowed) return -1;
    for (int i = 0; i < s->nbodies; i++)
        if (strlen(s->bodies[i].prefix) == plen && !strncmp(s->bodies[i].prefix, name, plen)) return i;
    return -1;
}

typedef struct { float x, y, z; } V3;
static V3 v3(float x, float y, float z) { V3 r = { x, y, z }; return r; }
static V3 add(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static V3 sub(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static V3 mul(V3 a, float k) { return v3(a.x * k, a.y * k, a.z * k); }
static float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 cross(V3 a, V3 b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static V3 normalize(V3 a) { float l = sqrtf(dot(a, a)); return l > 0 ? mul(a, 1 / l) : a; }

/* PN patch positions (model space) of one triangle at the pattern's weights: corners p, corner normals n, per edge (0-1, 1-2, 2-0)
 * whether it curves */
static void patch(const HleBodySmoothing *s, const V3 p[3], const V3 n[3], const int curved[3], V3 *out)
{
    V3 b[3][3];   /* b[i][j]: the control point near corner i on edge i-j */
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            if (i == j) continue;
            int e = (i + 1) % 3 == j ? i : j;      /* edge index of (i, j): 0-1 -> 0, 1-2 -> 1, 2-0 -> 2 */
            V3 straight = mul(add(mul(p[i], 2), p[j]), 1.0f / 3);
            b[i][j] = curved[e] ? sub(straight, mul(n[i], dot(sub(p[j], p[i]), n[i]) / 3)) : straight;
        }
    V3 b210 = b[0][1], b120 = b[1][0], b021 = b[1][2], b012 = b[2][1], b102 = b[2][0], b201 = b[0][2];
    V3 e = mul(add(add(add(b210, b120), add(b021, b012)), add(b102, b201)), 1.0f / 6);
    V3 v = mul(add(add(p[0], p[1]), p[2]), 1.0f / 3);
    V3 b111 = add(e, mul(sub(e, v), 0.5f));
    for (int q = 0; q < s->verticesPerTriangle; q++) {
        float a = s->weights[q][0], bb = s->weights[q][1], c = s->weights[q][2];
        V3 t1 = add(add(mul(p[0], a * a * a), mul(p[1], bb * bb * bb)), mul(p[2], c * c * c));
        V3 t2 = mul(add(add(mul(b210, a * a * bb), mul(b120, a * bb * bb)), mul(b201, a * a * c)), 3);
        V3 t3 = mul(add(add(mul(b021, bb * bb * c), mul(b012, bb * c * c)), mul(b102, a * c * c)), 3);
        out[q] = add(add(add(t1, t2), t3), mul(b111, 6 * a * bb * c));
    }
}

/* the tessellated model positions of a triangle the game drew with model positions m (rounded to the s16 grid) */
static void positions(const HleBodySmoothing *s, const HleSmoothBody *body, const V3 m[3], V3 *out)
{
    V3 grid[3];
    int32_t r[3][3];
    for (int k = 0; k < 3; k++) {
        r[k][0] = (int32_t)roundf(m[k].x); r[k][1] = (int32_t)roundf(m[k].y); r[k][2] = (int32_t)roundf(m[k].z);
        grid[k] = v3((float)r[k][0], (float)r[k][1], (float)r[k][2]);
    }
    int idx[3];
    for (int k = 0; k < 3; k++) idx[k] = lookup_vertex(body, position_key(r[k][0], r[k][1], r[k][2]));
    static const int straight[3] = { 0, 0, 0 };
    V3 c = cross(sub(grid[1], grid[0]), sub(grid[2], grid[0]));
    if (idx[0] < 0 || idx[1] < 0 || idx[2] < 0) {
        V3 face = normalize(c);
        V3 n[3] = { face, face, face };
        patch(s, grid, n, straight, out);
        return;
    }
    V3 face = sqrtf(dot(c, c)) > 0 ? normalize(c) : v3(0, 1, 0);
    V3 n[3];
    for (int k = 0; k < 3; k++) {     /* the group nearest the face */
        int first = body->normalFirst[idx[k]], cnt = body->normalCount[idx[k]];
        n[k] = face;
        float best = 0;
        for (int g = 0; g < cnt; g++) {
            V3 cand = v3(body->normals[first + g][0], body->normals[first + g][1], body->normals[first + g][2]);
            float d = dot(cand, face);
            if (g == 0 || d > best) { best = d; n[k] = cand; }
        }
    }
    int curved[3] = { edge_curves(body, edge_key(idx[0], idx[1])), edge_curves(body, edge_key(idx[1], idx[2])),
                      edge_curves(body, edge_key(idx[2], idx[0])) };
    patch(s, grid, n, curved, out);
}

/* the inverse of a column-major 4x4 (general), 0 when singular */
static int invert(const float m[16], float inv[16])
{
    float a[16];
    a[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    a[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    a[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    a[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    a[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    a[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    a[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    a[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    a[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    a[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    a[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    a[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    a[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    a[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    a[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    a[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * a[0] + m[1] * a[4] + m[2] * a[8] + m[3] * a[12];
    if (det == 0) return 0;
    for (int i = 0; i < 16; i++) inv[i] = a[i] / det;
    return 1;
}

static void transform(const float m[16], float x, float y, float z, float w, float out[4])
{
    for (int r = 0; r < 4; r++) out[r] = m[r] * x + m[4 + r] * y + m[8 + r] * z + m[12 + r] * w;
}

static float rd32(const uint8_t *p) { float f; memcpy(&f, p, 4); return f; }   /* RDLF floats: little-endian, as the host */

int hle_smooth_tessellate(const HleBodySmoothing *s, int bodyIndex, const uint8_t *verts, int first, int count, const float mv[16],
                          const float mvpf[16], uint8_t **out, size_t *outLen, size_t *outCap)
{
    if (bodyIndex < 0 || bodyIndex >= s->nbodies || count <= 0) return 0;
    const HleSmoothBody *body = &s->bodies[bodyIndex];
    float inverse[16];
    if (!invert(mv, inverse)) memset(inverse, 0, sizeof inverse);
    const int per = s->verticesPerTriangle;
    size_t need = *outLen + (size_t)count * (size_t)per * HLE_VERTEX_STRIDE;
    if (need > *outCap) {
        size_t nc = *outCap ? *outCap : 65536;
        while (nc < need) nc *= 2;
        uint8_t *g = realloc(*out, nc);
        if (!g) return -1;
        *out = g;
        *outCap = nc;
    }
    V3 pos[64];   /* (level + 1)(level + 2) / 2 vertices: level <= 9 */
    if (per > 64) return 0;
    uint8_t *o = *out + *outLen;
    for (int t = 0; t < count; t++) {
        V3 model[3];
        float st[3][2], c[3][4];
        for (int k = 0; k < 3; k++) {
            const uint8_t *v = verts + (size_t)(first + 3 * t + k) * HLE_VERTEX_STRIDE;
            float m4[4];
            transform(inverse, rd32(v + 24), rd32(v + 28), rd32(v + 32), 1, m4);
            model[k] = v3(m4[0], m4[1], m4[2]);
            st[k][0] = rd32(v + 16); st[k][1] = rd32(v + 20);
            for (int q = 0; q < 4; q++) c[k][q] = (float)v[36 + q];
        }
        positions(s, body, model, pos);
        for (int q = 0; q < per; q++) {
            float clip[4], world[4];
            transform(mvpf, pos[q].x, pos[q].y, pos[q].z, 1, clip);
            transform(mv, pos[q].x, pos[q].y, pos[q].z, 1, world);
            const float *b = s->weights[q];
            float sv = b[0] * st[0][0] + b[1] * st[1][0] + b[2] * st[2][0];
            float tv = b[0] * st[0][1] + b[1] * st[1][1] + b[2] * st[2][1];
            memcpy(o, clip, 16);
            memcpy(o + 16, &sv, 4);
            memcpy(o + 20, &tv, 4);
            memcpy(o + 24, world, 12);
            for (int k = 0; k < 4; k++) {
                float x = b[0] * c[0][k] + b[1] * c[1][k] + b[2] * c[2][k] + 0.5f;
                x = x < 0 ? 0 : (x > 255 ? 255 : x);
                o[36 + k] = (uint8_t)floorf(x);
            }
            o += HLE_VERTEX_STRIDE;
        }
    }
    *outLen = (size_t)(o - *out);
    return count;
}
