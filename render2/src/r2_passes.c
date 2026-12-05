/* render2/src/r2_passes.c — the frame: its uniforms, the moon's shadow cascades, the frame graph's targets and passes, and each
 * pass's encoding (render2.h lists the order) */
#include "r2_internal.h"
#include "r2_math.h"

#include <stdlib.h>
#include <string.h>

static WGPUStringView sv(const char *s) { return (WGPUStringView){ s, s ? strlen(s) : 0 }; }

typedef struct {
    float view[16], proj[16], viewProj[16], invViewProj[16], prevViewProj[16], invProj[16], invView[16], unjitteredViewProj[16];
    float cascade[R2_CASCADES][16];
    float cascadeSplits[4], eye[4], screen[4], jitter[4], moonDirection[4], moonIrradiance[4];
    uint32_t clusterGrid[4];
    float clusterDepth[4], fog[4], fogBox[4], fogAlbedo[4], skyAmbient[4], settings[4], settings2[4], probeInfo[4];
    float probes[R2_MAX_PROBES][4];
    float cars[4];
    float contactInfo[4];
    float contacts[2 * R2_CONTACT_SHADOWS][4];
} FrameUniforms;   /* = common.wgsl Frame */

typedef struct { float model[16], prevModel[16], paint[3][4], lights[4]; } ObjectUniforms;   /* = scene.wgsl Object */

static const float CLUSTER_NEAR = 0.5f, CLUSTER_FAR = 1000.0f;
static const float FOG_NEAR = 0.5f, FOG_FAR = 800.0f;

void r2_write_frame_uniforms(R2Renderer *r, const float view[16], const float proj[16], const float unjittered[16], int capture, int width, int height)
{
    FrameUniforms u;
    memset(&u, 0, sizeof u);
    memcpy(u.view, view, sizeof u.view);
    memcpy(u.proj, proj, sizeof u.proj);
    m4_mul(proj, view, u.viewProj);
    m4_inverse(u.viewProj, u.invViewProj);
    m4_inverse(proj, u.invProj);
    m4_inverse(view, u.invView);
    m4_mul(unjittered, view, u.unjitteredViewProj);
    if (capture || !r->historyValid) memcpy(u.prevViewProj, u.unjitteredViewProj, sizeof u.prevViewProj);
    else memcpy(u.prevViewProj, r->prevViewProj, sizeof u.prevViewProj);
    memcpy(u.cascade, r->cascades, sizeof u.cascade);
    memcpy(u.cascadeSplits, r->cascadeSplits, sizeof u.cascadeSplits);
    if (capture) u.cascadeSplits[3] = 0;
    u.eye[0] = u.invView[12]; u.eye[1] = u.invView[13]; u.eye[2] = u.invView[14]; u.eye[3] = proj[14];
    u.screen[0] = (float)width; u.screen[1] = (float)height; u.screen[2] = 1.0f / (float)width; u.screen[3] = 1.0f / (float)height;
    u.jitter[0] = r->jitter[0]; u.jitter[1] = r->jitter[1]; u.jitter[2] = r->prevJitter[0]; u.jitter[3] = r->prevJitter[1];
    memcpy(u.moonDirection, r->moonDirection, 3 * sizeof(float));
    u.moonDirection[3] = r->hasMoon && r->moonScale > 0 ? 1.0f : 0.0f;
    for (int k = 0; k < 3; k++) u.moonIrradiance[k] = r->moonIrradiance[k] * r->moonScale;
    u.clusterGrid[0] = R2_CLUSTER_X; u.clusterGrid[1] = R2_CLUSTER_Y; u.clusterGrid[2] = R2_CLUSTER_Z; u.clusterGrid[3] = (uint32_t)r->nlights;
    float lr = logf(CLUSTER_FAR / CLUSTER_NEAR);
    u.clusterDepth[0] = CLUSTER_NEAR; u.clusterDepth[1] = CLUSTER_FAR;
    u.clusterDepth[2] = (float)R2_CLUSTER_Z / lr; u.clusterDepth[3] = -(float)R2_CLUSTER_Z * logf(CLUSTER_NEAR) / lr;
    memcpy(u.fog, r->fog, sizeof u.fog);
    memcpy(u.fogBox, r->fogBox, sizeof u.fogBox);
    u.fogBox[3] = r->fogBox[3] * r->fogDensity;
    memcpy(u.fogAlbedo, r->fogAlbedo, sizeof u.fogAlbedo);
    u.fogAlbedo[3] = r->fogSkyShare;
    for (int k = 0; k < 3; k++) u.skyAmbient[k] = r->skyMean[k] * r->skyScale;
    u.skyAmbient[3] = r->skyScale;
    u.settings[0] = exp2f(r->exposureEv); u.settings[1] = r->hasLightmap ? r->giScale : 0.0f; u.settings[2] = r->emissiveScale;
    u.settings[3] = (float)r->debugView;
    u.settings2[0] = (float)r->time; u.settings2[1] = (float)(r->frameIndex % 1024); u.settings2[2] = capture ? 1.0f : 0.0f; u.settings2[3] = r->wetness;
    u.probeInfo[0] = r->probesCaptured ? (float)r->nprobes : 0.0f; u.probeInfo[1] = r->specularIntensity; u.probeInfo[2] = r->probeDiffuse;
    u.probeInfo[3] = r->lightRadius;
    memcpy(u.probes, r->probePos, sizeof u.probes);
    u.cars[0] = r->carFill; u.cars[1] = (float)R2_OBJECT_CARDS; u.cars[2] = r->streetFill;
    if (!capture && r->contactShadow > 0) r2_contact_shadows(r, u.contactInfo, u.contacts, 2 * R2_CONTACT_SHADOWS);
    wgpuQueueWriteBuffer(r->queue, r->frameUniforms, 0, &u, sizeof u);
}

