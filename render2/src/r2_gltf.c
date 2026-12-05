/* render2/src/r2_gltf.c — glTF 2.0 reader (r2_gltf.h) */
#include "r2_gltf.h"
#include "r2_json.h"
#include "r2_math.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_BUFFERS = 64 };

struct R2GltfDoc {
    R2Json *json;
    uint8_t *glbJson;              /* the GLB's JSON chunk (the tree is parsed from it) */
    uint8_t *buffers[MAX_BUFFERS];
    size_t bufferLength[MAX_BUFFERS];
    int nbuffers;
    int glb;
};

typedef struct {
    const uint8_t *data;   /* first element */
    int count, components, componentType, normalized;
    size_t stride;
} Accessor;

static int type_components(const char *t)
{
    if (!t) return 0;
    if (!strcmp(t, "SCALAR")) return 1;
    if (!strcmp(t, "VEC2")) return 2;
    if (!strcmp(t, "VEC3")) return 3;
    if (!strcmp(t, "VEC4")) return 4;
    if (!strcmp(t, "MAT4")) return 16;
    return 0;
}

static int component_size(int type)
{
    switch (type) {
    case 5120: case 5121: return 1;
    case 5122: case 5123: return 2;
    case 5125: case 5126: return 4;
    default: return 0;
    }
}

static int accessor(const R2GltfDoc *d, int index, Accessor *out)
{
    const R2Json *a = r2_json_at(r2_json_get(d->json, "accessors"), index);
    if (!a) return 0;
    memset(out, 0, sizeof *out);
    out->count = r2_json_int(r2_json_get(a, "count"), 0);
    out->componentType = r2_json_int(r2_json_get(a, "componentType"), 0);
    out->components = type_components(r2_json_string(r2_json_get(a, "type")));
    out->normalized = r2_json_int(r2_json_get(a, "normalized"), 0);
    int cs = component_size(out->componentType);
    if (!out->components || !cs) return 0;
    const R2Json *bvi = r2_json_get(a, "bufferView");
    if (!bvi) return 0;   /* sparse-only / zero-filled accessors are not used by our exports */
    const R2Json *bv = r2_json_at(r2_json_get(d->json, "bufferViews"), r2_json_int(bvi, -1));
    int buffer = r2_json_int(r2_json_get(bv, "buffer"), -1);
    if (!bv || buffer < 0 || buffer >= d->nbuffers || !d->buffers[buffer]) return 0;
    size_t offset = (size_t)r2_json_number(r2_json_get(bv, "byteOffset"), 0) + (size_t)r2_json_number(r2_json_get(a, "byteOffset"), 0);
    size_t stride = (size_t)r2_json_number(r2_json_get(bv, "byteStride"), 0);
    out->stride = stride ? stride : (size_t)(cs * out->components);
    size_t need = out->count ? offset + out->stride * (size_t)(out->count - 1) + (size_t)(cs * out->components) : offset;
    if (need > d->bufferLength[buffer]) return 0;
    out->data = d->buffers[buffer] + offset;
    return 1;
}

/* element i, component c as a float (normalized integers to [-1, 1] / [0, 1] as glTF defines) */
static float component(const Accessor *a, int i, int c)
{
    const uint8_t *p = a->data + a->stride * (size_t)i + (size_t)(component_size(a->componentType) * c);
    switch (a->componentType) {
    case 5126: { float v; memcpy(&v, p, 4); return v; }
    case 5120: { int8_t v = (int8_t)*p; return a->normalized ? fmaxf((float)v / 127.0f, -1.0f) : (float)v; }
    case 5121: { uint8_t v = *p; return a->normalized ? (float)v / 255.0f : (float)v; }
    case 5122: { int16_t v; memcpy(&v, p, 2); return a->normalized ? fmaxf((float)v / 32767.0f, -1.0f) : (float)v; }
    case 5123: { uint16_t v; memcpy(&v, p, 2); return a->normalized ? (float)v / 65535.0f : (float)v; }
    case 5125: { uint32_t v; memcpy(&v, p, 4); return (float)v; }
    default: return 0;
    }
}

static uint32_t index_at(const Accessor *a, int i)
{
    const uint8_t *p = a->data + a->stride * (size_t)i;
    switch (a->componentType) {
    case 5121: return *p;
    case 5123: { uint16_t v; memcpy(&v, p, 2); return v; }
    case 5125: { uint32_t v; memcpy(&v, p, 4); return v; }
    default: return 0;
    }
}

