/* render2/src/r2_scene.c — models on the GPU: the scene's bind group layouts and geometry pipelines, a model's vertex/index buffers,
 * its materials (a uniform block and five textures each) and its images (decoded by the platform straight into textures, their
 * mips drawn on the GPU), and the draws (bounds culled against the view or a shadow cascade). */
#include "r2_internal.h"
#include "r2_math.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static WGPUStringView sv(const char *s) { return (WGPUStringView){ s, s ? strlen(s) : 0 }; }

typedef struct { float baseColor[4]; float emissive[4]; float params[4]; uint32_t flags[4]; } MaterialUniforms;

static WGPUBindGroupLayoutEntry buffer_entry(uint32_t binding, WGPUShaderStage vis, WGPUBufferBindingType type, int dynamic)
{
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = vis;
    e.buffer.type = type;
    e.buffer.hasDynamicOffset = dynamic;
    return e;
}

static WGPUBindGroupLayoutEntry sampler_entry(uint32_t binding, WGPUSamplerBindingType type)
{
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Fragment | WGPUShaderStage_Vertex;
    e.sampler.type = type;
    return e;
}

static WGPUBindGroupLayoutEntry texture_entry(uint32_t binding, WGPUTextureSampleType type, WGPUTextureViewDimension dim)
{
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Fragment;
    e.texture.sampleType = type;
    e.texture.viewDimension = dim;
    return e;
}

static WGPUBindGroupLayout layout(WGPUDevice d, const char *label, const WGPUBindGroupLayoutEntry *e, int n)
{
    WGPUBindGroupLayoutDescriptor desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    desc.label = sv(label);
    desc.entryCount = (size_t)n;
    desc.entries = e;
    return wgpuDeviceCreateBindGroupLayout(d, &desc);
}

static int g_blendPipeline;   /* scene_pipeline: a blended surface's pipeline: 1 alpha over the HDR target, 2 added to it */

static WGPURenderPipeline scene_pipeline(R2Renderer *r, const char *label, WGPUPipelineLayout pl, const char *vs, const char *fs,
                                         const WGPUTextureFormat *targets, int ntargets, WGPUCompareFunction depthCompare, int depthWrite,
                                         int cull, int depthBias)
{
    WGPUVertexAttribute attrs[5] = {
        { NULL, WGPUVertexFormat_Float32x3, 0, 0 }, { NULL, WGPUVertexFormat_Float32x3, 12, 1 }, { NULL, WGPUVertexFormat_Float32x4, 24, 2 },
        { NULL, WGPUVertexFormat_Float32x2, 40, 3 }, { NULL, WGPUVertexFormat_Float32x2, 48, 4 },
    };
    WGPUVertexBufferLayout vbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.arrayStride = sizeof(R2Vertex);
    vbl.attributeCount = 5;
    vbl.attributes = attrs;
    WGPUColorTargetState ct[4];
    static const WGPUBlendState over = { { WGPUBlendOperation_Add, WGPUBlendFactor_SrcAlpha, WGPUBlendFactor_OneMinusSrcAlpha },
                                         { WGPUBlendOperation_Add, WGPUBlendFactor_Zero, WGPUBlendFactor_One } };
    for (int i = 0; i < ntargets; i++) {
        WGPUColorTargetState t = WGPU_COLOR_TARGET_STATE_INIT;
        t.format = targets[i];
        t.writeMask = WGPUColorWriteMask_All;
        static const WGPUBlendState add = { { WGPUBlendOperation_Add, WGPUBlendFactor_SrcAlpha, WGPUBlendFactor_One },
                                            { WGPUBlendOperation_Add, WGPUBlendFactor_Zero, WGPUBlendFactor_One } };
        if (g_blendPipeline) { if (i == 0) t.blend = g_blendPipeline == 2 ? &add : &over; else t.writeMask = WGPUColorWriteMask_None; }   /* blended: over (1) or added (2) to the radiance only */
        ct[i] = t;
    }
    WGPUFragmentState fst = WGPU_FRAGMENT_STATE_INIT;
    fst.module = r->sceneModule;
    fst.entryPoint = sv(fs);
    fst.targetCount = (size_t)ntargets;
    fst.targets = ct;
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = depthWrite ? WGPUOptionalBool_True : WGPUOptionalBool_False;
    ds.depthCompare = depthCompare;
    ds.depthBias = depthBias;   /* shadows: away from the light (standard depth); decals: toward the eye (reversed depth) */
    ds.depthBiasSlopeScale = depthBias ? 2.0f : 0.0f;
    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.label = sv(label);
    desc.layout = pl;
    desc.vertex.module = r->sceneModule;
    desc.vertex.entryPoint = sv(vs);
    desc.vertex.bufferCount = 1;
    desc.vertex.buffers = &vbl;
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.frontFace = WGPUFrontFace_CCW;
    desc.primitive.cullMode = cull ? WGPUCullMode_Back : WGPUCullMode_None;
    desc.depthStencil = &ds;
    desc.multisample.count = 1;
    desc.multisample.mask = 0xFFFFFFFF;
    desc.fragment = &fst;
    return wgpuDeviceCreateRenderPipeline(r->device, &desc);
}