/* ---------------------------------------------------------------- the moon's cascades */

void r2_shadow_cascades(R2Renderer *r)
{
    const float nearZ = 0.5f, farZ = 220.0f, lambda = 0.75f;
    float splits[R2_CASCADES + 1];
    splits[0] = nearZ;
    for (int i = 1; i <= R2_CASCADES; i++) {
        float t = (float)i / R2_CASCADES;
        splits[i] = lambda * nearZ * powf(farZ / nearZ, t) + (1 - lambda) * (nearZ + (farZ - nearZ) * t);
    }
    for (int i = 0; i < R2_CASCADES; i++) r->cascadeSplits[i] = splits[i + 1];
    r->cascadeSplits[3] = R2_CASCADES;
    float aspect = (float)r->out.width / (float)(r->out.height > 0 ? r->out.height : 1);
    float ty = tanf(r->camera.fovY * 0.5f), tx = ty * aspect;
    const float *iv = r->invView;
    float right[3] = { iv[0], iv[1], iv[2] }, up[3] = { iv[4], iv[5], iv[6] }, back[3] = { iv[8], iv[9], iv[10] }, eye[3] = { iv[12], iv[13], iv[14] };
    float L[3] = { r->moonDirection[0], r->moonDirection[1], r->moonDirection[2] };
    for (int c = 0; c < R2_CASCADES; c++) {
        float centre[3] = { 0, 0, 0 }, corners[8][3];
        for (int k = 0; k < 8; k++) {
            float d = k & 4 ? splits[c + 1] : splits[c];
            float sx = (k & 1 ? 1.0f : -1.0f) * tx * d, sy = (k & 2 ? 1.0f : -1.0f) * ty * d;
            for (int a = 0; a < 3; a++) { corners[k][a] = eye[a] + right[a] * sx + up[a] * sy - back[a] * d; centre[a] += corners[k][a] / 8; }
        }
        float radius = 0;
        for (int k = 0; k < 8; k++) {
            float dx = corners[k][0] - centre[0], dy = corners[k][1] - centre[1], dz = corners[k][2] - centre[2];
            radius = fmaxf(radius, sqrtf(dx * dx + dy * dy + dz * dz));
        }
        radius = ceilf(radius);
        /* snap the centre to whole shadow texels in the light's view: the cascade does not shimmer as the camera moves */
        float lightEye[3], hint[3] = { 0, 1, 0 }, view[16], proj[16];
        if (fabsf(L[1]) > 0.99f) { hint[0] = 0; hint[1] = 0; hint[2] = 1; }
        float back2 = radius + 400.0f;
        float neg[3] = { -L[0], -L[1], -L[2] };
        for (int a = 0; a < 3; a++) lightEye[a] = centre[a] + L[a] * back2;
        m4_look(lightEye, neg, hint, view);
        float texel = 2 * radius / R2_SHADOW_SIZE, lc[3];
        m4_point(view, centre, lc);
        float sx = floorf(lc[0] / texel) * texel - lc[0], sy = floorf(lc[1] / texel) * texel - lc[1];
        view[12] += sx; view[13] += sy;
        m4_ortho(-radius, radius, -radius, radius, 0.0f, back2 + radius + 200.0f, proj);
        m4_mul(proj, view, r->cascades[c]);
    }
}

/* ---------------------------------------------------------------- the graph */

/* a pass that encodes several GPU passes: the graph's timestamps on its first and last (the others write the query set's spare
 * last two slots, never resolved; a pass between them writes none) */
static WGPUPassTimestampWrites ts_for(const R2PassContext *c, int first, int last)
{
    WGPUPassTimestampWrites t = *c->timestamps;
    if (!first) t.beginningOfPassWriteIndex = 2 * R2_MAX_PASSES - 2;
    if (!last) t.endOfPassWriteIndex = 2 * R2_MAX_PASSES - 1;
    return t;
}

static WGPUComputePassEncoder begin_compute(const R2PassContext *c, const char *label)
{
    WGPUComputePassDescriptor d = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    d.label = sv(label);
    d.timestampWrites = c->timestamps;
    return wgpuCommandEncoderBeginComputePass(c->encoder, &d);
}

static void end_compute(WGPUComputePassEncoder p)
{
    wgpuComputePassEncoderEnd(p);
    wgpuComputePassEncoderRelease(p);
}

static uint32_t groups(int n, int size) { return (uint32_t)((n + size - 1) / size); }

static void draw_scene(R2Renderer *r, WGPURenderPassEncoder pass, const float *cull, int pipelineSet)
{
    r2_draw_model(r, pass, &r->world, 0, cull, pipelineSet);
    r2_track_draw(r, pass, cull, pipelineSet);   /* the game's own track around the stretch */
    for (int i = 0; i < r->ncars; i++) {
        int m = r->carState[i].model;
        if (m < 0 || m >= r->ncarModels || !r->cars[m].ready) continue;
        r2_draw_model(r, pass, &r->cars[m], (uint32_t)(1 + i), cull, pipelineSet);
    }
    for (int i = 0; i < r->nparts; i++) {   /* the host's meshes: the wheels */
        int m = r->partState[i].mesh;
        if (m < 0 || m >= r->nmeshes || !r->meshes[m].ready) continue;
        r2_draw_model(r, pass, &r->meshes[m], (uint32_t)(R2_OBJECT_PARTS + i), cull, pipelineSet);
    }
    if (pipelineSet != 0)   /* the light cards cast no shadow */
        for (int i = 0; i < r->ncards; i++) r2_draw_model(r, pass, &r->cardModel, (uint32_t)(R2_OBJECT_CARDS + i), cull, pipelineSet);
    if (pipelineSet == 2)   /* then the blended parts (the cars' sheen shells), over everything opaque */
        for (int i = 0; i < r->nparts; i++) {
            int m = r->partState[i].mesh;
            if (m < 0 || m >= r->nmeshes || !r->meshes[m].ready) continue;
            r2_draw_model(r, pass, &r->meshes[m], (uint32_t)(R2_OBJECT_PARTS + i), cull, 4);
        }
}