R2GltfDoc *r2_gltf_parse(const uint8_t *bytes, size_t length, const char **error)
{
    R2GltfDoc *d = calloc(1, sizeof *d);
    if (!d) { *error = "out of memory"; return NULL; }
    const uint8_t *json = bytes;
    size_t jsonLength = length;
    if (length >= 12 && !memcmp(bytes, "glTF", 4)) {
        d->glb = 1;
        size_t at = 12;
        json = NULL;
        while (at + 8 <= length) {
            uint32_t chunkLength, chunkType;
            memcpy(&chunkLength, bytes + at, 4);
            memcpy(&chunkType, bytes + at + 4, 4);
            if (at + 8 + chunkLength > length) break;
            if (chunkType == 0x4E4F534A && !json) { json = bytes + at + 8; jsonLength = chunkLength; }
            else if (chunkType == 0x004E4942 && !d->buffers[0]) {
                d->buffers[0] = malloc(chunkLength ? chunkLength : 1);
                if (d->buffers[0]) memcpy(d->buffers[0], bytes + at + 8, chunkLength);
                d->bufferLength[0] = chunkLength;
            }
            at += 8 + chunkLength;
        }
        if (!json) { *error = "GLB without a JSON chunk"; r2_gltf_free_doc(d); return NULL; }
    }
    d->json = r2_json_parse((const char *)json, jsonLength);
    if (!d->json) { *error = "not JSON"; r2_gltf_free_doc(d); return NULL; }
    const R2Json *buffers = r2_json_get(d->json, "buffers");
    d->nbuffers = buffers && buffers->type == R2_JSON_ARRAY ? buffers->n : 0;
    if (d->nbuffers > MAX_BUFFERS) { *error = "too many buffers"; r2_gltf_free_doc(d); return NULL; }
    return d;
}

int r2_gltf_buffer_count(const R2GltfDoc *d) { return d->nbuffers; }

const char *r2_gltf_buffer_uri(const R2GltfDoc *d, int i)
{
    if (d->glb && i == 0 && d->buffers[0]) return NULL;
    return r2_json_string(r2_json_get(r2_json_at(r2_json_get(d->json, "buffers"), i), "uri"));
}

void r2_gltf_set_buffer(R2GltfDoc *d, int i, uint8_t *bytes, size_t length)
{
    if (i < 0 || i >= d->nbuffers) { free(bytes); return; }
    free(d->buffers[i]);
    d->buffers[i] = bytes;
    d->bufferLength[i] = length;
}

void r2_gltf_free_doc(R2GltfDoc *d)
{
    if (!d) return;
    r2_json_free(d->json);
    for (int i = 0; i < MAX_BUFFERS; i++) free(d->buffers[i]);
    free(d->glbJson);
    free(d);
}

void r2_model_free(R2Model *m)
{
    free(m->vertices); free(m->indices); free(m->primitives); free(m->materials); free(m->textures);
    for (int i = 0; i < m->nimages; i++) { free((void *)m->images[i].bytes); free(m->images[i].rgba); }
    free(m->images); free(m->lights); free(m->glbBinary);
    memset(m, 0, sizeof *m);
}

/* ---------------------------------------------------------------- materials, textures, images, lights */

static int texture_ref(const R2Json *info) { return info ? r2_json_int(r2_json_get(info, "index"), -1) : -1; }

