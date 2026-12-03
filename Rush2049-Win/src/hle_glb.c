/* Rush2049-Win/src/hle_glb.c — minimal glTF 2.0 binary reader and the car repaint (see hle_glb.h; port of
 * Rush2049-Mac/Sources/RenderHLE/RHLEModels.swift loadGLB / paintedPixels). Host code, presentation only. */
#include "hle_glb.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>

/* glass of a car body, by its material's name (RHLEEnvironmentScene.isGlass): WIND, WINS, BKWS or GLASS in any case */
static int material_is_glass(const char *name)
{
    char up[64];
    size_t n = 0;
    for (; name[n] && n < sizeof up - 1; n++) up[n] = (char)toupper((unsigned char)name[n]);
    up[n] = 0;
    return strstr(up, "WIND") || strstr(up, "WINS") || strstr(up, "BKWS") || strstr(up, "GLASS");
}

static uint32_t le32(const unsigned char *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static const Js *member(const Js *o, const char *key) { return json_get(o, key); }
static int member_int(const Js *o, const char *key, int fallback)
{
    const Js *v = member(o, key);
    return v && (v->type == JS_NUM || v->type == JS_BOOL) ? (int)v->num : fallback;
}
static const Js *item(const Js *array, int i)
{
    return array && array->type == JS_ARR && i >= 0 && i < array->n ? &array->kids[i] : NULL;
}
static int count(const Js *array) { return array && array->type == JS_ARR ? array->n : 0; }

/* ---- column-major 4x4 matrices (GL / simd convention) ---- */

static void mat_identity(float m[16]) { memset(m, 0, 16 * sizeof *m); m[0] = m[5] = m[10] = m[15] = 1; }
static void mat_mul(const float a[16], const float b[16], float out[16])
{
    float r[16];
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a[k * 4 + row] * b[c * 4 + k];
            r[c * 4 + row] = s;
        }
    memcpy(out, r, sizeof r);
}

/* a node's local matrix: "matrix", or T * R * S */
static void node_matrix(const Js *node, float m[16])
{
    const Js *mx = member(node, "matrix");
    if (count(mx) == 16) { for (int i = 0; i < 16; i++) m[i] = (float)mx->kids[i].num; return; }
    mat_identity(m);
    const Js *s = member(node, "scale");
    if (count(s) == 3) { m[0] = (float)s->kids[0].num; m[5] = (float)s->kids[1].num; m[10] = (float)s->kids[2].num; }
    const Js *q = member(node, "rotation");
    if (count(q) == 4) {
        float x = (float)q->kids[0].num, y = (float)q->kids[1].num, z = (float)q->kids[2].num, w = (float)q->kids[3].num;
        float r[16] = { 1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w), 0,
                        2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w), 0,
                        2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y), 0,
                        0, 0, 0, 1 };
        mat_mul(r, m, m);
    }
    const Js *t = member(node, "translation");
    if (count(t) == 3) {
        float tm[16];
        mat_identity(tm);
        tm[12] = (float)t->kids[0].num; tm[13] = (float)t->kids[1].num; tm[14] = (float)t->kids[2].num;
        mat_mul(tm, m, m);
    }
}

/* the inverse transpose of the upper 3x3 (normals), column-major 3x3 */
static void normal_matrix(const float m[16], float n[9])
{
    float a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], i = m[10];   /* rows */
    float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    float D = -(b * i - c * h), E = a * i - c * g, F = -(a * h - b * g);
    float G = b * f - c * e, H = -(a * f - c * d), I = a * e - b * d;
    float det = a * A + b * B + c * C;
    float k = det != 0 ? 1.0f / det : 0;
    /* inverse = adj / det, adj = cofactor^T; inverse transpose = cofactor / det: row r of it is (A B C), (D E F), (G H I) */
    n[0] = A * k; n[3] = B * k; n[6] = C * k;
    n[1] = D * k; n[4] = E * k; n[7] = F * k;
    n[2] = G * k; n[5] = H * k; n[8] = I * k;
}