static void pass_shadow(R2Renderer *r, const R2PassContext *c)
{
    for (int k = 0; k < R2_CASCADES; k++) {
        WGPURenderPassDepthStencilAttachment da = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        da.view = r->shadowLayers[k];
        da.depthLoadOp = WGPULoadOp_Clear;
        da.depthStoreOp = WGPUStoreOp_Store;
        da.depthClearValue = 1.0f;
        WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rp.label = sv("shadow");
        rp.depthStencilAttachment = &da;
        WGPUPassTimestampWrites ts;
        if (c->timestamps && (k == 0 || k == R2_CASCADES - 1)) { ts = ts_for(c, k == 0, k == R2_CASCADES - 1); rp.timestampWrites = &ts; }
        WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(c->encoder, &rp);
        wgpuRenderPassEncoderSetBindGroup(pass, 0, r->frameGroupShadow, 0, NULL);
        uint32_t offset = (uint32_t)(k * 256);
        wgpuRenderPassEncoderSetBindGroup(pass, 2, r->shadowPassGroup, 1, &offset);
        if (r->hasMoon) draw_scene(r, pass, r->cascades[k], 0);
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
    }
}

static WGPURenderPassColorAttachment color_attachment(WGPUTextureView v, WGPULoadOp load)
{
    WGPURenderPassColorAttachment a = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    a.view = v;
    a.loadOp = load;
    a.storeOp = WGPUStoreOp_Store;
    a.clearValue = (WGPUColor){ 0, 0, 0, 0 };
    return a;
}

static void pass_prepass(R2Renderer *r, const R2PassContext *c)
{
    WGPURenderPassColorAttachment ca[2] = { color_attachment(R2_RES(r, r->resNormal)->view, WGPULoadOp_Clear),
                                           color_attachment(R2_RES(r, r->resMotion)->view, WGPULoadOp_Clear) };
    WGPURenderPassDepthStencilAttachment da = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    da.view = R2_RES(r, r->resDepth)->view;
    da.depthLoadOp = WGPULoadOp_Clear;
    da.depthStoreOp = WGPUStoreOp_Store;
    da.depthClearValue = 0.0f;   /* reversed z: 0 is infinitely far */
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.label = sv("prepass");
    rp.colorAttachmentCount = 2;
    rp.colorAttachments = ca;
    rp.depthStencilAttachment = &da;
    rp.timestampWrites = c->timestamps;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(c->encoder, &rp);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, r->frameGroup, 0, NULL);
    draw_scene(r, pass, r->viewProj, 1);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
}

static void pass_clusters(R2Renderer *r, const R2PassContext *c)
{
    WGPUComputePassEncoder p = begin_compute(c, "clusters");
    r2_compute(p, r->clusterPipeline, r->passGroups[r->passClusters][0], groups(R2_CLUSTER_X * R2_CLUSTER_Y * R2_CLUSTER_Z, 64), 1, 1);
    end_compute(p);
}

static void pass_ao(R2Renderer *r, const R2PassContext *c)
{
    const R2Texture2 *ao = R2_RES(r, r->resAo);
    WGPUComputePassEncoder p = begin_compute(c, "ambient occlusion");
    r2_compute(p, r->aoPipeline, r->passGroups[r->passAo][0], groups(ao->width, 8), groups(ao->height, 8), 1);
    end_compute(p);
}

static void pass_forward(R2Renderer *r, const R2PassContext *c)
{
    WGPURenderPassColorAttachment ca[2] = { color_attachment(R2_RES(r, r->resHdr)->view, WGPULoadOp_Clear),
                                           color_attachment(R2_RES(r, r->resSpecular)->view, WGPULoadOp_Clear) };
    WGPURenderPassDepthStencilAttachment da = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    da.view = R2_RES(r, r->resDepth)->view;
    da.depthLoadOp = WGPULoadOp_Undefined;
    da.depthStoreOp = WGPUStoreOp_Undefined;
    da.depthReadOnly = 1;
    da.depthClearValue = 0.0f;
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.label = sv("forward");
    rp.colorAttachmentCount = 2;
    rp.colorAttachments = ca;
    rp.depthStencilAttachment = &da;
    rp.timestampWrites = c->timestamps;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(c->encoder, &rp);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, r->frameGroup, 0, NULL);
    draw_scene(r, pass, r->viewProj, 2);
    r2_track_draw_blended(r, pass, r->viewProj);   /* the game's glows and smoke, over everything opaque */
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
}

static void pass_fog(R2Renderer *r, const R2PassContext *c)
{
    WGPUComputePassEncoder p = begin_compute(c, "fog");
    r2_compute(p, r->froxelInjectPipeline, r->passGroups[r->passFog][0], groups(R2_FROXEL_X, 8), groups(R2_FROXEL_Y, 8), R2_FROXEL_Z);
    r2_compute(p, r->froxelIntegratePipeline, r->passGroups[r->passFog][1], groups(R2_FROXEL_X, 8), groups(R2_FROXEL_Y, 8), 1);
    end_compute(p);
}

static void pass_reflect(R2Renderer *r, const R2PassContext *c)
{
    const R2Texture2 *t = R2_RES(r, r->resReflection);
    WGPUComputePassEncoder p = begin_compute(c, "reflections");
    r2_compute(p, r->reflectPipeline, r->passGroups[r->passReflect][0], groups(t->width, 8), groups(t->height, 8), 1);
    end_compute(p);
}