static void read_material(const R2Json *m, R2Material *out)
{
    memset(out, 0, sizeof *out);
    snprintf(out->name, sizeof out->name, "%s", r2_json_string(r2_json_get(m, "name")) ? r2_json_string(r2_json_get(m, "name")) : "");
    const R2Json *pbr = r2_json_get(m, "pbrMetallicRoughness");
    out->baseColor[0] = out->baseColor[1] = out->baseColor[2] = out->baseColor[3] = 1;
    r2_json_floats(r2_json_get(pbr, "baseColorFactor"), out->baseColor, 4);
    out->metallic = (float)r2_json_number(r2_json_get(pbr, "metallicFactor"), 1);
    out->roughness = (float)r2_json_number(r2_json_get(pbr, "roughnessFactor"), 1);
    out->baseColorTexture = texture_ref(r2_json_get(pbr, "baseColorTexture"));
    out->metallicRoughnessTexture = texture_ref(r2_json_get(pbr, "metallicRoughnessTexture"));
    const R2Json *normal = r2_json_get(m, "normalTexture"), *occlusion = r2_json_get(m, "occlusionTexture");
    out->normalTexture = texture_ref(normal);
    out->normalScale = (float)r2_json_number(r2_json_get(normal, "scale"), 1);
    out->occlusionTexture = texture_ref(occlusion);
    out->occlusionStrength = (float)r2_json_number(r2_json_get(occlusion, "strength"), 1);
    out->emissiveTexture = texture_ref(r2_json_get(m, "emissiveTexture"));
    r2_json_floats(r2_json_get(m, "emissiveFactor"), out->emissive, 3);
    const R2Json *extras = r2_json_get(m, "extras");
    float strength = (float)r2_json_number(r2_json_get(r2_json_get(r2_json_get(m, "extensions"), "KHR_materials_emissive_strength"), "emissiveStrength"), 1);
    /* older exports: the strength in extras, the emissive colour the base colour texture */
    float legacy = (float)r2_json_number(r2_json_get(extras, "rhle_emit"), 0);
    if (legacy > 0 && out->emissiveTexture < 0 && out->emissive[0] + out->emissive[1] + out->emissive[2] == 0) {
        out->emissiveTexture = out->baseColorTexture;
        out->emissive[0] = out->emissive[1] = out->emissive[2] = 1;
        strength = legacy;
    }
    for (int k = 0; k < 3; k++) out->emissive[k] *= strength;
    const char *mode = r2_json_string(r2_json_get(m, "alphaMode"));
    out->alphaMode = !mode ? R2_ALPHA_OPAQUE : !strcmp(mode, "MASK") ? R2_ALPHA_MASK : !strcmp(mode, "BLEND") ? R2_ALPHA_BLEND : R2_ALPHA_OPAQUE;
    if (r2_json_int(r2_json_get(extras, "cut"), 0) || r2_json_int(r2_json_get(extras, "rhle_cut"), 0)) out->alphaMode = R2_ALPHA_MASK;
    out->alphaCutoff = (float)r2_json_number(r2_json_get(m, "alphaCutoff"), 0.5);
    out->doubleSided = r2_json_int(r2_json_get(m, "doubleSided"), 0);
    /* extras.rhle_lightmap: 1 the diffuse light from the lightmap (TEXCOORD_1); 2 likewise, and the metallic-roughness texture is the
     * lightmap's own layout too (sampled on TEXCOORD_1: a tiled surface's baked roughness, the wet road's puddles) */
    const R2Json *lm = r2_json_get(extras, "rhle_lightmap");
    out->lightmapped = lm ? (r2_json_int(lm, 1) == 2 ? 2 : 1) : 0;
    out->road = !strncmp(out->name, "road_", 5);
    out->decal = r2_json_int(r2_json_get(extras, "r2_decal"), 0);
    out->noFill = r2_json_int(r2_json_get(extras, "r2_no_fill"), 0) || strstr(out->name, "grass") != NULL;
    out->paintImage = -1;
}

static void read_light(const R2Json *l, R2Light *out)
{
    memset(out, 0, sizeof *out);
    snprintf(out->name, sizeof out->name, "%s", r2_json_string(r2_json_get(l, "name")) ? r2_json_string(r2_json_get(l, "name")) : "");
    const char *type = r2_json_string(r2_json_get(l, "type"));
    out->type = !type ? R2_LIGHT_POINT : !strcmp(type, "directional") ? R2_LIGHT_DIRECTIONAL : !strcmp(type, "spot") ? R2_LIGHT_SPOT : R2_LIGHT_POINT;
    out->color[0] = out->color[1] = out->color[2] = 1;
    r2_json_floats(r2_json_get(l, "color"), out->color, 3);
    out->intensity = (float)r2_json_number(r2_json_get(l, "intensity"), 1);
    out->range = (float)r2_json_number(r2_json_get(l, "range"), 0);
    const R2Json *spot = r2_json_get(l, "spot");
    out->innerCone = (float)r2_json_number(r2_json_get(spot, "innerConeAngle"), 0);
    out->outerCone = (float)r2_json_number(r2_json_get(spot, "outerConeAngle"), 0.7853982);
}

/* ---------------------------------------------------------------- nodes and meshes */

typedef struct {
    const R2GltfDoc *d;
    R2Model *m;
    uint32_t vcap, icap; int pcap, lcap;
    const char *error;
    const R2Light *lightDefs; int nlightDefs;
} Builder;

