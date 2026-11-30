/* Rush2049-Win/tests/hle_models_test.c — the CPU half of the GL host's model substitutes and rounded bodies: the GLB reader
 * (hle_glb.c), the car repaint, and the PN-triangle smoothing (hle_smooth.c). Run by Rush2049-Win/tests/run.sh (native, no GL).
 *
 * Checks:
 *   - the bundled round wheel (Resources/models/WHEELWHEEL1_LOD_LOD0.glb): high quality only, two game-textured materials
 *     (tiles 0 and 2), 640 triangles, radius ~ the N64 wheel's;
 *   - a GLB written here: node translation / rotation / scale baked into positions and normals, u8 indices, normalized u16
 *     COLOR_0, material extras (rhle_draw, rhle_paint), sampler modes, an embedded PNG texture, an unreadable file;
 *   - the repaint: base + w1 C1 + w2 C2 + w3 C3 clamped and rounded as RHLEModelLibrary.paintedPixels, untouched where the map is 0;
 *   - RGBA5551 -> RGB;
 *   - smoothing: the json's allowlist, which objects are smoothed, the pattern (15 vertices, 16 triangles per game triangle), a
 *     triangle off the data stays flat, the corners stay where the game put them, colour and s, t interpolate linearly. */
#include "hle_internal.h"
#include "hle_glb.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
static int near(float a, float b, float eps) { return fabsf(a - b) <= eps; }

/* ---- a small GLB ---- */

typedef struct { unsigned char *b; size_t n, cap; } Buf;
static void put(Buf *o, const void *p, size_t n)
{
    if (o->n + n > o->cap) { o->cap = (o->n + n) * 2; o->b = realloc(o->b, o->cap); }
    memcpy(o->b + o->n, p, n);
    o->n += n;
}
static void put32(Buf *o, uint32_t v) { unsigned char c[4] = { (unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24) }; put(o, c, 4); }
static void align4(Buf *o, unsigned char pad) { while (o->n % 4) put(o, &pad, 1); }

static void write_glb(const char *path, const char *json, const Buf *bin)
{
    Buf j = { 0 };
    put(&j, json, strlen(json));
    align4(&j, ' ');
    Buf b = { 0 };
    put(&b, bin->b, bin->n);
    align4(&b, 0);
    Buf o = { 0 };
    put32(&o, 0x46546C67); put32(&o, 2); put32(&o, (uint32_t)(12 + 8 + j.n + 8 + b.n));
    put32(&o, (uint32_t)j.n); put32(&o, 0x4E4F534A); put(&o, j.b, j.n);
    put32(&o, (uint32_t)b.n); put32(&o, 0x004E4942); put(&o, b.b, b.n);
    FILE *f = fopen(path, "wb");
    fwrite(o.b, 1, o.n, f);
    fclose(f);
    free(j.b); free(b.b); free(o.b);
}

static void test_wheel(const char *resources)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/models/WHEELWHEEL1_LOD_LOD0.glb", resources);
    HleGlbModel m;
    const char *err = NULL;
    CHECK(hle_glb_read(path, &m, &err) == 0, "wheel: %s", err ? err : "?");
    CHECK(m.highQualityOnly == 1, "wheel: high quality only");
    CHECK(m.nprimitives == 2, "wheel: %d primitives", m.nprimitives);
    int tris = 0, tiles = 0;
    float rmax = 0;
    for (int i = 0; i < m.nprimitives; i++) {
        tris += m.primitives[i].indexCount / 3;
        tiles |= 1 << m.primitives[i].n64Tile;
        CHECK(m.primitives[i].texture == -1, "wheel: game-textured materials have no texture of their own");
        for (int v = 0; v < m.primitives[i].vertexCount; v++) {
            const HleGlbVertex *x = &m.primitives[i].vertices[v];
            float r = sqrtf(x->py * x->py + x->pz * x->pz);
            if (r > rmax) rmax = r;
            CHECK(fabsf(x->px) <= 7.0001f, "wheel: x within the N64 wheel's -7..7");
        }
    }
    CHECK(tris == 640, "wheel: %d triangles", tris);
    CHECK(tiles == ((1 << 0) | (1 << 2)), "wheel: tiles %x", tiles);
    CHECK(rmax > 14 && rmax < 16.5f, "wheel: radius %.2f", rmax);
    hle_glb_free(&m);
}