static void pass_reflect_resolve(R2Renderer *r, const R2PassContext *c)
{
    int parity = (int)(r->frameIndex & 1);
    const R2Texture2 *t = R2_RES(r, r->resReflHistory[parity]);
    WGPUComputePassEncoder p = begin_compute(c, "reflection resolve");
    r2_compute(p, r->reflResolvePipeline, r->passGroups[r->passReflResolve][parity], groups(t->width, 8), groups(t->height, 8), 1);
    end_compute(p);
}

static void pass_composite(R2Renderer *r, const R2PassContext *c)
{
    const R2Texture2 *t = R2_RES(r, r->resLit);
    WGPUComputePassEncoder p = begin_compute(c, "composite");
    r2_compute(p, r->compositePipeline, r->passGroups[r->passComposite][r->frameIndex & 1], groups(t->width, 8), groups(t->height, 8), 1);
    end_compute(p);
}

static void pass_taa(R2Renderer *r, const R2PassContext *c)
{
    int parity = (int)(r->frameIndex & 1);
    const R2Texture2 *t = R2_RES(r, r->resTaa[parity]);
    WGPUComputePassEncoder p = begin_compute(c, "taa");
    r2_compute(p, r->taaPipeline, r->passGroups[r->passTaa][parity], groups(t->width, 8), groups(t->height, 8), 1);
    end_compute(p);
}

static void pass_bloom(R2Renderer *r, const R2PassContext *c)
{
    int parity = (int)(r->frameIndex & 1);
    const R2Texture2 *b = R2_RES(r, r->resBloomDown);
    WGPUComputePassEncoder p = begin_compute(c, "bloom");
    r2_compute(p, r->bloomFirstPipeline, r->bloomFirstGroup[parity], groups(b->width, 8), groups(b->height, 8), 1);
    for (int i = 1; i < r->bloomLevels; i++) {
        int w = b->width >> i, h = b->height >> i;
        r2_compute(p, r->bloomDownPipeline, r->bloomDownGroups[i], groups(w > 0 ? w : 1, 8), groups(h > 0 ? h : 1, 8), 1);
    }
    for (int i = r->bloomLevels - 2; i >= 0; i--) {
        int w = b->width >> i, h = b->height >> i;
        r2_compute(p, r->bloomUpPipeline, r->bloomUpGroups[i], groups(w > 0 ? w : 1, 8), groups(h > 0 ? h : 1, 8), 1);
    }
    end_compute(p);
}

static void pass_tonemap(R2Renderer *r, const R2PassContext *c)
{
    int parity = (int)(r->frameIndex & 1);
    WGPURenderPassColorAttachment ca = color_attachment(r->targetView, WGPULoadOp_Clear);
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.label = sv("tone map");
    rp.colorAttachmentCount = 1;
    rp.colorAttachments = &ca;
    rp.timestampWrites = c->timestamps;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(c->encoder, &rp);
    wgpuRenderPassEncoderSetPipeline(pass, r->tonemapPipeline);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, r->passGroups[r->passTonemap][parity], 0, NULL);
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
}

static WGPUShaderModule module_of(R2Renderer *r, const char *label, const char *const *parts, int n) { return r2_shader(r->device, label, parts, n); }