/* ---- accessors ---- */

typedef struct {
    const Js *accessors, *views;
    const unsigned char *bin;
    size_t binLen;
} Reader;

/* An accessor's values as floats (count x comps), malloc'd. NULL on a bad accessor. */
static float *read_floats(const Reader *r, int ai, int *n, int *comps)
{
    const Js *a = item(r->accessors, ai);
    if (!a) return NULL;
    const Js *type = member(a, "type");
    int k = 0;
    if (type && type->type == JS_STR) {
        if (!strcmp(type->str, "SCALAR")) k = 1;
        else if (!strcmp(type->str, "VEC2")) k = 2;
        else if (!strcmp(type->str, "VEC3")) k = 3;
        else if (!strcmp(type->str, "VEC4")) k = 4;
    }
    int ct = member_int(a, "componentType", 0), cnt = member_int(a, "count", 0);
    const Js *nv = member(a, "normalized");
    int norm = nv && nv->type == JS_BOOL && nv->num != 0;
    const Js *view = item(r->views, member_int(a, "bufferView", -1));
    if (k == 0 || !view || cnt < 0) return NULL;
    size_t vo = (size_t)member_int(view, "byteOffset", 0), vl = (size_t)member_int(view, "byteLength", 0);
    if (vo > r->binLen) return NULL;
    if (vl > r->binLen - vo) vl = r->binLen - vo;
    const unsigned char *bytes = r->bin + vo;
    int csz = ct == 5126 || ct == 5125 ? 4 : ct == 5123 || ct == 5122 ? 2 : ct == 5121 || ct == 5120 ? 1 : 4;
    size_t stride = (size_t)member_int(view, "byteStride", 0);
    if (stride == 0) stride = (size_t)csz * (size_t)k;
    size_t base = (size_t)member_int(a, "byteOffset", 0);
    float *out = malloc(sizeof *out * (size_t)(cnt ? cnt : 1) * (size_t)k);
    if (!out) return NULL;
    for (int i = 0; i < cnt; i++)
        for (int c = 0; c < k; c++) {
            size_t o = base + (size_t)i * stride + (size_t)c * (size_t)csz;
            if (o + (size_t)csz > vl) { free(out); return NULL; }
            const unsigned char *p = bytes + o;
            float f;
            switch (ct) {
            case 5126: { uint32_t u = le32(p); memcpy(&f, &u, 4); break; }
            case 5125: f = (float)le32(p); break;
            case 5123: { uint16_t v = (uint16_t)(p[0] | p[1] << 8); f = norm ? (float)v / 65535 : (float)v; break; }
            case 5122: { int16_t v = (int16_t)(p[0] | p[1] << 8); f = norm ? fmaxf((float)v / 32767, -1) : (float)v; break; }
            case 5121: f = norm ? (float)p[0] / 255 : (float)p[0]; break;
            default: { int8_t v = (int8_t)p[0]; f = norm ? fmaxf((float)v / 127, -1) : (float)v; break; }
            }
            out[(size_t)i * (size_t)k + (size_t)c] = f;
        }
    *n = cnt;
    *comps = k;
    return out;
}

/* ---- the reader ---- */

typedef struct { int mesh; float m[16]; } Instance;

static void walk(const Js *nodes, int ni, const float parent[16], int depth, Instance **list, int *n, int *cap)
{
    const Js *node = item(nodes, ni);
    if (!node || depth >= 32) return;
    float local[16], m[16];
    node_matrix(node, local);
    mat_mul(parent, local, m);
    const Js *mesh = member(node, "mesh");
    if (mesh && mesh->type == JS_NUM) {
        if (*n == *cap) {
            int nc = *cap ? *cap * 2 : 8;
            Instance *g = realloc(*list, sizeof *g * (size_t)nc);
            if (!g) return;
            *list = g; *cap = nc;
        }
        (*list)[*n].mesh = (int)mesh->num;
        memcpy((*list)[*n].m, m, sizeof m);
        (*n)++;
    }
    const Js *kids = member(node, "children");
    for (int c = 0; c < count(kids); c++) walk(nodes, (int)kids->kids[c].num, m, depth + 1, list, n, cap);
}