static void test_written_glb(const char *dir)
{
    /* one triangle: positions (0,0,0) (1,0,0) (0,1,0), normals +z, uv, u16 normalized colours; u8 indices 0 1 2 */
    Buf bin = { 0 };
    float pos[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 }, nrm[9] = { 0, 0, 1, 0, 0, 1, 0, 0, 1 }, uv[6] = { 0, 0, 1, 0, 0, 1 };
    uint16_t col[12] = { 65535, 0, 0, 65535, 0, 65535, 0, 32768, 0, 0, 65535, 0 };
    unsigned char idx[3] = { 0, 1, 2 };
    put(&bin, pos, sizeof pos); put(&bin, nrm, sizeof nrm); put(&bin, uv, sizeof uv); put(&bin, col, sizeof col); put(&bin, idx, 3);
    align4(&bin, 0);
    size_t pngAt = bin.n;
    /* an embedded 2x1 PNG (written through png_write, read back as bytes) */
    char pngPath[1024];
    snprintf(pngPath, sizeof pngPath, "%s/two.png", dir);
    const unsigned char px[8] = { 10, 20, 30, 255, 200, 100, 50, 128 };
    CHECK(png_write(pngPath, 2, 1, px) == 0, "png_write");
    size_t pngLen = 0;
    unsigned char *png = read_file(pngPath, &pngLen);
    put(&bin, png, pngLen);
    free(png);
    char json[4096];
    snprintf(json, sizeof json,
        "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
        "\"nodes\":[{\"translation\":[10,0,0],\"children\":[1]},{\"mesh\":0,\"scale\":[2,2,2],\"rotation\":[0,0,0.70710678,0.70710678]}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2,\"COLOR_0\":3},\"indices\":4,\"material\":0}]}],"
        "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.5,1,1,1],\"baseColorTexture\":{\"index\":0}},"
        "\"extras\":{\"rhle_draw\":2}}],"
        "\"textures\":[{\"source\":0,\"sampler\":0}],\"samplers\":[{\"wrapS\":33071,\"wrapT\":33648,\"magFilter\":9728}],"
        "\"images\":[{\"bufferView\":5,\"mimeType\":\"image/png\"}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
        "{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
        "{\"bufferView\":2,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\"},"
        "{\"bufferView\":3,\"componentType\":5123,\"normalized\":true,\"count\":3,\"type\":\"VEC4\"},"
        "{\"bufferView\":4,\"componentType\":5121,\"count\":3,\"type\":\"SCALAR\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},{\"buffer\":0,\"byteOffset\":36,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":72,\"byteLength\":24},{\"buffer\":0,\"byteOffset\":96,\"byteLength\":24},"
        "{\"buffer\":0,\"byteOffset\":120,\"byteLength\":3},{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu}],"
        "\"buffers\":[{\"byteLength\":%zu}]}", pngAt, pngLen, bin.n);
    char path[1024];
    snprintf(path, sizeof path, "%s/tri.glb", dir);
    write_glb(path, json, &bin);
    free(bin.b);

    HleGlbModel m;
    const char *err = NULL;
    CHECK(hle_glb_read(path, &m, &err) == 0, "written: %s", err ? err : "?");
    CHECK(m.nprimitives == 1 && m.highQualityOnly == 0, "written: one primitive, not high quality only");
    if (m.nprimitives == 1) {
        const HleGlbPrimitive *p = &m.primitives[0];
        /* scale 2, rotate 90 degrees about z, translate x 10: (1,0,0) -> (10, 2, 0), (0,1,0) -> (8, 0, 0) */
        CHECK(near(p->vertices[0].px, 10, 1e-4f) && near(p->vertices[0].py, 0, 1e-4f), "written: vertex 0 at (10,0)");
        CHECK(near(p->vertices[1].px, 10, 1e-4f) && near(p->vertices[1].py, 2, 1e-4f), "written: vertex 1 (%g,%g)", p->vertices[1].px, p->vertices[1].py);
        CHECK(near(p->vertices[2].px, 8, 1e-4f) && near(p->vertices[2].py, 0, 1e-4f), "written: vertex 2 (%g,%g)", p->vertices[2].px, p->vertices[2].py);
        CHECK(near(p->vertices[0].nz, 1, 1e-5f), "written: normal stays unit +z");
        CHECK(near(p->vertices[1].a, 32768.0f / 65535, 1e-5f) && near(p->vertices[0].a, 1, 1e-6f) && near(p->vertices[2].b, 1, 1e-6f), "written: normalized u16 colour");
        CHECK(p->indexCount == 3 && p->indices[2] == 2, "written: u8 indices");
        CHECK(p->drawIndex == 2 && p->n64Tile == -1, "written: rhle_draw");
        CHECK(p->wrapS == 2 && p->wrapT == 1 && p->linear == 0, "written: sampler clamp / mirror / nearest");
        CHECK(near(p->factor[0], 0.5f, 1e-6f), "written: baseColorFactor");
        CHECK(p->hasColor && p->hasNormal && p->texture == 0, "written: attributes and texture slot");
        int w = 0, h = 0;
        unsigned char *t = hle_glb_texture_pixels(&m, 0, NULL, &w, &h);
        CHECK(t && w == 2 && h == 1 && !memcmp(t, px, 8), "written: embedded PNG");
        free(t);
    }
    hle_glb_free(&m);
    CHECK(hle_glb_read("/nonexistent/x.glb", &m, &err) != 0 && err, "unreadable file reports an error");
    hle_glb_free(&m);
}