void r2_passes_init(R2Renderer *r)
{
    R2Graph *g = &r->graph;
    const WGPUTextureDimension D2 = WGPUTextureDimension_2D, D3 = WGPUTextureDimension_3D;
    const WGPUTextureViewDimension V2 = WGPUTextureViewDimension_2D, V3 = WGPUTextureViewDimension_3D;
    r->resDepth = r2_graph_resource(g, "depth", WGPUTextureFormat_Depth32Float, 1, 0, 0, 1, 1, D2, V2);
    r->resNormal = r2_graph_resource(g, "normal roughness", WGPUTextureFormat_RGBA16Float, 1, 0, 0, 1, 1, D2, V2);
    r->resMotion = r2_graph_resource(g, "motion", WGPUTextureFormat_RGBA16Float, 1, 0, 0, 1, 1, D2, V2);
    r->resAo = r2_graph_resource(g, "ambient occlusion", WGPUTextureFormat_RGBA8Unorm, 0.5f, 0, 0, 1, 1, D2, V2);
    r->resHdr = r2_graph_resource(g, "hdr", WGPUTextureFormat_RGBA16Float, 1, 0, 0, 1, 1, D2, V2);
    r->resSpecular = r2_graph_resource(g, "specular weight", WGPUTextureFormat_RGBA8Unorm, 1, 0, 0, 1, 1, D2, V2);
    r->resFroxelInject = r2_graph_resource(g, "froxels injected", WGPUTextureFormat_RGBA16Float, 0, R2_FROXEL_X, R2_FROXEL_Y, R2_FROXEL_Z, 1, D3, V3);
    r->resFroxel = r2_graph_resource(g, "froxels", WGPUTextureFormat_RGBA16Float, 0, R2_FROXEL_X, R2_FROXEL_Y, R2_FROXEL_Z, 1, D3, V3);
    r->resReflection = r2_graph_resource(g, "reflections", WGPUTextureFormat_RGBA16Float, 0.5f, 0, 0, 1, 1, D2, V2);   /* half resolution: rays are the cost */
    r->resReflHistory[0] = r2_graph_resource(g, "reflections a", WGPUTextureFormat_RGBA16Float, 0.5f, 0, 0, 1, 1, D2, V2);
    r->resReflHistory[1] = r2_graph_resource(g, "reflections b", WGPUTextureFormat_RGBA16Float, 0.5f, 0, 0, 1, 1, D2, V2);
    g->resources[r->resReflHistory[0]].history = g->resources[r->resReflHistory[1]].history = 1;
    r->resLit = r2_graph_resource(g, "lit", WGPUTextureFormat_RGBA16Float, 1, 0, 0, 1, 1, D2, V2);
    r->resTaa[0] = r2_graph_resource(g, "taa a", WGPUTextureFormat_RGBA16Float, 1, 0, 0, 1, 1, D2, V2);
    r->resTaa[1] = r2_graph_resource(g, "taa b", WGPUTextureFormat_RGBA16Float, 1, 0, 0, 1, 1, D2, V2);
    g->resources[r->resTaa[0]].history = g->resources[r->resTaa[1]].history = 1;
    r->resBloomDown = r2_graph_resource(g, "bloom down", WGPUTextureFormat_RGBA16Float, 0.5f, 0, 0, 1, R2_BLOOM_LEVELS, D2, V2);
    r->resBloomUp = r2_graph_resource(g, "bloom up", WGPUTextureFormat_RGBA16Float, 0.5f, 0, 0, 1, R2_BLOOM_LEVELS, D2, V2);

    const int S = R2_WRITE_STORAGE, A = R2_WRITE_ATTACHMENT;
    r->passShadow = r2_graph_pass(g, "shadow", pass_shadow, NULL, 0, NULL, NULL, 0);
    { int w[3] = { r->resDepth, r->resNormal, r->resMotion }, a[3] = { A, A, A };
      r->passPrepass = r2_graph_pass(g, "prepass", pass_prepass, NULL, 0, w, a, 3); }
    r->passClusters = r2_graph_pass(g, "clusters", pass_clusters, NULL, 0, NULL, NULL, 0);
    { int rd[2] = { r->resDepth, r->resNormal }, w[1] = { r->resAo }, a[1] = { S };
      r->passAo = r2_graph_pass(g, "ambient occlusion", pass_ao, rd, 2, w, a, 1); }
    { int rd[1] = { r->resAo }, w[3] = { r->resHdr, r->resSpecular, r->resDepth }, a[3] = { A, A, A };
      r->passForward = r2_graph_pass(g, "forward", pass_forward, rd, 1, w, a, 3); }
    { int w[2] = { r->resFroxelInject, r->resFroxel }, a[2] = { S | R2_READ_SAMPLED, S };
      r->passFog = r2_graph_pass(g, "volumetric fog", pass_fog, NULL, 0, w, a, 2); }
    { int rd[4] = { r->resDepth, r->resNormal, r->resHdr, r->resSpecular }, w[1] = { r->resReflection }, a[1] = { S };
      r->passReflect = r2_graph_pass(g, "reflections", pass_reflect, rd, 4, w, a, 1); }
    { int rd[6] = { r->resReflection, r->resReflHistory[0], r->resReflHistory[1], r->resMotion, r->resDepth, r->resSpecular },
          w[2] = { r->resReflHistory[0], r->resReflHistory[1] }, a[2] = { S | R2_READ_SAMPLED, S | R2_READ_SAMPLED };
      r->passReflResolve = r2_graph_pass(g, "reflection resolve", pass_reflect_resolve, rd, 6, w, a, 2); }
    { int rd[6] = { r->resHdr, r->resSpecular, r->resReflHistory[0], r->resReflHistory[1], r->resDepth, r->resFroxel }, w[1] = { r->resLit }, a[1] = { S };
      r->passComposite = r2_graph_pass(g, "composite", pass_composite, rd, 6, w, a, 1); }
    { int rd[5] = { r->resLit, r->resTaa[0], r->resTaa[1], r->resMotion, r->resDepth }, w[2] = { r->resTaa[0], r->resTaa[1] }, a[2] = { S, S };
      r->passTaa = r2_graph_pass(g, "taa", pass_taa, rd, 5, w, a, 2); }
    { int rd[2] = { r->resTaa[0], r->resTaa[1] }, w[2] = { r->resBloomDown, r->resBloomUp }, a[2] = { S | R2_READ_SAMPLED, S | R2_READ_SAMPLED };
      r->passBloom = r2_graph_pass(g, "bloom", pass_bloom, rd, 2, w, a, 2); }
    { int rd[3] = { r->resTaa[0], r->resTaa[1], r->resBloomUp };
      r->passTonemap = r2_graph_pass(g, "tone map", pass_tonemap, rd, 3, NULL, NULL, 0); }

    /* pipelines */
    { const char *p[3] = { r2_wgsl_common, r2_wgsl_clusters, r2_wgsl_cluster };
      r->clusterPipeline = r2_compute_pipeline(r->device, "clusters", module_of(r, "clusters", p, 3), "cs_clusters"); }
    { const char *p[2] = { r2_wgsl_common, r2_wgsl_ao };
      r->aoPipeline = r2_compute_pipeline(r->device, "ambient occlusion", module_of(r, "ao", p, 2), "cs_ao"); }
    { const char *p[2] = { r2_wgsl_common, r2_wgsl_reflect };
      r->reflectPipeline = r2_compute_pipeline(r->device, "reflections", module_of(r, "reflect", p, 2), "cs_reflect"); }
    { const char *p[5] = { r2_wgsl_common, r2_wgsl_clusters, r2_wgsl_light_shadow, r2_wgsl_fog, r2_wgsl_fog_inject };
      r->froxelInjectPipeline = r2_compute_pipeline(r->device, "fog inject", module_of(r, "fog inject", p, 5), "cs_fog_inject"); }
    { const char *p[2] = { r2_wgsl_common, r2_wgsl_reflect_resolve };
      r->reflResolvePipeline = r2_compute_pipeline(r->device, "reflection resolve", module_of(r, "reflect resolve", p, 2), "cs_reflect_resolve"); }
    { const char *p[3] = { r2_wgsl_common, r2_wgsl_fog, r2_wgsl_fog_integrate };
      r->froxelIntegratePipeline = r2_compute_pipeline(r->device, "fog integrate", module_of(r, "fog integrate", p, 3), "cs_fog_integrate"); }
    { const char *p[2] = { r2_wgsl_common, r2_wgsl_composite };
      r->compositePipeline = r2_compute_pipeline(r->device, "composite", module_of(r, "composite", p, 2), "cs_composite"); }
    { const char *p[2] = { r2_wgsl_common, r2_wgsl_taa };
      r->taaPipeline = r2_compute_pipeline(r->device, "taa", module_of(r, "taa", p, 2), "cs_taa"); }
    { const char *p[1] = { r2_wgsl_bloom };
      WGPUShaderModule m = module_of(r, "bloom", p, 1);
      r->bloomFirstPipeline = r2_compute_pipeline(r->device, "bloom first", m, "cs_bloom_first");
      r->bloomDownPipeline = r2_compute_pipeline(r->device, "bloom down", m, "cs_bloom_down");
      r->bloomUpPipeline = r2_compute_pipeline(r->device, "bloom up", m, "cs_bloom_up"); }
    { const char *p[2] = { r2_wgsl_common, r2_wgsl_tonemap };
      r->tonemapPipeline = r2_fullscreen_pipeline(r->device, "tone map", module_of(r, "tonemap", p, 2), "fs_tonemap", r->out.outputFormat); }

    /* the passes' parameter blocks */
    WGPUBufferUsage u = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    r->aoParams = r2_buffer(r->device, "ao params", 16, u);
    r->reflectParams = r2_buffer(r->device, "reflect params", 16, u);
    r->reflResolveParams = r2_buffer(r->device, "reflection resolve params", 16, u);
    r->fogParams = r2_buffer(r->device, "fog params", 16, u);
    r->taaParams = r2_buffer(r->device, "taa params", 16, u);
    r->toneParams = r2_buffer(r->device, "tone params", 48, u);
    r->bloomParams = r2_buffer(r->device, "bloom params", 16, u);
    float fp[4] = { FOG_NEAR, FOG_FAR, (float)R2_FROXEL_Z, 0 };
    wgpuQueueWriteBuffer(r->queue, r->fogParams, 0, fp, sizeof fp);
}