/* the texture slot of (image, paint map), added when new */
static int texture_slot(HleGlbModel *m, int image, const char *paintMap)
{
    for (int t = 0; t < m->ntextures; t++) {
        const HleGlbTextureRef *r = &m->textures[t];
        if (r->image == image && ((!r->paintMap && !paintMap) || (r->paintMap && paintMap && !strcmp(r->paintMap, paintMap)))) return t;
    }
    HleGlbTextureRef *g = realloc(m->textures, sizeof *g * (size_t)(m->ntextures + 1));
    if (!g) return -1;
    m->textures = g;
    g[m->ntextures].image = image;
    g[m->ntextures].paintMap = paintMap ? strdup(paintMap) : NULL;
    return m->ntextures++;
}

static int wrap_mode(int gl) { return gl == 33648 ? 1 : (gl == 33071 ? 2 : 0); }

static int read_primitive(HleGlbModel *m, const Reader *r, const Js *pr, const float xf[16], const float nxf[9],
                          const Js *materials, const Js *textures, const Js *samplers, const char **error)
{
    if (member_int(pr, "mode", 4) != 4) return 0;   /* triangles only */
    const Js *attrs = member(pr, "attributes");
    const Js *pa = member(attrs, "POSITION");
    if (!pa || pa->type != JS_NUM) return 0;
    int n = 0, k = 0, nn = 0, nk = 0, un = 0, uk = 0, cn = 0, ck = 0;
    float *pos = read_floats(r, (int)pa->num, &n, &k);
    const Js *na = member(attrs, "NORMAL"), *ua = member(attrs, "TEXCOORD_0"), *ca = member(attrs, "COLOR_0"), *u1a = member(attrs, "TEXCOORD_1");
    float *nrm = na ? read_floats(r, (int)na->num, &nn, &nk) : NULL;
    float *uv = ua ? read_floats(r, (int)ua->num, &un, &uk) : NULL;
    float *col = ca ? read_floats(r, (int)ca->num, &cn, &ck) : NULL;
    if (!pos || k != 3 || (na && (!nrm || nk != 3 || nn < n)) || (ua && (!uv || uk != 2 || un < n)) ||
        (ca && (!col || ck < 3 || cn < n))) {
        free(pos); free(nrm); free(uv); free(col);
        *error = "bad vertex accessor";
        return -1;
    }
    HleGlbPrimitive p;
    memset(&p, 0, sizeof p);
    p.vertices = malloc(sizeof *p.vertices * (size_t)(n ? n : 1));
    if (!p.vertices) { free(pos); free(nrm); free(uv); free(col); *error = "out of memory"; return -1; }
    p.vertexCount = n;
    for (int i = 0; i < n; i++) {
        const float *q = pos + 3 * i;
        HleGlbVertex *v = &p.vertices[i];
        v->px = xf[0] * q[0] + xf[4] * q[1] + xf[8] * q[2] + xf[12];
        v->py = xf[1] * q[0] + xf[5] * q[1] + xf[9] * q[2] + xf[13];
        v->pz = xf[2] * q[0] + xf[6] * q[1] + xf[10] * q[2] + xf[14];
        v->nx = 0; v->ny = 0; v->nz = 1;
        if (nrm) {
            const float *s = nrm + 3 * i;
            float x = nxf[0] * s[0] + nxf[3] * s[1] + nxf[6] * s[2];
            float y = nxf[1] * s[0] + nxf[4] * s[1] + nxf[7] * s[2];
            float z = nxf[2] * s[0] + nxf[5] * s[1] + nxf[8] * s[2];
            float l = sqrtf(x * x + y * y + z * z);
            if (l > 0) { v->nx = x / l; v->ny = y / l; v->nz = z / l; } else { v->nx = x; v->ny = y; v->nz = z; }
        }
        v->u = uv ? uv[2 * i] : 0;
        v->v = uv ? uv[2 * i + 1] : 0;
        v->r = v->g = v->b = v->a = 1;
        if (col) {
            const float *c = col + (size_t)ck * (size_t)i;
            v->r = c[0]; v->g = c[1]; v->b = c[2]; v->a = ck == 4 ? c[3] : 1;
        }
    }
    free(pos); free(nrm); free(uv); free(col);
    if (u1a && u1a->type == JS_NUM) {
        int u1n = 0, u1k = 0;
        float *u1 = read_floats(r, (int)u1a->num, &u1n, &u1k);
        if (u1 && u1k == 2 && u1n >= n) p.uv1 = u1;
        else free(u1);
    }
    const Js *ia = member(pr, "indices");
    if (ia && ia->type == JS_NUM) {
        int in = 0, ik = 0;
        float *idx = read_floats(r, (int)ia->num, &in, &ik);
        if (!idx || ik != 1) { free(idx); free(p.vertices); *error = "bad index accessor"; return -1; }
        p.indices = malloc(sizeof *p.indices * (size_t)(in ? in : 1));
        if (!p.indices) { free(idx); free(p.vertices); *error = "out of memory"; return -1; }
        for (int i = 0; i < in; i++) {
            uint32_t v = (uint32_t)idx[i];
            p.indices[i] = v < (uint32_t)n ? v : 0;   /* an index past the vertices draws vertex 0 (GL would read outside) */
        }
        p.indexCount = in;
        free(idx);
    }
    p.texture = -1;
    p.factor[0] = p.factor[1] = p.factor[2] = p.factor[3] = 1;
    p.n64Tile = -1;
    p.linear = 1;
    p.hasColor = col != NULL || ca != NULL;
    p.hasNormal = na != NULL;
    const Js *mat = item(materials, member_int(pr, "material", -1));
    if (mat) {
        const Js *ex = member(mat, "extras");
        const Js *v;
        if ((v = member(ex, "rhle_draw")) && v->type == JS_NUM) p.drawIndex = (int)v->num;
        if ((v = member(ex, "rhle_n64_tile")) && v->type == JS_NUM) p.n64Tile = (int)v->num;
        if ((v = member(ex, "rhle_emit")) && v->type == JS_NUM) p.emit = (float)v->num;
        if ((v = member(ex, "rhle_cut")) && v->type == JS_NUM) p.cut = (int)v->num;
        const Js *name = member(mat, "name");
        if (name && name->type == JS_STR) { p.glass = material_is_glass(name->str); p.material = strdup(name->str); }
        const Js *paint = member(ex, "rhle_paint");
        const Js *pbr = member(mat, "pbrMetallicRoughness");
        const Js *f = member(pbr, "baseColorFactor");
        if (count(f) == 4) for (int c = 0; c < 4; c++) p.factor[c] = (float)f->kids[c].num;
        const Js *bct = member(pbr, "baseColorTexture");
        const Js *tx = item(textures, member_int(bct, "index", -1));
        if (tx) {
            const Js *src = member(tx, "source");
            if (src && src->type == JS_NUM)
                p.texture = texture_slot(m, (int)src->num, paint && paint->type == JS_STR ? paint->str : NULL);
            const Js *s = item(samplers, member_int(tx, "sampler", -1));
            if (s) {
                p.wrapS = wrap_mode(member_int(s, "wrapS", 10497));
                p.wrapT = wrap_mode(member_int(s, "wrapT", 10497));
                p.linear = member_int(s, "magFilter", 9729) != 9728;
            }
        }
    }
    HleGlbPrimitive *g = realloc(m->primitives, sizeof *g * (size_t)(m->nprimitives + 1));
    if (!g) { free(p.vertices); free(p.indices); free(p.material); free(p.uv1); *error = "out of memory"; return -1; }
    m->primitives = g;
    g[m->nprimitives++] = p;
    return 0;
}