static void node_matrix(const R2Json *node, float out[16])
{
    float m[16];
    if (r2_json_floats(r2_json_get(node, "matrix"), m, 16) == 16) { memcpy(out, m, sizeof m); return; }
    float t[3] = { 0, 0, 0 }, q[4] = { 0, 0, 0, 1 }, s[3] = { 1, 1, 1 };
    r2_json_floats(r2_json_get(node, "translation"), t, 3);
    r2_json_floats(r2_json_get(node, "rotation"), q, 4);
    r2_json_floats(r2_json_get(node, "scale"), s, 3);
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float r[9] = { 1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),
                   2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                   2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y) };
    m4_identity(out);
    for (int c = 0; c < 3; c++)
        for (int k = 0; k < 3; k++) out[c * 4 + k] = r[c * 3 + k] * s[c];
    out[12] = t[0]; out[13] = t[1]; out[14] = t[2];
}

static int grow(void **p, uint32_t *cap, uint32_t need, size_t size)
{
    if (need <= *cap) return 1;
    uint32_t c = *cap ? *cap : 1024;
    while (c < need) c *= 2;
    void *g = realloc(*p, (size_t)c * size);
    if (!g) return 0;
    *p = g; *cap = c;
    return 1;
}

/* per-triangle tangents accumulated at the vertices (normal-mapped primitives exported without TANGENT) */
static void generate_tangents(R2Vertex *v, uint32_t nv, const uint32_t *idx, uint32_t ni, uint32_t base)
{
    float *acc = calloc((size_t)nv * 6, sizeof(float));
    if (!acc) return;
    for (uint32_t i = 0; i + 2 < ni; i += 3) {
        uint32_t ia = idx[i] - base, ib = idx[i + 1] - base, ic = idx[i + 2] - base;
        if (ia >= nv || ib >= nv || ic >= nv) continue;
        const R2Vertex *a = &v[ia], *b = &v[ib], *c = &v[ic];
        const uint32_t corner[3] = { ia, ib, ic };
        float e1[3] = { b->position[0] - a->position[0], b->position[1] - a->position[1], b->position[2] - a->position[2] };
        float e2[3] = { c->position[0] - a->position[0], c->position[1] - a->position[1], c->position[2] - a->position[2] };
        float du1 = b->uv0[0] - a->uv0[0], dv1 = b->uv0[1] - a->uv0[1], du2 = c->uv0[0] - a->uv0[0], dv2 = c->uv0[1] - a->uv0[1];
        float det = du1 * dv2 - du2 * dv1;
        if (fabsf(det) < 1e-12f) continue;
        float r = 1.0f / det;
        float t[3], bt[3];
        for (int k = 0; k < 3; k++) { t[k] = (e1[k] * dv2 - e2[k] * dv1) * r; bt[k] = (e2[k] * du1 - e1[k] * du2) * r; }
        for (int j = 0; j < 3; j++)
            for (int k = 0; k < 3; k++) { acc[(size_t)corner[j] * 6 + k] += t[k]; acc[(size_t)corner[j] * 6 + 3 + k] += bt[k]; }
    }
    for (uint32_t i = 0; i < nv; i++) {
        float *t = acc + (size_t)i * 6, *n = v[i].normal;
        float d = v3_dot(n, t);
        float o[3] = { t[0] - n[0] * d, t[1] - n[1] * d, t[2] - n[2] * d };
        if (v3_length(o) < 1e-8f) {   /* any vector across the normal */
            float axis[3] = { fabsf(n[0]) < 0.9f ? 1.0f : 0.0f, fabsf(n[0]) < 0.9f ? 0.0f : 1.0f, 0 };
            v3_cross(axis, n, o);
        }
        v3_normalize(o);
        float c[3];
        v3_cross(n, o, c);
        memcpy(v[i].tangent, o, sizeof o);
        v[i].tangent[3] = v3_dot(c, t + 3) < 0 ? -1.0f : 1.0f;
    }
    free(acc);
}