void r2_scene_init(R2Renderer *r)
{
    WGPUDevice d = r->device;
    WGPUShaderStage vf = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    WGPUBindGroupLayoutEntry fe[16] = {
        buffer_entry(0, vf | WGPUShaderStage_Compute, WGPUBufferBindingType_Uniform, 0),
        buffer_entry(1, vf, WGPUBufferBindingType_ReadOnlyStorage, 0),
        buffer_entry(2, vf, WGPUBufferBindingType_ReadOnlyStorage, 0),
        buffer_entry(3, vf, WGPUBufferBindingType_ReadOnlyStorage, 0),
        buffer_entry(4, vf, WGPUBufferBindingType_ReadOnlyStorage, 0),
        sampler_entry(5, WGPUSamplerBindingType_Filtering),
        sampler_entry(6, WGPUSamplerBindingType_Filtering),
        sampler_entry(7, WGPUSamplerBindingType_Comparison),
        texture_entry(8, WGPUTextureSampleType_Depth, WGPUTextureViewDimension_2DArray),
        texture_entry(9, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D),
        texture_entry(10, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D),
        texture_entry(11, WGPUTextureSampleType_Float, WGPUTextureViewDimension_CubeArray),
        texture_entry(12, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D),
        texture_entry(13, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D),
        buffer_entry(14, vf, WGPUBufferBindingType_ReadOnlyStorage, 0),
        texture_entry(15, WGPUTextureSampleType_Depth, WGPUTextureViewDimension_2D),
    };
    r->frameLayout = layout(d, "frame", fe, 16);
    WGPUBindGroupLayoutEntry me[7] = {
        buffer_entry(0, WGPUShaderStage_Fragment | WGPUShaderStage_Vertex, WGPUBufferBindingType_Uniform, 0),
        texture_entry(1, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D),
        texture_entry(2, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D),
        texture_entry(3, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D),
        texture_entry(4, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D),
        texture_entry(5, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D),
        texture_entry(6, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D),
    };
    r->materialLayout = layout(d, "material", me, 7);
    WGPUBindGroupLayoutEntry se[1] = { buffer_entry(0, WGPUShaderStage_Vertex, WGPUBufferBindingType_Uniform, 1) };
    r->shadowPassLayout = layout(d, "shadow pass", se, 1);
    WGPUBindGroupLayout sceneGroups[2] = { r->frameLayout, r->materialLayout };
    WGPUPipelineLayoutDescriptor pd = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pd.bindGroupLayoutCount = 2;
    pd.bindGroupLayouts = sceneGroups;
    r->sceneLayout = wgpuDeviceCreatePipelineLayout(d, &pd);
    WGPUBindGroupLayout shadowGroups[3] = { r->frameLayout, r->materialLayout, r->shadowPassLayout };
    pd.bindGroupLayoutCount = 3;
    pd.bindGroupLayouts = shadowGroups;
    r->shadowLayout = wgpuDeviceCreatePipelineLayout(d, &pd);

    const char *parts[4] = { r2_wgsl_common, r2_wgsl_clusters, r2_wgsl_light_shadow, r2_wgsl_scene };
    r->sceneModule = r2_shader(d, "scene", parts, 4);
    const WGPUTextureFormat prepassTargets[2] = { WGPUTextureFormat_RGBA16Float, WGPUTextureFormat_RGBA16Float };
    const WGPUTextureFormat forwardTargets[2] = { WGPUTextureFormat_RGBA16Float, WGPUTextureFormat_RGBA8Unorm };
    for (int doubleSided = 0; doubleSided < 2; doubleSided++) {
        int cull = !doubleSided;
        r->shadowPipeline[doubleSided] = scene_pipeline(r, "shadow", r->shadowLayout, "vs_shadow", "fs_shadow", NULL, 0, WGPUCompareFunction_Less, 1, 0, 2);
        for (int decal = 0; decal < 2; decal++) {
            /* a decal is pulled toward the eye in the vertex shader (Material.flags.x bit 2), the same in both passes */
            int k = doubleSided + 2 * decal;
            r->prepassPipeline[k] = scene_pipeline(r, "prepass", r->sceneLayout, "vs_scene", "fs_prepass", prepassTargets, 2, WGPUCompareFunction_GreaterEqual, 1, cull, 0);
            r->forwardPipeline[k] = scene_pipeline(r, "forward", r->sceneLayout, "vs_scene", "fs_forward", forwardTargets, 2, WGPUCompareFunction_Equal, 0, cull, 0);
        }
        /* a blended surface (a car's sheen shell): after everything opaque, depth tested, not written */
        g_blendPipeline = 1;
        r->blendPipeline[doubleSided] = scene_pipeline(r, "blended", r->sceneLayout, "vs_scene", "fs_forward", forwardTargets, 2, WGPUCompareFunction_GreaterEqual, 0, cull, 0);
        if (doubleSided) {   /* the game's additive glows (r2_track.c), two-sided */
            g_blendPipeline = 2;
            r->addPipeline = scene_pipeline(r, "additive", r->sceneLayout, "vs_scene", "fs_forward", forwardTargets, 2, WGPUCompareFunction_GreaterEqual, 0, 0, 0);
        }
        g_blendPipeline = 0;
        /* a capture mirrors its image (r2_probes.c): its winding is reversed, so it culls nothing */
        r->capturePipeline[doubleSided] = scene_pipeline(r, "capture", r->sceneLayout, "vs_scene", "fs_forward", forwardTargets, 2, WGPUCompareFunction_Greater, 1, 0, 0);
    }
}