int hle_glb_read(const char *path, HleGlbModel *out, const char **error)
{
    memset(out, 0, sizeof *out);
    *error = NULL;
    size_t len = 0;
    unsigned char *data = read_file(path, &len);
    if (!data) { *error = "unreadable"; return -1; }
    out->file = data;
    out->fileLen = len;
    if (len < 20 || le32(data) != 0x46546C67 || le32(data + 4) != 2) { *error = "not a GLB"; return -1; }
    char *jsonText = NULL;
    size_t off = 12;
    while (off + 8 <= len) {
        size_t chunk = le32(data + off);
        uint32_t type = le32(data + off + 4);
        size_t body = off + 8, end = chunk <= len - body ? body + chunk : len;
        if (type == 0x4E4F534A && !jsonText) {
            jsonText = malloc(end - body + 1);
            if (jsonText) { memcpy(jsonText, data + body, end - body); jsonText[end - body] = 0; }
        } else if (type == 0x004E4942) { out->bin = data + body; out->binLen = end - body; }
        off = body + chunk;
        if (off < body) break;   /* overflow */
    }
    Js *json = jsonText ? json_parse(jsonText) : NULL;
    free(jsonText);
    if (!json || json->type != JS_OBJ) { json_free(json); *error = "bad JSON chunk"; return -1; }

    const char *slash = strrchr(path, '/');
    size_t fl = slash ? (size_t)(slash - path) : 0;
    out->folder = malloc(fl + 2);
    if (out->folder) { memcpy(out->folder, path, fl); out->folder[fl] = 0; if (!slash) strcpy(out->folder, "."); }

    Reader r = { member(json, "accessors"), member(json, "bufferViews"), out->bin, out->binLen };
    const Js *images = member(json, "images");
    out->nimages = count(images);
    if (out->nimages) {
        out->imageUri = calloc((size_t)out->nimages, sizeof *out->imageUri);
        out->imageOffset = calloc((size_t)out->nimages, sizeof *out->imageOffset);
        out->imageLength = calloc((size_t)out->nimages, sizeof *out->imageLength);
        if (!out->imageUri || !out->imageOffset || !out->imageLength) { json_free(json); *error = "out of memory"; return -1; }
        for (int i = 0; i < out->nimages; i++) {
            const Js *im = &images->kids[i];
            const Js *uri = member(im, "uri");
            const Js *view = item(r.views, member_int(im, "bufferView", -1));
            if (view) {
                size_t vo = (size_t)member_int(view, "byteOffset", 0), vl = (size_t)member_int(view, "byteLength", 0);
                if (vo <= out->binLen) { out->imageOffset[i] = vo; out->imageLength[i] = vl <= out->binLen - vo ? vl : out->binLen - vo; }
            } else if (uri && uri->type == JS_STR && strncmp(uri->str, "data:", 5) != 0) {
                out->imageUri[i] = strdup(uri->str);
            }
        }
    }
    const Js *nodes = member(json, "nodes"), *meshes = member(json, "meshes"), *scenes = member(json, "scenes");
    Instance *inst = NULL;
    int ninst = 0, cap = 0;
    float identity[16];
    mat_identity(identity);
    const Js *scene = item(scenes, member_int(json, "scene", 0));
    const Js *roots = member(scene, "nodes");
    if (scene && roots && roots->type == JS_ARR) {
        for (int i = 0; i < roots->n; i++) walk(nodes, (int)roots->kids[i].num, identity, 0, &inst, &ninst, &cap);
    } else if (count(nodes) == 0) {
        for (int mi = 0; mi < count(meshes); mi++) {
            Instance *g = realloc(inst, sizeof *g * (size_t)(ninst + 1));
            if (!g) break;
            inst = g;
            inst[ninst].mesh = mi;
            memcpy(inst[ninst].m, identity, sizeof identity);
            ninst++;
        }
    }
    int rc = 0;
    for (int i = 0; i < ninst && rc == 0; i++) {
        const Js *mesh = item(meshes, inst[i].mesh);
        if (!mesh) continue;
        float nxf[9];
        normal_matrix(inst[i].m, nxf);
        const Js *prims = member(mesh, "primitives");
        for (int p = 0; p < count(prims) && rc == 0; p++)
            rc = read_primitive(out, &r, &prims->kids[p], inst[i].m, nxf, member(json, "materials"), member(json, "textures"),
                                member(json, "samplers"), error);
    }
    free(inst);
    const Js *hq = member(member(member(json, "asset"), "extras"), "rhle_high_quality_only");
    out->highQualityOnly = hq && hq->type == JS_BOOL && hq->num != 0;
    json_free(json);
    return rc;
}

