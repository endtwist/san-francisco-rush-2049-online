/* render2/src/r2_gpu.c — WebGPU helpers: shaders, textures, buffers, samplers, pipelines, bind groups, mip generation */
#include "r2_internal.h"

#include <stdlib.h>
#include <string.h>

static WGPUStringView sv(const char *s) { return (WGPUStringView){ s, s ? strlen(s) : 0 }; }

WGPUShaderModule r2_shader(WGPUDevice d, const char *label, const char *const *parts, int nparts)
{
    size_t n = 1;
    for (int i = 0; i < nparts; i++) n += strlen(parts[i]) + 1;
    char *code = malloc(n);
    if (!code) return NULL;
    code[0] = 0;
    size_t at = 0;
    for (int i = 0; i < nparts; i++) { size_t l = strlen(parts[i]); memcpy(code + at, parts[i], l); at += l; code[at++] = '\n'; }
    code[at] = 0;
    WGPUShaderSourceWGSL src = { .chain = { .sType = WGPUSType_ShaderSourceWGSL }, .code = { code, at } };
    WGPUShaderModuleDescriptor desc = { .nextInChain = &src.chain, .label = sv(label) };
    WGPUShaderModule m = wgpuDeviceCreateShaderModule(d, &desc);
    free(code);
    return m;
}

int r2_mip_count(int w, int h)
{
    int n = 1, s = w > h ? w : h;
    while (s > 1) { s >>= 1; n++; }
    return n;
}

/* the textures' GPU memory (bytes, every level), as created: render2_texture_bytes */
static double g_textureBytes;
static double texture_bytes(const R2Texture2 *t)
{
    int bpp = 4, block = 0;
    switch (t->format) {
    case WGPUTextureFormat_RGBA16Float: bpp = 8; break;
    case WGPUTextureFormat_RGBA32Float: bpp = 16; break;
    case WGPUTextureFormat_BC1RGBAUnorm: case WGPUTextureFormat_BC1RGBAUnormSrgb: case WGPUTextureFormat_BC4RUnorm: block = 8; break;
    case WGPUTextureFormat_BC3RGBAUnorm: case WGPUTextureFormat_BC3RGBAUnormSrgb: case WGPUTextureFormat_BC5RGUnorm: block = 16; break;
    default: bpp = 4; break;
    }
    double b = 0;
    int w = t->width, h = t->height, layers = t->depthOrLayers;
    for (int m = 0; m < t->mips; m++) {
        b += block ? (double)((w + 3) / 4) * ((h + 3) / 4) * layers * block : (double)w * h * layers * bpp;   /* (BC: 4 x 4 blocks) */
        w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1;
    }
    return b;
}
double r2_texture_bytes_total(void) { return g_textureBytes; }

R2Texture2 r2_texture(WGPUDevice d, const char *label, int w, int h, int layers, int mips, WGPUTextureFormat f, WGPUTextureUsage usage,
                      WGPUTextureDimension dim, WGPUTextureViewDimension viewDim)
{
    R2Texture2 t = { 0 };
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.label = sv(label);
    desc.usage = usage;
    desc.dimension = dim;
    desc.size = (WGPUExtent3D){ (uint32_t)w, (uint32_t)h, (uint32_t)(layers > 0 ? layers : 1) };
    desc.format = f;
    desc.mipLevelCount = (uint32_t)(mips > 0 ? mips : 1);
    desc.sampleCount = 1;
    t.texture = wgpuDeviceCreateTexture(d, &desc);
    t.width = w; t.height = h; t.depthOrLayers = layers > 0 ? layers : 1; t.mips = mips > 0 ? mips : 1; t.format = f;
    WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    vd.dimension = viewDim;
    vd.mipLevelCount = (uint32_t)t.mips;
    vd.arrayLayerCount = dim == WGPUTextureDimension_3D ? 1 : (uint32_t)t.depthOrLayers;
    t.view = wgpuTextureCreateView(t.texture, &vd);
    g_textureBytes += texture_bytes(&t);
    return t;
}

void r2_texture_free(R2Texture2 *t)
{
    if (t->view) wgpuTextureViewRelease(t->view);
    if (t->texture) { g_textureBytes -= texture_bytes(t); wgpuTextureDestroy(t->texture); wgpuTextureRelease(t->texture); }
    memset(t, 0, sizeof *t);
}

WGPUTextureView r2_view(WGPUTexture t, WGPUTextureViewDimension dim, int baseMip, int mips, int baseLayer, int layers)
{
    WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    vd.dimension = dim;
    vd.baseMipLevel = (uint32_t)baseMip;
    vd.mipLevelCount = (uint32_t)mips;
    vd.baseArrayLayer = (uint32_t)baseLayer;
    vd.arrayLayerCount = (uint32_t)layers;
    return wgpuTextureCreateView(t, &vd);
}

WGPUBuffer r2_buffer(WGPUDevice d, const char *label, uint64_t size, WGPUBufferUsage usage)
{
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.label = sv(label);
    desc.size = (size + 3) & ~(uint64_t)3;
    desc.usage = usage;
    return wgpuDeviceCreateBuffer(d, &desc);
}