/* ---------------------------------------------------------------- a model's images */

typedef struct { R2Renderer *r; R2GpuModel *g; int slot; } ImageRequest;

static void material_group(R2Renderer *r, R2GpuModel *g, int i);

static WGPUTexture image_create(void *user, int w, int h)
{
    ImageRequest *q = user;
    R2Texture2 *t = &q->g->images[q->slot];
    int srgb = q->slot & 1;
    *t = r2_texture(q->r->device, "image", w, h, 1, r2_mip_count(w, h), srgb ? WGPUTextureFormat_RGBA8UnormSrgb : WGPUTextureFormat_RGBA8Unorm,
                    WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_RenderAttachment,
                    WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    return t->texture;
}

static int material_uses(const R2Material *m, const R2Model *model, int slot)
{
    int image = slot / 2, srgb = slot & 1;
    const int refs[5] = { m->baseColorTexture, m->metallicRoughnessTexture, m->normalTexture, m->emissiveTexture, m->occlusionTexture };
    const int isSrgb[5] = { 1, 0, 0, 1, 0 };
    for (int k = 0; k < 5; k++)
        if (refs[k] >= 0 && refs[k] < model->ntextures && model->textures[refs[k]].image == image && isSrgb[k] == srgb) return 1;
    return m->paintImage >= 0 && m->paintImage == image && !srgb;
}

static void image_done(void *user, int ok)
{
    ImageRequest *q = user;
    R2Renderer *r = q->r;
    R2GpuModel *g = q->g;
    R2Texture2 *t = &g->images[q->slot];
    if (ok && t->texture) {
        WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(r->device, NULL);
        r2_generate_mips(r, enc, t->texture, t->format, t->width, t->height, t->mips, 0);
        WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
        wgpuQueueSubmit(r->queue, 1, &cb);
        wgpuCommandBufferRelease(cb);
        wgpuCommandEncoderRelease(enc);
        for (int i = 0; i < g->model.nmaterials; i++)
            if (material_uses(&g->model.materials[i], &g->model, q->slot)) { g->materials[i].pendingTextures--; material_group(r, g, i); }
    } else {
        for (int i = 0; i < g->model.nmaterials; i++)
            if (material_uses(&g->model.materials[i], &g->model, q->slot)) g->materials[i].pendingTextures--;
    }
    r->pendingLoads--;
    free(q);
}

/* a KTX2 image (block-compressed, its mips in the file: r2_ktx2.c) fetched and uploaded as it is */
static void ktx2_fetched(void *user, uint8_t *bytes, size_t length)
{
    ImageRequest *q = user;
    R2Texture2 *t = &q->g->images[q->slot];
    int ok = r2_ktx2_texture(q->r, bytes, length, q->slot & 1, "image", t);
    free(bytes);
    R2Renderer *r = q->r;
    R2GpuModel *g = q->g;
    for (int i = 0; i < g->model.nmaterials; i++)
        if (material_uses(&g->model.materials[i], &g->model, q->slot)) {
            g->materials[i].pendingTextures--;
            if (ok) material_group(r, g, i);
        }
    r->pendingLoads--;
    free(q);
}

static void request_image(R2Renderer *r, R2GpuModel *g, int slot)
{
    const R2Image *im = &g->model.images[slot / 2];
    ImageRequest *q = malloc(sizeof *q);
    if (!q) return;
    q->r = r; q->g = g; q->slot = slot;
    r->pendingLoads++; r->totalLoads++;
    if (im->rgba) {   /* texels in memory: straight into level 0 */
        WGPUTexture t = image_create(q, im->width, im->height);
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = t;
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = (uint32_t)im->width * 4;
        layout.rowsPerImage = (uint32_t)im->height;
        WGPUExtent3D size = { (uint32_t)im->width, (uint32_t)im->height, 1 };
        wgpuQueueWriteTexture(r->queue, &dst, im->rgba, (size_t)im->width * im->height * 4, &layout, &size);
        image_done(q, 1);
    } else if (im->uri[0]) {
        char path[1024], folder[512];
        snprintf(folder, sizeof folder, "%s", g->path);
        char *slash = strrchr(folder, '/');
        if (slash) slash[1] = 0; else folder[0] = 0;
        snprintf(path, sizeof path, "%s%s", folder, im->uri);
        if (r2_is_ktx2(im->uri)) r2_platform_fetch(path, ktx2_fetched, q);
        else r2_platform_load_image(path, image_create, image_done, q);
    } else if (im->bytes) {
        r2_platform_decode_image(im->bytes, im->length, im->mime, image_create, image_done, q);
    } else {
        image_done(q, 0);
    }
}

/* ---------------------------------------------------------------- materials */

static WGPUTextureView texture_view(const R2GpuModel *g, int texture, int srgb, WGPUTextureView fallback)
{
    if (texture < 0 || texture >= g->model.ntextures) return fallback;
    int image = g->model.textures[texture].image;
    if (image < 0 || image >= g->model.nimages) return fallback;
    const R2Texture2 *t = &g->images[image * 2 + srgb];
    return t->view ? t->view : fallback;
}

static void material_group(R2Renderer *r, R2GpuModel *g, int i)
{
    const R2Material *m = &g->model.materials[i];
    R2GpuMaterial *gm = &g->materials[i];
    if (gm->group) wgpuBindGroupRelease(gm->group);
    R2Bind b[7] = {
        R2_BUF(0, gm->uniforms),
        R2_TEX(1, texture_view(g, m->baseColorTexture, 1, r->white.view)),
        R2_TEX(2, texture_view(g, m->metallicRoughnessTexture, 0, r->white.view)),
        R2_TEX(3, texture_view(g, m->normalTexture, 0, r->flatNormal.view)),
        R2_TEX(4, texture_view(g, m->emissiveTexture, 1, r->white.view)),
        R2_TEX(5, texture_view(g, m->occlusionTexture, 0, r->white.view)),
        R2_TEX(6, m->paintImage >= 0 && g->images[m->paintImage * 2].view ? g->images[m->paintImage * 2].view : r->black.view),
    };
    gm->group = r2_bind_group(r->device, r->materialLayout, b, 7);
}

int r2_model_upload(R2Renderer *r, R2GpuModel *g)
{
    R2Model *m = &g->model;
    if (!m->nvertices || !m->nindices) return -1;
    g->vertices = r2_buffer(r->device, "vertices", sizeof(R2Vertex) * (uint64_t)m->nvertices, WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
    g->indices = r2_buffer(r->device, "indices", sizeof(uint32_t) * (uint64_t)m->nindices, WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst);
    wgpuQueueWriteBuffer(r->queue, g->vertices, 0, m->vertices, sizeof(R2Vertex) * (size_t)m->nvertices);
    wgpuQueueWriteBuffer(r->queue, g->indices, 0, m->indices, sizeof(uint32_t) * (size_t)m->nindices);
    g->materials = calloc((size_t)(m->nmaterials + 1), sizeof(R2GpuMaterial));
    g->images = calloc((size_t)(m->nimages + 1) * 2, sizeof(R2Texture2));
    if (!g->materials || !g->images) return -1;
    /* the material that stands in for primitives without one */
    for (int i = 0; i < m->nmaterials; i++) {
        const R2Material *mt = &m->materials[i];
        MaterialUniforms u;
        memset(&u, 0, sizeof u);
        memcpy(u.baseColor, mt->baseColor, sizeof u.baseColor);
        memcpy(u.emissive, mt->emissive, 3 * sizeof(float));
        u.emissive[3] = mt->alphaCutoff;
        u.params[0] = mt->metallic; u.params[1] = mt->roughness; u.params[2] = mt->normalScale; u.params[3] = mt->occlusionStrength;
        /* BLEND is drawn as a cut-out (no sorted transparency yet: the exports' blended materials are opaque in practice) */
        u.flags[0] = mt->alphaMode == R2_ALPHA_OPAQUE ? 0 : mt->alphaMode == R2_ALPHA_BLEND && mt->shading == R2_SHADING_BLENDED ? 8 : 1;   /* bit 0: alpha cut out; bit 1: a decal (set below); bit 3: blended */
        u.flags[1] = (uint32_t)mt->lightmapped;
        u.flags[2] = (uint32_t)mt->road;
        u.flags[3] = mt->paintImage >= 0 ? R2_SHADING_PAINT : (uint32_t)mt->shading;   /* car paint: the clear coat; r2_gltf.h R2_SHADING_* */
        /* a car body's tail lights (the pack's models name some: C1_TLGHT, C12_TLGHT1..4, C3_TAILIGHT, C10_BRAKELIGHT; a C*_TAIL is the
         * tail panel or the wing): lit by the car's brake and running lights */
        /* the start line (tools/rebuild/build.py start_check: ShaderNodeTexChecker, scale 2 over the N64 texel uv / 32, colours 0.75 / 0.03):
         * the export carries the material without its chequer */
        if (!strcmp(mt->name, "start_check") && mt->baseColorTexture < 0) u.flags[3] = R2_SHADING_START_CHECK;
        if (mt->paintImage < 0 && mt->name[0] == 'C' && (strstr(mt->name, "TLGHT") || strstr(mt->name, "TAILIGHT") || strstr(mt->name, "BRAKELIGHT"))) {
            /* (a repaintable one keeps its paint: CAR1's C1_TLGHT is its rear side panel, painted the car's third colour) */
            u.flags[3] = R2_SHADING_TAIL_LIGHT;
            g->tailLights = 1;
        }
        R2GpuMaterial *gm = &g->materials[i];
        gm->uniforms = r2_buffer(r->device, "material", sizeof u, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
        wgpuQueueWriteBuffer(r->queue, gm->uniforms, 0, &u, sizeof u);
        gm->alphaMode = mt->alphaMode;
        gm->blended = mt->alphaMode == R2_ALPHA_BLEND && mt->shading == R2_SHADING_BLENDED;
        gm->doubleSided = mt->doubleSided;
        gm->decal = (mt->alphaMode == R2_ALPHA_MASK && (!strncmp(mt->name, "cut_", 4) || mt->road) && strcmp(mt->name, "cut_leaves") != 0) || mt->decal;
        if (gm->decal) { u.flags[0] |= 2u; wgpuQueueWriteBuffer(r->queue, gm->uniforms, 0, &u, sizeof u); }
        if (mt->noFill) { u.flags[0] |= 32u; wgpuQueueWriteBuffer(r->queue, gm->uniforms, 0, &u, sizeof u); }   /* no street fill */
        if (mt->vertexColor) { u.flags[0] |= 16u; wgpuQueueWriteBuffer(r->queue, gm->uniforms, 0, &u, sizeof u); }   /* COLOR_0 in the tangent */
        material_group(r, g, i);
    }
    /* each image once per colour space it is used in (base colour and emissive: sRGB) */
    unsigned char *wanted = calloc((size_t)(m->nimages + 1) * 2, 1);
    for (int i = 0; wanted && i < m->nmaterials; i++) {
        const R2Material *mt = &m->materials[i];
        const int refs[5] = { mt->baseColorTexture, mt->metallicRoughnessTexture, mt->normalTexture, mt->emissiveTexture, mt->occlusionTexture };
        const int srgb[5] = { 1, 0, 0, 1, 0 };
        for (int k = 0; k < 5; k++) {
            if (refs[k] < 0 || refs[k] >= m->ntextures) continue;
            int image = m->textures[refs[k]].image;
            if (image < 0 || image >= m->nimages) continue;
            wanted[image * 2 + srgb[k]] = 1;
        }
        if (mt->paintImage >= 0 && mt->paintImage < m->nimages) wanted[mt->paintImage * 2] = 1;
    }
    for (int i = 0; wanted && i < m->nmaterials; i++)
        for (int s = 0; s < m->nimages * 2; s++)
            if (wanted[s] && material_uses(&m->materials[i], m, s)) g->materials[i].pendingTextures++;
    for (int s = 0; wanted && s < m->nimages * 2; s++)
        if (wanted[s]) request_image(r, g, s);
    free(wanted);
    g->ready = 1;
    long tris = (long)m->nindices / 3;
    R2_LOG("%s: %u vertices, %ld triangles, %d primitives, %d materials, %d images, %d lights", g->path, m->nvertices, tris,
           m->nprimitives, m->nmaterials, m->nimages, m->nlights);
    return 0;
}

void r2_model_release(R2GpuModel *g)
{
    if (g->vertices) wgpuBufferRelease(g->vertices);
    if (g->indices) wgpuBufferRelease(g->indices);
    for (int i = 0; g->materials && i < g->model.nmaterials; i++) {
        if (g->materials[i].group) wgpuBindGroupRelease(g->materials[i].group);
        if (g->materials[i].uniforms) wgpuBufferRelease(g->materials[i].uniforms);
    }
    for (int i = 0; g->images && i < g->model.nimages * 2; i++) r2_texture_free(&g->images[i]);
    free(g->materials); free(g->images);
    r2_model_free(&g->model);
    memset(g, 0, sizeof *g);
}

/* ---------------------------------------------------------------- drawing */

static int outside(const float m[16], const float lo[3], const float hi[3])
{
    int out[6] = { 0, 0, 0, 0, 0, 0 };
    for (int k = 0; k < 8; k++) {
        float p[4] = { k & 1 ? hi[0] : lo[0], k & 2 ? hi[1] : lo[1], k & 4 ? hi[2] : lo[2], 1 }, c[4];
        m4_vec4(m, p, c);
        out[0] += c[0] < -c[3]; out[1] += c[0] > c[3]; out[2] += c[1] < -c[3]; out[3] += c[1] > c[3]; out[4] += c[3] <= 0 && c[2] < 0;
        out[5] += c[2] > c[3] && c[3] > 0;
    }
    for (int k = 0; k < 6; k++) if (out[k] == 8) return 1;
    return 0;
}

void r2_draw_model(R2Renderer *r, WGPURenderPassEncoder pass, const R2GpuModel *g, uint32_t object, const float *cullViewProj, int pipelineSet)
{
    if (!g->ready || !g->vertices || !g->indices) return;
    const R2Model *m = &g->model;
    wgpuRenderPassEncoderSetVertexBuffer(pass, 0, g->vertices, 0, WGPU_WHOLE_SIZE);
    wgpuRenderPassEncoderSetIndexBuffer(pass, g->indices, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
    int bound = -1;
    float model[16];
    memcpy(model, r->objectModel[object], sizeof model);
    for (int i = 0; i < m->nprimitives; i++) {
        const R2Primitive *p = &m->primitives[i];
        if (p->material < 0 || p->material >= m->nmaterials) continue;
        if (cullViewProj) {
            float mvp[16];
            m4_mul(cullViewProj, model, mvp);
            if (outside(mvp, p->lo, p->hi)) continue;
        }
        const R2GpuMaterial *gm = &g->materials[p->material];
        int ds = gm->doubleSided ? 1 : 0, k = ds + 2 * (gm->decal ? 1 : 0);
        if (gm->blended != (pipelineSet == 4)) continue;   /* blended surfaces: only in the blended set (4), after the opaque */
        WGPURenderPipeline pl = pipelineSet == 0 ? r->shadowPipeline[ds] : pipelineSet == 1 ? r->prepassPipeline[k] :
                                pipelineSet == 2 ? r->forwardPipeline[k] : pipelineSet == 4 ? r->blendPipeline[ds] : r->capturePipeline[ds];
        k += pipelineSet == 4 ? 8 : 0;
        if (bound != k) { wgpuRenderPassEncoderSetPipeline(pass, pl); bound = k; }
        wgpuRenderPassEncoderSetBindGroup(pass, 1, gm->group, 0, NULL);
        wgpuRenderPassEncoderDrawIndexed(pass, p->indexCount, 1, p->firstIndex, 0, object);
    }
}