static void add_primitive(Builder *b, const R2Json *prim, const float world[16])
{
    if (r2_json_int(r2_json_get(prim, "mode"), 4) != 4) return;   /* triangles only */
    const R2Json *attrs = r2_json_get(prim, "attributes");
    Accessor pos, nrm, tan, uv0, uv1, idx;
    if (!accessor(b->d, r2_json_int(r2_json_get(attrs, "POSITION"), -1), &pos)) return;
    int hasN = accessor(b->d, r2_json_int(r2_json_get(attrs, "NORMAL"), -1), &nrm);
    int hasT = accessor(b->d, r2_json_int(r2_json_get(attrs, "TANGENT"), -1), &tan);
    int hasUv0 = accessor(b->d, r2_json_int(r2_json_get(attrs, "TEXCOORD_0"), -1), &uv0);
    int hasUv1 = accessor(b->d, r2_json_int(r2_json_get(attrs, "TEXCOORD_1"), -1), &uv1);
    Accessor col;
    int material0 = r2_json_int(r2_json_get(prim, "material"), -1);
    /* COLOR_0 (the pack's car bodies: the game's shade per vertex, which the look multiplies the texel by): kept in the tangent of a
     * primitive that has none and no normal map (scene.wgsl reads it back, Material.flags.x bit 4) */
    int hasC = !hasT && material0 >= 0 && material0 < b->m->nmaterials && b->m->materials[material0].normalTexture < 0 &&
               accessor(b->d, r2_json_int(r2_json_get(attrs, "COLOR_0"), -1), &col);
    if (hasC) b->m->materials[material0].vertexColor = 1;
    int hasIdx = accessor(b->d, r2_json_int(r2_json_get(prim, "indices"), -1), &idx);
    R2Model *m = b->m;
    uint32_t base = m->nvertices, nv = (uint32_t)pos.count, ni = hasIdx ? (uint32_t)idx.count : nv;
    if (!grow((void **)&m->vertices, &b->vcap, base + nv, sizeof(R2Vertex)) ||
        !grow((void **)&m->indices, &b->icap, m->nindices + ni, sizeof(uint32_t))) { b->error = "out of memory"; return; }
    /* normals by the inverse transpose of the upper 3x3; a mirroring transform flips the winding */
    float inv[16], nmat[16];
    if (!m4_inverse(world, inv)) m4_identity(inv);
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) nmat[c * 4 + r] = inv[r * 4 + c];
    float det = world[0] * (world[5] * world[10] - world[9] * world[6]) - world[4] * (world[1] * world[10] - world[9] * world[2]) +
                world[8] * (world[1] * world[6] - world[5] * world[2]);
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
    for (uint32_t i = 0; i < nv; i++) {
        R2Vertex *v = &m->vertices[base + i];
        memset(v, 0, sizeof *v);
        float p[3] = { component(&pos, (int)i, 0), component(&pos, (int)i, 1), component(&pos, (int)i, 2) };
        m4_point(world, p, v->position);
        for (int k = 0; k < 3; k++) { lo[k] = fminf(lo[k], v->position[k]); hi[k] = fmaxf(hi[k], v->position[k]); }
        if (hasN) {
            float n[3] = { component(&nrm, (int)i, 0), component(&nrm, (int)i, 1), component(&nrm, (int)i, 2) };
            m4_vector(nmat, n, v->normal);
            v3_normalize(v->normal);
        }
        if (hasT) {
            float t[3] = { component(&tan, (int)i, 0), component(&tan, (int)i, 1), component(&tan, (int)i, 2) };
            m4_vector(world, t, v->tangent);
            v3_normalize(v->tangent);
            v->tangent[3] = (tan.components > 3 ? component(&tan, (int)i, 3) : 1.0f) * (det < 0 ? -1.0f : 1.0f);
        }
        if (hasC) for (int k = 0; k < 4; k++) v->tangent[k] = k < col.components ? component(&col, (int)i, k) : 1.0f;
        if (hasUv0) { v->uv0[0] = component(&uv0, (int)i, 0); v->uv0[1] = component(&uv0, (int)i, 1); }
        if (hasUv1) { v->uv1[0] = component(&uv1, (int)i, 0); v->uv1[1] = component(&uv1, (int)i, 1); }
    }
    uint32_t first = m->nindices;
    for (uint32_t i = 0; i < ni; i++) {
        uint32_t k = hasIdx ? index_at(&idx, (int)i) : i;
        m->indices[first + i] = base + (k < nv ? k : 0);
    }
    if (det < 0)
        for (uint32_t i = 0; i + 2 < ni; i += 3) { uint32_t t = m->indices[first + i + 1]; m->indices[first + i + 1] = m->indices[first + i + 2]; m->indices[first + i + 2] = t; }
    if (!hasN) {   /* flat normals from the triangles */
        for (uint32_t i = 0; i + 2 < ni; i += 3) {
            R2Vertex *a = &m->vertices[m->indices[first + i]], *c1 = &m->vertices[m->indices[first + i + 1]], *c2 = &m->vertices[m->indices[first + i + 2]];
            float e1[3] = { c1->position[0] - a->position[0], c1->position[1] - a->position[1], c1->position[2] - a->position[2] };
            float e2[3] = { c2->position[0] - a->position[0], c2->position[1] - a->position[1], c2->position[2] - a->position[2] };
            float n[3];
            v3_cross(e1, e2, n);
            v3_normalize(n);
            memcpy(a->normal, n, sizeof n); memcpy(c1->normal, n, sizeof n); memcpy(c2->normal, n, sizeof n);
        }
    }
    int material = r2_json_int(r2_json_get(prim, "material"), -1);
    if (!hasT && material >= 0 && material < m->nmaterials && m->materials[material].normalTexture >= 0)
        generate_tangents(m->vertices + base, nv, m->indices + first, ni, base);
    m->nvertices = base + nv;
    m->nindices = first + ni;
    if (m->nprimitives >= b->pcap) {
        int c = b->pcap ? b->pcap * 2 : 64;
        R2Primitive *g = realloc(m->primitives, sizeof(R2Primitive) * (size_t)c);
        if (!g) { b->error = "out of memory"; return; }
        m->primitives = g; b->pcap = c;
    }
    R2Primitive *p = &m->primitives[m->nprimitives++];
    p->firstIndex = first; p->indexCount = ni;
    p->material = material;
    memcpy(p->lo, lo, sizeof lo); memcpy(p->hi, hi, sizeof hi);
    for (int k = 0; k < 3; k++) { m->lo[k] = fminf(m->lo[k], lo[k]); m->hi[k] = fmaxf(m->hi[k], hi[k]); }
}