WGPUSampler r2_sampler(WGPUDevice d, WGPUAddressMode wrap, WGPUFilterMode filter, WGPUCompareFunction compare, int anisotropy)
{
    WGPUSamplerDescriptor desc = WGPU_SAMPLER_DESCRIPTOR_INIT;
    desc.addressModeU = desc.addressModeV = desc.addressModeW = wrap;
    desc.magFilter = desc.minFilter = filter;
    desc.mipmapFilter = filter == WGPUFilterMode_Linear ? WGPUMipmapFilterMode_Linear : WGPUMipmapFilterMode_Nearest;
    desc.lodMinClamp = 0;
    desc.lodMaxClamp = 32;
    desc.compare = compare;
    desc.maxAnisotropy = (uint16_t)(anisotropy > 1 && filter == WGPUFilterMode_Linear ? anisotropy : 1);
    return wgpuDeviceCreateSampler(d, &desc);
}

WGPUComputePipeline r2_compute_pipeline(WGPUDevice d, const char *label, WGPUShaderModule m, const char *entry)
{
    WGPUComputePipelineDescriptor desc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    desc.label = sv(label);
    desc.compute.module = m;
    desc.compute.entryPoint = sv(entry);
    return wgpuDeviceCreateComputePipeline(d, &desc);
}

WGPURenderPipeline r2_fullscreen_pipeline(WGPUDevice d, const char *label, WGPUShaderModule m, const char *fragmentEntry, WGPUTextureFormat target)
{
    WGPUColorTargetState ct = WGPU_COLOR_TARGET_STATE_INIT;
    ct.format = target;
    ct.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
    fs.module = m;
    fs.entryPoint = sv(fragmentEntry);
    fs.targetCount = 1;
    fs.targets = &ct;
    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.label = sv(label);
    desc.vertex.module = m;
    desc.vertex.entryPoint = sv("vs_fullscreen");
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.multisample.count = 1;
    desc.multisample.mask = 0xFFFFFFFF;
    desc.fragment = &fs;
    return wgpuDeviceCreateRenderPipeline(d, &desc);
}

WGPUBindGroup r2_bind_group(WGPUDevice d, WGPUBindGroupLayout layout, const R2Bind *entries, int count)
{
    WGPUBindGroupEntry e[24];
    if (count > 24) count = 24;
    for (int i = 0; i < count; i++) {
        WGPUBindGroupEntry x = WGPU_BIND_GROUP_ENTRY_INIT;
        x.binding = entries[i].binding;
        x.buffer = entries[i].buffer;
        x.size = entries[i].buffer ? entries[i].size : WGPU_WHOLE_SIZE;
        x.sampler = entries[i].sampler;
        x.textureView = entries[i].view;
        e[i] = x;
    }
    WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    desc.layout = layout;
    desc.entryCount = (size_t)count;
    desc.entries = e;
    return wgpuDeviceCreateBindGroup(d, &desc);
}

void r2_compute(WGPUComputePassEncoder pass, WGPUComputePipeline p, WGPUBindGroup g, uint32_t x, uint32_t y, uint32_t z)
{
    wgpuComputePassEncoderSetPipeline(pass, p);
    wgpuComputePassEncoderSetBindGroup(pass, 0, g, 0, NULL);
    wgpuComputePassEncoderDispatchWorkgroups(pass, x, y, z);
}

/* ---------------------------------------------------------------- mips: each level drawn from the one above (linear filter) */

static WGPURenderPipeline mip_pipeline(R2Renderer *r, WGPUTextureFormat f)
{
    for (int i = 0; i < 4; i++)
        if (r->mipPipelines[i] && r->mipFormats[i] == f) return r->mipPipelines[i];
    for (int i = 0; i < 4; i++)
        if (!r->mipPipelines[i]) {
            if (!r->mipModule) { const char *parts[1] = { r2_wgsl_mip }; r->mipModule = r2_shader(r->device, "mip", parts, 1); }
            r->mipPipelines[i] = r2_fullscreen_pipeline(r->device, "mip", r->mipModule, "fs_mip", f);
            r->mipFormats[i] = f;
            return r->mipPipelines[i];
        }
    return NULL;
}

void r2_generate_mips(R2Renderer *r, WGPUCommandEncoder enc, WGPUTexture t, WGPUTextureFormat f, int w, int h, int mips, int layer)
{
    WGPURenderPipeline p = mip_pipeline(r, f);
    if (!p) return;
    WGPUBindGroupLayout layout = wgpuRenderPipelineGetBindGroupLayout(p, 0);
    for (int level = 1; level < mips; level++) {
        WGPUTextureView src = r2_view(t, WGPUTextureViewDimension_2D, level - 1, 1, layer, 1);
        WGPUTextureView dst = r2_view(t, WGPUTextureViewDimension_2D, level, 1, layer, 1);
        R2Bind b[2] = { R2_SMP(0, r->linearClamp), R2_TEX(1, src) };
        WGPUBindGroup g = r2_bind_group(r->device, layout, b, 2);
        WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        ca.view = dst;
        ca.loadOp = WGPULoadOp_Clear;
        ca.storeOp = WGPUStoreOp_Store;
        WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rp.colorAttachmentCount = 1;
        rp.colorAttachments = &ca;
        WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
        wgpuRenderPassEncoderSetPipeline(pass, p);
        wgpuRenderPassEncoderSetBindGroup(pass, 0, g, 0, NULL);
        wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
        wgpuBindGroupRelease(g);
        wgpuTextureViewRelease(src);
        wgpuTextureViewRelease(dst);
    }
    wgpuBindGroupLayoutRelease(layout);
    (void)w; (void)h;
}