void hle_glb_free(HleGlbModel *m)
{
    if (!m) return;
    for (int i = 0; i < m->nprimitives; i++) {
        free(m->primitives[i].vertices); free(m->primitives[i].indices); free(m->primitives[i].material); free(m->primitives[i].uv1);
    }
    free(m->primitives);
    for (int t = 0; t < m->ntextures; t++) free(m->textures[t].paintMap);
    free(m->textures);
    for (int i = 0; i < m->nimages; i++) if (m->imageUri) free(m->imageUri[i]);
    free(m->imageUri);
    free(m->imageOffset);
    free(m->imageLength);
    free(m->folder);
    free(m->file);
    memset(m, 0, sizeof *m);
}

static unsigned char *load_sibling(const HleGlbModel *m, const char *uri, int *w, int *h)
{
    size_t n = strlen(m->folder ? m->folder : ".") + strlen(uri) + 2;
    char *path = malloc(n);
    if (!path) return NULL;
    snprintf(path, n, "%s/%s", m->folder ? m->folder : ".", uri);
    unsigned char *px = png_load(path, w, h);
    free(path);
    return px;
}

void hle_glb_rgb5551(uint16_t c, float rgb[3])
{
    rgb[0] = (float)((c >> 11) & 31) / 31;
    rgb[1] = (float)((c >> 6) & 31) / 31;
    rgb[2] = (float)((c >> 1) & 31) / 31;
}