/* the frame-group variants: the scene passes', the shadow pass's (no shadow map bound: it is the target), a probe capture's */
static void frame_groups(R2Renderer *r)
{
    WGPUBindGroup *slots[3] = { &r->frameGroup, &r->frameGroupShadow, &r->frameGroupCapture };
    for (int v = 0; v < 3; v++) {
        if (*slots[v]) wgpuBindGroupRelease(*slots[v]);
        WGPUTextureView ao = v == 0 && r->graph.allocated ? R2_RES(r, r->resAo)->view : r->white.view;
        R2Bind b[16] = {
            R2_BUF(0, r->frameUniforms), R2_BUF(1, r->lightBuffer), R2_BUF(2, r->clusterRanges), R2_BUF(3, r->clusterLights),
            R2_BUF(4, r->objectBuffer), R2_SMP(5, r->linearRepeat), R2_SMP(6, r->linearClamp), R2_SMP(7, r->shadowCompare),
            R2_TEX(8, v == 1 ? r->depthDummy.view : r->shadowMap.view), R2_TEX(9, r->lightmap.view), R2_TEX(10, r->brdfLut.view),
            R2_TEX(11, r->probes.view ? r->probes.view : r->blackCube.view), R2_TEX(12, r->sky.view), R2_TEX(13, ao),
            R2_BUF(14, r->lightFaces), R2_TEX(15, v == 1 ? r->depthDummy2D : r->lightAtlas.view),
        };
        *slots[v] = r2_bind_group(r->device, r->frameLayout, b, 16);
    }
}

static WGPUBindGroup compute_group(R2Renderer *r, WGPUComputePipeline p, const R2Bind *b, int n)
{
    WGPUBindGroupLayout l = wgpuComputePipelineGetBindGroupLayout(p, 0);
    WGPUBindGroup g = r2_bind_group(r->device, l, b, n);
    wgpuBindGroupLayoutRelease(l);
    return g;
}