static void test_repaint(void)
{
    float c[3][3];
    hle_glb_rgb5551(0xF801, c[0]);           /* red 31, green 0, blue 0, alpha bit */
    CHECK(near(c[0][0], 1, 1e-6f) && c[0][1] == 0 && c[0][2] == 0, "rgb5551 red");
    hle_glb_rgb5551((uint16_t)(16 << 6), c[1]);
    CHECK(near(c[1][1], 16.0f / 31, 1e-6f), "rgb5551 green");
    hle_glb_rgb5551((uint16_t)(31 << 1), c[2]);
    unsigned char base[12] = { 10, 20, 30, 77,  100, 100, 100, 255,  250, 0, 0, 9 };
    const unsigned char map[12] = { 0, 0, 0, 0,  128, 64, 0, 255,  255, 0, 255, 0 };
    hle_glb_repaint(base, map, 3, 1, (const float (*)[3])c);
    CHECK(base[0] == 10 && base[1] == 20 && base[2] == 30 && base[3] == 77, "repaint: map 0 leaves the texel");
    /* texel 1: r = 100 + 255 * (128/255 * 1) = 228; g = 100 + 255 * (64/255 * 16/31) = 133.03 -> 133; b = 100 */
    CHECK(base[4] == 228 && base[5] == 133 && base[6] == 100 && base[7] == 255, "repaint: %d %d %d", base[4], base[5], base[6]);
    /* texel 2: r = 250 + 255 clamps to 255; b = 0 + 255 * 1 = 255; alpha kept */
    CHECK(base[8] == 255 && base[9] == 0 && base[10] == 255 && base[11] == 9, "repaint: clamped %d %d %d", base[8], base[9], base[10]);
}

static void put_vertex(uint8_t *v, float wx, float wy, float wz, float s, float t, const uint8_t rgba[4])
{
    memset(v, 0, HLE_VERTEX_STRIDE);
    memcpy(v + 16, &s, 4); memcpy(v + 20, &t, 4);
    memcpy(v + 24, &wx, 4); memcpy(v + 28, &wy, 4); memcpy(v + 32, &wz, 4);
    memcpy(v + 36, rgba, 4);
}