void hle_glb_repaint(unsigned char *base, const unsigned char *map, int w, int h, const float colors[3][3])
{
    size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; i < n; i++) {
        const unsigned char *p = map + 4 * i;
        if (p[0] == 0 && p[1] == 0 && p[2] == 0) continue;
        float w1 = (float)p[0] / 255, w2 = (float)p[1] / 255, w3 = (float)p[2] / 255;
        unsigned char *o = base + 4 * i;
        for (int c = 0; c < 3; c++) {
            float v = (float)o[c] + 255 * (w1 * colors[0][c] + w2 * colors[1][c] + w3 * colors[2][c]);
            v = v < 0 ? 0 : (v > 255 ? 255 : v);
            o[c] = (unsigned char)(v + 0.5f);
        }
    }
}

unsigned char *hle_glb_texture_pixels(const HleGlbModel *m, int t, const float paint[3][3], int *w, int *h)
{
    if (t < 0 || t >= m->ntextures) return NULL;
    const HleGlbTextureRef *ref = &m->textures[t];
    int ii = ref->image;
    if (ii < 0 || ii >= m->nimages) return NULL;
    unsigned char *px = NULL;
    if (m->imageUri[ii]) px = load_sibling(m, m->imageUri[ii], w, h);
    else if (m->imageLength[ii]) px = png_decode(m->bin + m->imageOffset[ii], m->imageLength[ii], w, h);
    if (!px) return NULL;
    /* a repaintable material: its image is a sibling file (RHLEModels: painted() reads images[i].uri) */
    if (paint && ref->paintMap && m->imageUri[ii]) {
        int mw = 0, mh = 0;
        unsigned char *map = load_sibling(m, ref->paintMap, &mw, &mh);
        if (map && mw == *w && mh == *h) hle_glb_repaint(px, map, *w, *h, paint);
        free(map);
    }
    return px;
}