static void add_light(Builder *b, int def, const float world[16])
{
    if (def < 0 || def >= b->nlightDefs) return;
    R2Model *m = b->m;
    if (m->nlights >= b->lcap) {
        int c = b->lcap ? b->lcap * 2 : 64;
        R2Light *g = realloc(m->lights, sizeof(R2Light) * (size_t)c);
        if (!g) return;
        m->lights = g; b->lcap = c;
    }
    R2Light *l = &m->lights[m->nlights++];
    *l = b->lightDefs[def];
    float o[3] = { 0, 0, 0 }, dir[3] = { 0, 0, -1 };   /* a glTF light points down its node's -z */
    m4_point(world, o, l->position);
    m4_vector(world, dir, l->direction);
    v3_normalize(l->direction);
}

static void visit(Builder *b, int index, const float parent[16], int depth)
{
    const R2Json *node = r2_json_at(r2_json_get(b->d->json, "nodes"), index);
    if (!node || depth > 64 || b->error) return;
    float local[16], world[16];
    node_matrix(node, local);
    m4_mul(parent, local, world);
    const R2Json *mesh = r2_json_at(r2_json_get(b->d->json, "meshes"), r2_json_int(r2_json_get(node, "mesh"), -1));
    const R2Json *prims = r2_json_get(mesh, "primitives");
    for (int i = 0; prims && i < prims->n; i++) add_primitive(b, &prims->kids[i], world);
    const R2Json *light = r2_json_get(r2_json_get(r2_json_get(node, "extensions"), "KHR_lights_punctual"), "light");
    if (light) add_light(b, r2_json_int(light, -1), world);
    const R2Json *children = r2_json_get(node, "children");
    for (int i = 0; children && i < children->n; i++) visit(b, r2_json_int(&children->kids[i], -1), world, depth + 1);
}