void r2_passes_bind(R2Renderer *r)
{
    for (int i = 0; i < R2_MAX_PASSES; i++)
        for (int k = 0; k < 2; k++)
            if (r->passGroups[i][k]) { wgpuBindGroupRelease(r->passGroups[i][k]); r->passGroups[i][k] = NULL; }
    frame_groups(r);
    if (!r->graph.allocated) return;
    WGPUTextureView depth = R2_RES(r, r->resDepth)->view, normal = R2_RES(r, r->resNormal)->view, hdr = R2_RES(r, r->resHdr)->view;
    WGPUTextureView spec = R2_RES(r, r->resSpecular)->view, refl = R2_RES(r, r->resReflection)->view, lit = R2_RES(r, r->resLit)->view;
    WGPUTextureView probes = r->probes.view ? r->probes.view : r->blackCube.view;
    { R2Bind b[5] = { R2_BUF(0, r->frameUniforms), R2_BUF(1, r->lightBuffer), R2_BUF(2, r->clusterRanges), R2_BUF(3, r->clusterLights), R2_BUF(4, r->clusterCounter) };
      r->passGroups[r->passClusters][0] = compute_group(r, r->clusterPipeline, b, 5); }
    { R2Bind b[5] = { R2_BUF(0, r->frameUniforms), R2_TEX(1, depth), R2_TEX(2, normal), R2_TEX(3, R2_RES(r, r->resAo)->view), R2_BUF(4, r->aoParams) };
      r->passGroups[r->passAo][0] = compute_group(r, r->aoPipeline, b, 5); }
    { R2Bind b[10] = { R2_BUF(0, r->frameUniforms), R2_TEX(1, depth), R2_TEX(2, normal), R2_TEX(3, hdr), R2_TEX(4, spec), R2_TEX(5, probes),
                       R2_TEX(6, r->sky.view), R2_SMP(7, r->linearClamp), R2_TEX(8, refl), R2_BUF(9, r->reflectParams) };
      r->passGroups[r->passReflect][0] = compute_group(r, r->reflectPipeline, b, 10); }
    { R2Bind b[10] = { R2_BUF(0, r->frameUniforms), R2_BUF(1, r->lightBuffer), R2_BUF(2, r->clusterRanges), R2_BUF(3, r->clusterLights),
                       R2_TEX(4, r->shadowMap.view), R2_SMP(5, r->shadowCompare), R2_TEX(6, R2_RES(r, r->resFroxelInject)->view), R2_BUF(7, r->fogParams),
                       R2_BUF(8, r->lightFaces), R2_TEX(9, r->lightAtlas.view) };
      r->passGroups[r->passFog][0] = compute_group(r, r->froxelInjectPipeline, b, 10); }
    { R2Bind b[4] = { R2_BUF(0, r->frameUniforms), R2_TEX(1, R2_RES(r, r->resFroxelInject)->view), R2_TEX(2, R2_RES(r, r->resFroxel)->view), R2_BUF(3, r->fogParams) };
      r->passGroups[r->passFog][1] = compute_group(r, r->froxelIntegratePipeline, b, 4); }
    for (int parity = 0; parity < 2; parity++) {
        WGPUTextureView cur = R2_RES(r, r->resReflHistory[parity])->view, old = R2_RES(r, r->resReflHistory[1 - parity])->view;
        R2Bind rb[9] = { R2_BUF(0, r->frameUniforms), R2_TEX(1, refl), R2_TEX(2, old), R2_TEX(3, R2_RES(r, r->resMotion)->view), R2_TEX(4, depth),
                         R2_TEX(5, spec), R2_SMP(6, r->linearClamp), R2_TEX(7, cur), R2_BUF(8, r->reflResolveParams) };
        r->passGroups[r->passReflResolve][parity] = compute_group(r, r->reflResolvePipeline, rb, 9);
        R2Bind b[10] = { R2_BUF(0, r->frameUniforms), R2_TEX(1, hdr), R2_TEX(2, spec), R2_TEX(3, cur), R2_TEX(4, depth),
                         R2_TEX(5, R2_RES(r, r->resFroxel)->view), R2_TEX(6, r->sky.view), R2_SMP(7, r->linearClamp), R2_TEX(8, lit), R2_BUF(9, r->fogParams) };
        r->passGroups[r->passComposite][parity] = compute_group(r, r->compositePipeline, b, 10);
    }
    for (int parity = 0; parity < 2; parity++) {
        R2Bind b[8] = { R2_BUF(0, r->frameUniforms), R2_TEX(1, lit), R2_TEX(2, R2_RES(r, r->resTaa[1 - parity])->view), R2_TEX(3, R2_RES(r, r->resMotion)->view),
                        R2_TEX(4, depth), R2_SMP(5, r->linearClamp), R2_TEX(6, R2_RES(r, r->resTaa[parity])->view), R2_BUF(7, r->taaParams) };
        r->passGroups[r->passTaa][parity] = compute_group(r, r->taaPipeline, b, 8);
    }
    /* bloom: per-level views of the down and up chains */
    const R2Texture2 *down = R2_RES(r, r->resBloomDown), *up = R2_RES(r, r->resBloomUp);
    for (int i = 0; i < R2_BLOOM_LEVELS; i++) {
        if (r->bloomDownViews[i]) wgpuTextureViewRelease(r->bloomDownViews[i]);
        if (r->bloomUpViews[i]) wgpuTextureViewRelease(r->bloomUpViews[i]);
        if (r->bloomDownGroups[i]) wgpuBindGroupRelease(r->bloomDownGroups[i]);
        if (r->bloomUpGroups[i]) wgpuBindGroupRelease(r->bloomUpGroups[i]);
        r->bloomDownViews[i] = r->bloomUpViews[i] = NULL;
        r->bloomDownGroups[i] = r->bloomUpGroups[i] = NULL;
    }
    r->bloomLevels = down->mips;
    for (int i = 0; i < r->bloomLevels; i++) {
        r->bloomDownViews[i] = r2_view(down->texture, WGPUTextureViewDimension_2D, i, 1, 0, 1);
        r->bloomUpViews[i] = r2_view(up->texture, WGPUTextureViewDimension_2D, i, 1, 0, 1);
    }
    for (int parity = 0; parity < 2; parity++) {
        if (r->bloomFirstGroup[parity]) wgpuBindGroupRelease(r->bloomFirstGroup[parity]);
        R2Bind b[4] = { R2_SMP(0, r->linearClamp), R2_TEX(1, R2_RES(r, r->resTaa[parity])->view), R2_TEX(2, r->bloomDownViews[0]), R2_BUF(4, r->bloomParams) };
        r->bloomFirstGroup[parity] = compute_group(r, r->bloomFirstPipeline, b, 4);
    }
    for (int i = 1; i < r->bloomLevels; i++) {
        R2Bind b[3] = { R2_SMP(0, r->linearClamp), R2_TEX(1, r->bloomDownViews[i - 1]), R2_TEX(2, r->bloomDownViews[i]) };
        r->bloomDownGroups[i] = compute_group(r, r->bloomDownPipeline, b, 3);
    }
    for (int i = r->bloomLevels - 2; i >= 0; i--) {
        WGPUTextureView smaller = i == r->bloomLevels - 2 ? r->bloomDownViews[i + 1] : r->bloomUpViews[i + 1];
        R2Bind b[4] = { R2_SMP(0, r->linearClamp), R2_TEX(1, r->bloomDownViews[i]), R2_TEX(2, r->bloomUpViews[i]), R2_TEX(3, smaller) };
        r->bloomUpGroups[i] = compute_group(r, r->bloomUpPipeline, b, 4);
    }
    if (r->overlay.width != r->out.width || r->overlay.height != r->out.height) {   /* the host's 2D layer: the output's size */
        r2_texture_free(&r->overlay);
        r->overlay = r2_texture(r->device, "overlay", r->out.width, r->out.height, 1, 1, WGPUTextureFormat_RGBA8Unorm,
                                WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_RenderAttachment,
                                WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    }
    for (int parity = 0; parity < 2; parity++) {
        WGPUBindGroupLayout l = wgpuRenderPipelineGetBindGroupLayout(r->tonemapPipeline, 0);
        R2Bind b[7] = { R2_BUF(0, r->frameUniforms), R2_TEX(1, R2_RES(r, r->resTaa[parity])->view), R2_TEX(2, r->bloomUpViews[0]),
                        R2_TEX(3, r->lut3d.view), R2_SMP(4, r->linearClamp), R2_BUF(5, r->toneParams), R2_TEX(6, r->overlay.view) };
        r->passGroups[r->passTonemap][parity] = r2_bind_group(r->device, l, b, 7);
        wgpuBindGroupLayoutRelease(l);
    }
}

/* the per-frame parameter blocks of the passes, from the settings */
void r2_pass_params(R2Renderer *r)
{
    float ao[4] = { r->aoRadius, r->aoStrength, 0, 0 };
    wgpuQueueWriteBuffer(r->queue, r->aoParams, 0, ao, sizeof ao);
    float rf[4] = { r->ssrMaxRoughness, 80.0f, 0.35f, 48.0f };
    wgpuQueueWriteBuffer(r->queue, r->reflectParams, 0, rf, sizeof rf);
    float rr[4] = { r->historyValid ? 1.0f : 0.0f, r->reflectionResolve, 0, 0 };
    wgpuQueueWriteBuffer(r->queue, r->reflResolveParams, 0, rr, sizeof rr);
    float taa[4] = { r->taaBlend, r->historyValid ? 1.0f : 0.0f, 0, 0 };
    wgpuQueueWriteBuffer(r->queue, r->taaParams, 0, taa, sizeof taa);
    float tone[12] = { r->bloomIntensity, r->lutLogMin, r->lutLogMax, (float)r->lutSize, r->contrast, r->saturation, (r->lutSize && r->rawOutput < 0.5f) ? 0.0f : 1.0f,
                       (float)r->bloomLevels, r->overlayOn ? 1.0f : 0.0f, r->bloomAdd, 0, 0 };
    wgpuQueueWriteBuffer(r->queue, r->toneParams, 0, tone, sizeof tone);
    float bp[4] = { r->bloomThreshold, 0, 0, 0 };
    wgpuQueueWriteBuffer(r->queue, r->bloomParams, 0, bp, sizeof bp);
    static ObjectUniforms o[R2_MAX_OBJECTS];
    memset(o, 0, sizeof o);
    int n = R2_OBJECT_CARDS + r->ncards;
    for (int i = 0; i < n && i < R2_MAX_OBJECTS; i++) {
        int car = i >= 1 && i <= r->ncars, part = i >= R2_OBJECT_PARTS && i < R2_OBJECT_PARTS + r->nparts, card = i >= R2_OBJECT_CARDS;
        if (i != 0 && !car && !part && !card) continue;
        memcpy(o[i].model, r->objectModel[i], sizeof o[i].model);
        memcpy(o[i].prevModel, r->historyValid ? r->objectPrevModel[i] : r->objectModel[i], sizeof o[i].prevModel);
        if (car) {
            const R2Car *c = &r->carState[i - 1];
            for (int k = 0; k < 3; k++) { memcpy(o[i].paint[k], c->paints[k], 3 * sizeof(float)); o[i].paint[k][3] = c->tint[k] > 0 ? c->tint[k] : 1.0f; }
            o[i].lights[0] = c->brake; o[i].lights[1] = c->headlights; o[i].lights[2] = c->boost;
        }
        if (part) {   /* a car's part (its wheels): the game's light at its car (the nearest car's tint), for the cars' fill */
            const float *pw = r->objectModel[i];
            float best = 3.0f * 3.0f;
            for (int k = 0; k < 3; k++) o[i].paint[k][3] = 0;
            for (int ci = 0; ci < r->ncars; ci++) {
                const float *cw = r->objectModel[1 + ci];
                float dx = pw[12] - cw[12], dz = pw[14] - cw[14], d = dx * dx + dz * dz;
                if (d < best && r->carState[ci].tint[0] > 0) { best = d; for (int k = 0; k < 3; k++) o[i].paint[k][3] = r->carState[ci].tint[k]; }
            }
        }
        if (card) {   /* a light card: its colour and emission */
            const float *cc = r->cardColor[i - R2_OBJECT_CARDS];
            memcpy(o[i].paint[0], cc, 3 * sizeof(float));
            o[i].lights[0] = cc[3];
        }
    }
    wgpuQueueWriteBuffer(r->queue, r->objectBuffer, 0, o, sizeof(ObjectUniforms) * (size_t)n);
}
