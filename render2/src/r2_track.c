/* render2/src/r2_track.c — the game's own track through render2 (the host sends it each frame: Rush2049-Win/src/hle_render2.c): its
 * triangles in world space with their texture's uv, the game's baked vertex shade and the tile's wrap modes, in batches of one texture
 * and kind (opaque, cut-out, decal). Drawn two-sided with the scene's pipelines (shading R2_SHADING_TRACK, scene.wgsl): the texel times
 * the shade is the surface's colour and, scaled by the setting track_light, its own light (the game baked its lighting into the
 * shade; render2's lights, fog, reflections and tone map add to it as to the rebuilt stretch). */
#include "r2_internal.h"
#include "r2_math.h"

#include <stdlib.h>
#include <string.h>

typedef struct { float baseColor[4]; float emissive[4]; float params[4]; uint32_t flags[4]; } TrackUniforms;   /* = scene.wgsl Material */

static void write_uniforms(R2Renderer *r)
{
    for (int k = 0; k < 6; k++) {
        TrackUniforms u;
        memset(&u, 0, sizeof u);
        for (int c = 0; c < 4; c++) u.baseColor[c] = 1;
        for (int c = 0; c < 3; c++) u.emissive[c] = r->trackLight;
        u.emissive[3] = 0.5f;                          /* the cut-out's alpha threshold */
        u.params[0] = r->roadWet; u.params[1] = 0.9f;   /* params.x: the road's wetness, params.w: the emissive textures' glow (scene.wgsl) */
        u.params[2] = 1; u.params[3] = r->trackGlow;
        u.flags[0] = k < 4 ? (uint32_t)k : 8u;         /* bit 0 cut out, bit 1 decal; 4, 5 blended: the texel's alpha out (bit 3) */
        u.flags[3] = R2_SHADING_TRACK;
        wgpuQueueWriteBuffer(r->queue, r->trackUniforms[k], 0, &u, sizeof u);
    }
}

