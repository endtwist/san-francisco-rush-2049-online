/* render2/src/r2_probes.c — image-based lighting: the split-sum BRDF table, and the reflection probes, captured by the renderer itself
 * once the scene has loaded (each probe: six faces of the forward pass in capture mode, the sky behind them), then GGX-prefiltered
 * into one mip per roughness (probe.wgsl). Self-sufficient: no baked probe files are needed, and any scene gets its probes. */
#include "r2_internal.h"
#include "r2_math.h"

#include <string.h>

static WGPUStringView sv(const char *s) { return (WGPUStringView){ s, s ? strlen(s) : 0 }; }

void r2_brdf_lut(R2Renderer *r)
{
    const char *parts[3] = { r2_wgsl_common, r2_wgsl_probe, r2_wgsl_probe_brdf };
    WGPUShaderModule m = r2_shader(r->device, "brdf lut", parts, 3);
    r->brdfPipeline = r2_compute_pipeline(r->device, "brdf lut", m, "cs_brdf_lut");
    wgpuShaderModuleRelease(m);
    r->brdfLut = r2_texture(r->device, "brdf lut", 128, 128, 1, 1, WGPUTextureFormat_RGBA16Float,
                            WGPUTextureUsage_TextureBinding | WGPUTextureUsage_StorageBinding, WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    WGPUBindGroupLayout l = wgpuComputePipelineGetBindGroupLayout(r->brdfPipeline, 0);
    R2Bind b[1] = { R2_TEX(0, r->brdfLut.view) };
    WGPUBindGroup g = r2_bind_group(r->device, l, b, 1);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(r->device, NULL);
    WGPUComputePassEncoder p = wgpuCommandEncoderBeginComputePass(enc, NULL);
    r2_compute(p, r->brdfPipeline, g, 16, 16, 1);
    wgpuComputePassEncoderEnd(p);
    wgpuComputePassEncoderRelease(p);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuQueueSubmit(r->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    wgpuCommandEncoderRelease(enc);
    wgpuBindGroupRelease(g);
    wgpuBindGroupLayoutRelease(l);
}

void r2_probes_init(R2Renderer *r)
{
    const char *parts[3] = { r2_wgsl_common, r2_wgsl_probe, r2_wgsl_probe_prefilter };
    WGPUShaderModule m = r2_shader(r->device, "probe prefilter", parts, 3);
    r->prefilterPipeline = r2_compute_pipeline(r->device, "probe prefilter", m, "cs_prefilter");
    wgpuShaderModuleRelease(m);
    /* the sky behind a capture: drawn where the depth is still clear (reversed z: 0) */
    const char *skyParts[3] = { r2_wgsl_common, r2_wgsl_probe, r2_wgsl_probe_sky };
    WGPUShaderModule sm = r2_shader(r->device, "probe sky", skyParts, 3);
    WGPUColorTargetState ct[2] = { WGPU_COLOR_TARGET_STATE_INIT, WGPU_COLOR_TARGET_STATE_INIT };
    ct[0].format = WGPUTextureFormat_RGBA16Float; ct[0].writeMask = WGPUColorWriteMask_All;
    ct[1].format = WGPUTextureFormat_RGBA8Unorm; ct[1].writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
    fs.module = sm; fs.entryPoint = sv("fs_sky"); fs.targetCount = 2; fs.targets = ct;
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_False;
    ds.depthCompare = WGPUCompareFunction_Equal;
    WGPURenderPipelineDescriptor d = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    d.label = sv("probe sky");
    d.vertex.module = sm; d.vertex.entryPoint = sv("vs_sky");
    d.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    d.depthStencil = &ds;
    d.multisample.count = 1; d.multisample.mask = 0xFFFFFFFF;
    d.fragment = &fs;
    r->probeSkyPipeline = wgpuDeviceCreateRenderPipeline(r->device, &d);
    wgpuShaderModuleRelease(sm);
    /* a face of a probe from the export's equirect (no depth, one target) */
    const char *faceParts[3] = { r2_wgsl_common, r2_wgsl_probe, r2_wgsl_probe_face };
    WGPUShaderModule fm = r2_shader(r->device, "probe face", faceParts, 3);
    WGPUColorTargetState ft = WGPU_COLOR_TARGET_STATE_INIT;
    ft.format = WGPUTextureFormat_RGBA16Float; ft.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState ffs = WGPU_FRAGMENT_STATE_INIT;
    ffs.module = fm; ffs.entryPoint = sv("fs_face"); ffs.targetCount = 1; ffs.targets = &ft;
    WGPURenderPipelineDescriptor fd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    fd.label = sv("probe face");
    fd.vertex.module = fm; fd.vertex.entryPoint = sv("vs_face");
    fd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    fd.multisample.count = 1; fd.multisample.mask = 0xFFFFFFFF;
    fd.fragment = &ffs;
    r->probeFacePipeline = wgpuDeviceCreateRenderPipeline(r->device, &fd);
    wgpuShaderModuleRelease(fm);
}

/* the export's probes: each face of each probe resampled from its equirect */
static void faces_from_images(R2Renderer *r)
{
    WGPUBindGroupLayout layout = wgpuRenderPipelineGetBindGroupLayout(r->probeFacePipeline, 0);
    WGPUBuffer params[6];
    for (int f = 0; f < 6; f++) {
        uint32_t v[4] = { (uint32_t)f, 0, 0, 0 };
        params[f] = r2_buffer(r->device, "probe face", sizeof v, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
        wgpuQueueWriteBuffer(r->queue, params[f], 0, v, sizeof v);
    }
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(r->device, NULL);
    for (int p = 0; p < r->nprobes; p++)
        for (int f = 0; f < 6; f++) {
            R2Bind b[3] = { R2_TEX(0, r->probeImages[p].view), R2_SMP(1, r->linearClamp), R2_BUF(2, params[f]) };
            WGPUBindGroup g = r2_bind_group(r->device, layout, b, 3);
            WGPUTextureView face = r2_view(r->probeRaw.texture, WGPUTextureViewDimension_2D, 0, 1, p * 6 + f, 1);
            WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            ca.view = face; ca.loadOp = WGPULoadOp_Clear; ca.storeOp = WGPUStoreOp_Store;
            WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rp.colorAttachmentCount = 1; rp.colorAttachments = &ca;
            WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
            wgpuRenderPassEncoderSetPipeline(pass, r->probeFacePipeline);
            wgpuRenderPassEncoderSetBindGroup(pass, 0, g, 0, NULL);
            wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
            wgpuRenderPassEncoderEnd(pass);
            wgpuRenderPassEncoderRelease(pass);
            wgpuBindGroupRelease(g);
            wgpuTextureViewRelease(face);
        }
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuQueueSubmit(r->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    wgpuCommandEncoderRelease(enc);
    for (int f = 0; f < 6; f++) wgpuBufferRelease(params[f]);
    wgpuBindGroupLayoutRelease(layout);
}

/* a face's camera (WebGPU's cube convention; the image is mirrored in x by the projection, as a cube face is seen from inside) */
static void face_view(int face, const float eye[3], float view[16])
{
    static const float dirs[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    static const float ups[6][3] = { { 0, 1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 }, { 0, 1, 0 }, { 0, 1, 0 } };
    m4_look(eye, dirs[face], ups[face], view);
}

void r2_probes_capture(R2Renderer *r)
{
    if (r->nprobes <= 0) { r->probesCaptured = 1; return; }
    double t0 = r2_platform_time_ms();
    int S = R2_PROBE_SIZE, mips = r2_mip_count(S, S) - 3;   /* the last levels (8 px) are rough enough */
    r2_texture_free(&r->probeRaw);
    r2_texture_free(&r->probes);
    r2_texture_free(&r->probeDepth);
    r->probeRaw = r2_texture(r->device, "probes captured", S, S, 6 * r->nprobes, r2_mip_count(S, S), WGPUTextureFormat_RGBA16Float,
                             WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding, WGPUTextureDimension_2D, WGPUTextureViewDimension_CubeArray);
    r->probes = r2_texture(r->device, "probes", S, S, 6 * r->nprobes, mips, WGPUTextureFormat_RGBA16Float,
                           WGPUTextureUsage_StorageBinding | WGPUTextureUsage_TextureBinding, WGPUTextureDimension_2D, WGPUTextureViewDimension_CubeArray);
    r->probeDepth = r2_texture(r->device, "probe depth", S, S, 1, 1, WGPUTextureFormat_Depth32Float, WGPUTextureUsage_RenderAttachment,
                               WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    r2_passes_bind(r);   /* the bind groups that held the old probe textures */
    R2Texture2 specular = r2_texture(r->device, "probe specular", S, S, 1, 1, WGPUTextureFormat_RGBA8Unorm, WGPUTextureUsage_RenderAttachment,
                                     WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    WGPUBindGroupLayout skyLayout = wgpuRenderPipelineGetBindGroupLayout(r->probeSkyPipeline, 0);
    R2Bind sb[3] = { R2_BUF(0, r->frameUniforms), R2_TEX(1, r->sky.view), R2_SMP(2, r->linearClamp) };
    WGPUBindGroup skyGroup = r2_bind_group(r->device, skyLayout, sb, 3);
    float proj[16];
    m4_perspective_reversed(3.14159265f * 0.5f, 1.0f, 0.1f, proj);
    proj[0] = -proj[0];
    int fromImages = r->nprobeImages == r->nprobes && r->probeImagesLoaded == r->nprobes;
    if (fromImages) faces_from_images(r);
    for (int p = 0; p < r->nprobes && !fromImages; p++)
        for (int f = 0; f < 6; f++) {
            float view[16];
            face_view(f, r->probePos[p], view);
            r2_write_frame_uniforms(r, view, proj, proj, 1, S, S);
            WGPUTextureView face = r2_view(r->probeRaw.texture, WGPUTextureViewDimension_2D, 0, 1, p * 6 + f, 1);
            WGPURenderPassColorAttachment ca[2] = { WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT, WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT };
            ca[0].view = face; ca[0].loadOp = WGPULoadOp_Clear; ca[0].storeOp = WGPUStoreOp_Store;
            ca[1].view = specular.view; ca[1].loadOp = WGPULoadOp_Clear; ca[1].storeOp = WGPUStoreOp_Discard;
            WGPURenderPassDepthStencilAttachment da = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
            da.view = r->probeDepth.view; da.depthLoadOp = WGPULoadOp_Clear; da.depthStoreOp = WGPUStoreOp_Discard; da.depthClearValue = 0;
            WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rp.label = sv("probe capture");
            rp.colorAttachmentCount = 2; rp.colorAttachments = ca; rp.depthStencilAttachment = &da;
            WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(r->device, NULL);
            WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
            wgpuRenderPassEncoderSetBindGroup(pass, 0, r->frameGroupCapture, 0, NULL);
            r2_draw_model(r, pass, &r->world, 0, NULL, 3);
            wgpuRenderPassEncoderSetPipeline(pass, r->probeSkyPipeline);
            wgpuRenderPassEncoderSetBindGroup(pass, 0, skyGroup, 0, NULL);
            wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
            wgpuRenderPassEncoderEnd(pass);
            wgpuRenderPassEncoderRelease(pass);
            WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
            wgpuQueueSubmit(r->queue, 1, &cb);
            wgpuCommandBufferRelease(cb);
            wgpuCommandEncoderRelease(enc);
            wgpuTextureViewRelease(face);
        }
    /* the captured faces' mips (box filtered), then the GGX levels */
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(r->device, NULL);
    for (int layer = 0; layer < 6 * r->nprobes; layer++)
        r2_generate_mips(r, enc, r->probeRaw.texture, WGPUTextureFormat_RGBA16Float, S, S, r->probeRaw.mips, layer);
    WGPUBindGroupLayout pl = wgpuComputePipelineGetBindGroupLayout(r->prefilterPipeline, 0);
    WGPUComputePassEncoder cp = wgpuCommandEncoderBeginComputePass(enc, NULL);
    WGPUBuffer params[16];
    WGPUBindGroup pgroups[16];
    WGPUTextureView levels[16];
    for (int m = 0; m < mips && m < 16; m++) {
        float pp[4] = { (float)m / (float)(mips - 1), (float)S, (float)r->probeRaw.mips, 0 };
        params[m] = r2_buffer(r->device, "prefilter params", sizeof pp, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
        wgpuQueueWriteBuffer(r->queue, params[m], 0, pp, sizeof pp);
        levels[m] = r2_view(r->probes.texture, WGPUTextureViewDimension_2DArray, m, 1, 0, 6 * r->nprobes);
        R2Bind b[4] = { R2_TEX(0, r->probeRaw.view), R2_SMP(1, r->linearClamp), R2_TEX(2, levels[m]), R2_BUF(3, params[m]) };
        pgroups[m] = r2_bind_group(r->device, pl, b, 4);
        int size = S >> m;
        r2_compute(cp, r->prefilterPipeline, pgroups[m], (uint32_t)((size + 7) / 8), (uint32_t)((size + 7) / 8), (uint32_t)(6 * r->nprobes));
    }
    wgpuComputePassEncoderEnd(cp);
    wgpuComputePassEncoderRelease(cp);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuQueueSubmit(r->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    wgpuCommandEncoderRelease(enc);
    for (int m = 0; m < mips && m < 16; m++) { wgpuBufferRelease(params[m]); wgpuBindGroupRelease(pgroups[m]); wgpuTextureViewRelease(levels[m]); }
    wgpuBindGroupLayoutRelease(pl);
    wgpuBindGroupRelease(skyGroup);
    wgpuBindGroupLayoutRelease(skyLayout);
    r2_texture_free(&specular);
    r->probesCaptured = 1;
    r->frameGroupsDirty = 1;
    R2_LOG("probes: %d %s and prefiltered (%d levels) in %.0f ms", r->nprobes, fromImages ? "from the export's images" : "captured", mips, r2_platform_time_ms() - t0);
}