int r2_gltf_build(R2GltfDoc *d, R2Model *out, const char **error)
{
    memset(out, 0, sizeof *out);
    for (int i = 0; i < d->nbuffers; i++)
        if (!d->buffers[i]) { *error = "a buffer is missing"; r2_gltf_free_doc(d); return -1; }
    const R2Json *j = d->json;
    out->lo[0] = out->lo[1] = out->lo[2] = 1e30f;
    out->hi[0] = out->hi[1] = out->hi[2] = -1e30f;
    /* materials */
    const R2Json *mats = r2_json_get(j, "materials");
    out->nmaterials = mats ? mats->n : 0;
    out->materials = calloc((size_t)(out->nmaterials + 1), sizeof(R2Material));
    for (int i = 0; out->materials && i < out->nmaterials; i++) read_material(&mats->kids[i], &out->materials[i]);
    /* images (embedded ones copied out of their buffer) and textures */
    const R2Json *imgs = r2_json_get(j, "images");
    out->nimages = imgs ? imgs->n : 0;
    out->images = calloc((size_t)(out->nimages + 1), sizeof(R2Image));
    for (int i = 0; out->images && i < out->nimages; i++) {
        const R2Json *im = &imgs->kids[i];
        R2Image *o = &out->images[i];
        const char *uri = r2_json_string(r2_json_get(im, "uri")), *mime = r2_json_string(r2_json_get(im, "mimeType"));
        if (mime) snprintf(o->mime, sizeof o->mime, "%s", mime);
        if (uri) { snprintf(o->uri, sizeof o->uri, "%s", uri); continue; }
        const R2Json *bv = r2_json_at(r2_json_get(j, "bufferViews"), r2_json_int(r2_json_get(im, "bufferView"), -1));
        int buf = r2_json_int(r2_json_get(bv, "buffer"), -1);
        size_t off = (size_t)r2_json_number(r2_json_get(bv, "byteOffset"), 0), len = (size_t)r2_json_number(r2_json_get(bv, "byteLength"), 0);
        if (buf >= 0 && buf < d->nbuffers && off + len <= d->bufferLength[buf]) {
            uint8_t *copy = malloc(len ? len : 1);
            if (copy) { memcpy(copy, d->buffers[buf] + off, len); o->bytes = copy; o->length = len; }
        }
    }
    /* the paint maps (extras.rhle_paint, a path beside the model): images of their own after the model's */
    for (int i = 0; out->images && i < out->nmaterials; i++) {
        const char *paint = r2_json_string(r2_json_get(r2_json_get(&mats->kids[i], "extras"), "rhle_paint"));
        if (!paint) continue;
        R2Image *g = realloc(out->images, sizeof(R2Image) * (size_t)(out->nimages + 2));
        if (!g) break;
        out->images = g;
        memset(&out->images[out->nimages], 0, sizeof(R2Image));
        snprintf(out->images[out->nimages].uri, sizeof out->images[out->nimages].uri, "%s", paint);
        out->materials[i].paintImage = out->nimages++;
    }
    const R2Json *texs = r2_json_get(j, "textures"), *samplers = r2_json_get(j, "samplers");
    out->ntextures = texs ? texs->n : 0;
    out->textures = calloc((size_t)(out->ntextures + 1), sizeof(R2Texture));
    for (int i = 0; out->textures && i < out->ntextures; i++) {
        const R2Json *t = &texs->kids[i];
        out->textures[i].image = r2_json_int(r2_json_get(t, "source"), -1);
        const R2Json *s = r2_json_at(samplers, r2_json_int(r2_json_get(t, "sampler"), -1));
        out->textures[i].clampU = r2_json_int(r2_json_get(s, "wrapS"), 10497) == 33071;
        out->textures[i].clampV = r2_json_int(r2_json_get(s, "wrapT"), 10497) == 33071;
    }
    /* lights (definitions; placed by their nodes) */
    const R2Json *ldefs = r2_json_get(r2_json_get(r2_json_get(j, "extensions"), "KHR_lights_punctual"), "lights");
    int nlights = ldefs ? ldefs->n : 0;
    R2Light *defs = calloc((size_t)(nlights + 1), sizeof(R2Light));
    for (int i = 0; defs && i < nlights; i++) read_light(&ldefs->kids[i], &defs[i]);
    Builder b = { d, out, 0, 0, 0, 0, NULL, defs, defs ? nlights : 0 };
    if (!out->materials || !out->images || !out->textures) b.error = "out of memory";
    /* the default scene's node trees */
    const R2Json *scene = r2_json_at(r2_json_get(j, "scenes"), r2_json_int(r2_json_get(j, "scene"), 0));
    const R2Json *roots = r2_json_get(scene, "nodes");
    float identity[16];
    m4_identity(identity);
    for (int i = 0; roots && i < roots->n && !b.error; i++) visit(&b, r2_json_int(&roots->kids[i], -1), identity, 0);
    free(defs);
    r2_gltf_free_doc(d);
    if (b.error) { *error = b.error; r2_model_free(out); return -1; }
    return 0;
}