static void test_smoothing(const char *resources)
{
    HleBodySmoothing s;
    hle_smooth_init(&s, resources, NULL, 4);
    CHECK(!hle_smooth_empty(&s), "smoothing: data loaded");
    CHECK(s.verticesPerTriangle == 15 && s.indicesPerTriangle == 48, "smoothing: pattern %d / %d", s.verticesPerTriangle, s.indicesPerTriangle);
    for (int k = 0; k < s.indicesPerTriangle; k++) CHECK(s.pattern[k] < 15u, "smoothing: pattern index in range");
    int panther = hle_smooth_body(&s, "CAR13FRAME1", 0);
    CHECK(panther >= 0, "smoothing: PANTHER (CAR13) allowed");
    CHECK(hle_smooth_body(&s, "CAR13SHEEN", 0) == panther, "smoothing: its SHEEN with its data");
    CHECK(hle_smooth_body(&s, "CAR13FRAME1", 1) < 0, "smoothing: level 0 only");
    CHECK(hle_smooth_body(&s, "CAR1FRAME1", 0) < 0, "smoothing: FORMULA 1 not on the allowlist");
    CHECK(hle_smooth_body(&s, "CAR13HOOD", 0) < 0, "smoothing: body and shell only");

    /* a triangle off the data (positions no body has): flat, corners in place, s / t and colour linear */
    float mv[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  100, 0, 0, 1 };   /* model -> world: x + 100 */
    float clip[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
    uint8_t verts[3 * HLE_VERTEX_STRIDE];
    const uint8_t c0[4] = { 0, 0, 0, 255 }, c1[4] = { 255, 0, 0, 255 }, c2[4] = { 0, 255, 0, 255 };
    put_vertex(verts, 100 + 5000, 5000, 5000, 0, 0, c0);
    put_vertex(verts + HLE_VERTEX_STRIDE, 100 + 5040, 5000, 5000, 32, 0, c1);
    put_vertex(verts + 2 * HLE_VERTEX_STRIDE, 100 + 5000, 5040, 5000, 0, 64, c2);
    uint8_t *out = NULL;
    size_t len = 0, cap = 0;
    int n = hle_smooth_tessellate(&s, panther, verts, 0, 1, mv, clip, &out, &len, &cap);
    CHECK(n == 1 && len == (size_t)15 * HLE_VERTEX_STRIDE, "smoothing: one triangle -> 15 vertices");
    for (int q = 0; q < 15 && n == 1; q++) {
        const uint8_t *v = out + (size_t)q * HLE_VERTEX_STRIDE;
        float p[4], st[2], w[3];
        memcpy(p, v, 16); memcpy(st, v + 16, 8); memcpy(w, v + 24, 12);
        const float *b = s.weights[q];
        CHECK(near(p[2], 5000, 1e-2f), "smoothing: flat off the data (z %g)", p[2]);
        CHECK(near(p[0], 5000 + 40 * b[1], 1e-2f) && near(p[1], 5000 + 40 * b[2], 1e-2f), "smoothing: position on the triangle");
        CHECK(near(w[0], p[0] + 100, 1e-2f), "smoothing: world through mv");
        CHECK(near(st[0], 32 * b[1], 1e-4f) && near(st[1], 64 * b[2], 1e-4f), "smoothing: s, t linear");
        CHECK(v[36] == (uint8_t)floorf(255 * b[1] + 0.5f) && v[37] == (uint8_t)floorf(255 * b[2] + 0.5f) && v[39] == 255, "smoothing: colour linear");
    }
    free(out);
    hle_smooth_free(&s);
}

int main(int argc, char **argv)
{
    const char *resources = argc > 1 ? argv[1] : "Rush2049-Mac/Resources";
    const char *scratch = argc > 2 ? argv[2] : "/tmp";
    test_wheel(resources);
    test_written_glb(scratch);
    test_repaint();
    test_smoothing(resources);
    if (failures) { fprintf(stderr, "hle_models_test: %d failures\n", failures); return 1; }
    printf("hle_models_test: ok\n");
    return 0;
}