void r2_track_init(R2Renderer *r)
{
    for (int k = 0; k < 6; k++) r->trackUniforms[k] = r2_buffer(r->device, "track material", sizeof(TrackUniforms), WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    write_uniforms(r);
}

static WGPUBindGroup texture_group(R2Renderer *r, WGPUTextureView view, int kind)
{
    R2Bind b[7] = {
        R2_BUF(0, r->trackUniforms[kind]), R2_TEX(1, view), R2_TEX(2, r->white.view), R2_TEX(3, r->flatNormal.view),
        R2_TEX(4, r->white.view), R2_TEX(5, r->white.view), R2_TEX(6, r->black.view),
    };
    return r2_bind_group(r->device, r->materialLayout, b, 7);
}

int render2_track_texture(R2Renderer *r, const uint8_t *rgba, int w, int h)
{
    if (r->ntrackTextures >= R2_MAX_TRACK_TEXTURES || w <= 0 || h <= 0 || w > 4096 || h > 4096) return -1;
    R2TrackTexture *t = &r->trackTextures[r->ntrackTextures];
    int mips = r2_mip_count(w, h);
    t->tex = r2_texture(r->device, "track texture", w, h, 1, mips, WGPUTextureFormat_RGBA8UnormSrgb,
                        WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_RenderAttachment,
                        WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = t->tex.texture;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = (uint32_t)w * 4;
    layout.rowsPerImage = (uint32_t)h;
    WGPUExtent3D size = { (uint32_t)w, (uint32_t)h, 1 };
    wgpuQueueWriteTexture(r->queue, &dst, rgba, (size_t)w * h * 4, &layout, &size);
    if (mips > 1) {
        WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(r->device, NULL);
        r2_generate_mips(r, enc, t->tex.texture, t->tex.format, w, h, mips, 0);
        WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
        wgpuQueueSubmit(r->queue, 1, &cb);
        wgpuCommandBufferRelease(cb);
        wgpuCommandEncoderRelease(enc);
    }
    for (int k = 0; k < 6; k++) t->groups[k] = texture_group(r, t->tex.view, k);
    return r->ntrackTextures++;
}

void render2_track_lights(R2Renderer *r, const float *records, int count)
{
    if (count > R2_MAX_TRACK_LIGHTS) count = R2_MAX_TRACK_LIGHTS;
    r->ntrackLights = count > 0 ? count : 0;
    if (r->ntrackLights) memcpy(r->trackLightRecords, records, sizeof(float) * 6 * (size_t)r->ntrackLights);
}

void render2_track(R2Renderer *r, const float *verts, int nverts, const int32_t *batches, int nbatches)
{
    if (!r->trackUntextured[0]) for (int k = 0; k < 6; k++) r->trackUntextured[k] = texture_group(r, r->white.view, k);
    write_uniforms(r);
    if (nverts < 0) nverts = 0;
    if (nbatches > R2_MAX_TRACK_BATCHES) nbatches = R2_MAX_TRACK_BATCHES;
    if (nverts > r->trackVertexCap) {
        if (r->trackVertices) wgpuBufferRelease(r->trackVertices);
        free(r->trackCpu);
        r->trackVertexCap = nverts + nverts / 2 + 1024;
        r->trackVertices = r2_buffer(r->device, "track vertices", sizeof(R2Vertex) * (uint64_t)r->trackVertexCap, WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
        r->trackCpu = malloc(sizeof(R2Vertex) * (size_t)r->trackVertexCap);
        if (!r->trackCpu) { r->trackVertexCap = 0; r->ntrackBatches = 0; return; }
    }
    R2Vertex *out = r->trackCpu;
    for (int t = 0; t + 2 < nverts; t += 3) {
        const float *a = verts + (size_t)t * 10, *b = a + 10, *c = a + 20;
        float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] }, n[3];
        v3_cross(e1, e2, n);
        float l = v3_length(n);
        if (l > 1e-12f) for (int k = 0; k < 3; k++) n[k] /= l; else { n[0] = 0; n[1] = 1; n[2] = 0; }
        for (int v = 0; v < 3; v++) {
            const float *q = verts + (size_t)(t + v) * 10;
            R2Vertex *o = &out[t + v];
            memcpy(o->position, q, 12);
            memcpy(o->normal, n, 12);
            memcpy(o->tangent, q + 5, 16);   /* the shade (scene.wgsl reads it back for R2_SHADING_TRACK) */
            o->uv0[0] = q[3]; o->uv0[1] = q[4];
            uint32_t packed = (uint32_t)(q[9] + 0.5f);
            o->uv1[0] = (float)(packed & 15u); o->uv1[1] = (float)(packed >> 4);   /* the tile's wrap flags; the surface class (scene.wgsl) */
        }
    }
    if (nverts) wgpuQueueWriteBuffer(r->queue, r->trackVertices, 0, out, sizeof(R2Vertex) * (size_t)nverts);
    r->ntrackBatches = 0;
    for (int i = 0; i < nbatches; i++) {
        const int32_t *q = batches + i * 4;
        if (q[0] < 0 || q[1] <= 0 || q[0] + q[1] > nverts) continue;
        R2TrackBatch *b = &r->trackBatches[r->ntrackBatches++];
        b->first = (uint32_t)q[0]; b->count = (uint32_t)q[1]; b->texture = q[2];
        b->kind = (q[3] & 16) ? 5 : (q[3] & 32) ? 4 : (q[3] & 3);   /* 16 additive, 32 soft alpha: drawn blended */
        b->surface = !(q[3] & 64);                                  /* 64: a game effect (sparks, smoke, a coin), never a wheel's ground */
        for (int k = 0; k < 3; k++) { b->lo[k] = 1e30f; b->hi[k] = -1e30f; }
        for (int v = q[0]; v < q[0] + q[1]; v++)
            for (int k = 0; k < 3; k++) { b->lo[k] = fminf(b->lo[k], out[v].position[k]); b->hi[k] = fmaxf(b->hi[k], out[v].position[k]); }
    }
    r->trackVertexCount = nverts;
}

static int outside_box(const float m[16], const float lo[3], const float hi[3])
{
    int out[6] = { 0, 0, 0, 0, 0, 0 };
    for (int k = 0; k < 8; k++) {
        float p[4] = { k & 1 ? hi[0] : lo[0], k & 2 ? hi[1] : lo[1], k & 4 ? hi[2] : lo[2], 1 }, c[4];
        m4_vec4(m, p, c);
        out[0] += c[0] < -c[3]; out[1] += c[0] > c[3]; out[2] += c[1] < -c[3]; out[3] += c[1] > c[3]; out[4] += c[3] <= 0 && c[2] < 0;
    }
    for (int k = 0; k < 5; k++) if (out[k] == 8) return 1;
    return 0;
}

void r2_track_draw(R2Renderer *r, WGPURenderPassEncoder pass, const float *cull, int pipelineSet)
{
    if (!r->ntrackBatches || !r->trackVertices || pipelineSet == 3) return;
    wgpuRenderPassEncoderSetVertexBuffer(pass, 0, r->trackVertices, 0, WGPU_WHOLE_SIZE);
    int bound = -1;
    for (int i = 0; i < r->ntrackBatches; i++) {
        const R2TrackBatch *b = &r->trackBatches[i];
        if (b->kind >= 4) continue;   /* blended: r2_track_draw_blended */
        if (cull && outside_box(cull, b->lo, b->hi)) continue;
        int decal = (b->kind & 2) != 0;
        if (pipelineSet == 0 && decal) continue;   /* decals cast no shadow */
        int k = 1 + 2 * decal;   /* two-sided */
        WGPURenderPipeline pl = pipelineSet == 0 ? r->shadowPipeline[1] : pipelineSet == 1 ? r->prepassPipeline[k] : r->forwardPipeline[k];
        int key = pipelineSet * 4 + k;
        if (bound != key) { wgpuRenderPassEncoderSetPipeline(pass, pl); bound = key; }
        WGPUBindGroup g = b->texture >= 0 && b->texture < r->ntrackTextures ? r->trackTextures[b->texture].groups[b->kind] : r->trackUntextured[b->kind];
        wgpuRenderPassEncoderSetBindGroup(pass, 1, g, 0, NULL);
        wgpuRenderPassEncoderDraw(pass, b->count, 1, b->first, 0);
    }
}

void r2_track_draw_blended(R2Renderer *r, WGPURenderPassEncoder pass, const float *cull)
{
    if (!r->ntrackBatches || !r->trackVertices) return;
    wgpuRenderPassEncoderSetVertexBuffer(pass, 0, r->trackVertices, 0, WGPU_WHOLE_SIZE);
    int bound = -1;
    for (int i = 0; i < r->ntrackBatches; i++) {   /* in the game's order: its glows and smoke as it laid them */
        const R2TrackBatch *b = &r->trackBatches[i];
        if (b->kind < 4 || (cull && outside_box(cull, b->lo, b->hi))) continue;
        if (bound != b->kind) { wgpuRenderPassEncoderSetPipeline(pass, b->kind == 5 ? r->addPipeline : r->blendPipeline[1]); bound = b->kind; }
        WGPUBindGroup g = b->texture >= 0 && b->texture < r->ntrackTextures ? r->trackTextures[b->texture].groups[b->kind] : r->trackUntextured[b->kind];
        wgpuRenderPassEncoderSetBindGroup(pass, 1, g, 0, NULL);
        wgpuRenderPassEncoderDraw(pass, b->count, 1, b->first, 0);
    }
}
