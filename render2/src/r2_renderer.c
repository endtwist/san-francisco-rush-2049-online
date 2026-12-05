/* render2/src/r2_renderer.c — the public API (render2.h): creation, the scene, the cars, each frame */
#include "r2_internal.h"
#include "r2_math.h"

#include <stdlib.h>
#include <string.h>

static R2Texture2 solid(R2Renderer *r, const char *label, const uint8_t rgba[4])
{
    R2Texture2 t = r2_texture(r->device, label, 1, 1, 1, 1, WGPUTextureFormat_RGBA8Unorm, WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst,
                              WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = t.texture;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = 4;
    layout.rowsPerImage = 1;
    WGPUExtent3D size = { 1, 1, 1 };
    wgpuQueueWriteTexture(r->queue, &dst, rgba, 4, &layout, &size);
    return t;
}

R2Renderer *render2_create(WGPUInstance instance, WGPUDevice device, const R2Output *out)
{
    R2Renderer *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->instance = instance;
    r->device = device;
    r->queue = wgpuDeviceGetQueue(device);
    r->out = *out;
    r->timestamps = wgpuDeviceHasFeature(device, WGPUFeatureName_TimestampQuery);
    r2_settings_defaults(r);
    r->linearRepeat = r2_sampler(device, WGPUAddressMode_Repeat, WGPUFilterMode_Linear, WGPUCompareFunction_Undefined, 8);
    r->linearClamp = r2_sampler(device, WGPUAddressMode_ClampToEdge, WGPUFilterMode_Linear, WGPUCompareFunction_Undefined, 1);
    r->pointClamp = r2_sampler(device, WGPUAddressMode_ClampToEdge, WGPUFilterMode_Nearest, WGPUCompareFunction_Undefined, 1);
    r->shadowCompare = r2_sampler(device, WGPUAddressMode_ClampToEdge, WGPUFilterMode_Linear, WGPUCompareFunction_Less, 1);
    const uint8_t white[4] = { 255, 255, 255, 255 }, flat[4] = { 128, 128, 255, 255 }, black[4] = { 0, 0, 0, 0 };
    r->white = solid(r, "white", white);
    r->flatNormal = solid(r, "flat normal", flat);
    r->black = solid(r, "black", black);
    r->lightmap = solid(r, "no lightmap", black);
    r->blackCube = r2_texture(device, "no probes", 1, 1, 6, 1, WGPUTextureFormat_RGBA16Float, WGPUTextureUsage_TextureBinding,
                              WGPUTextureDimension_2D, WGPUTextureViewDimension_CubeArray);
    r->depthDummy = r2_texture(device, "no shadow", 1, 1, 1, 1, WGPUTextureFormat_Depth32Float, WGPUTextureUsage_TextureBinding,
                               WGPUTextureDimension_2D, WGPUTextureViewDimension_2DArray);
    r->sky = r2_texture(device, "no sky", 1, 1, 1, 1, WGPUTextureFormat_RGBA16Float, WGPUTextureUsage_TextureBinding,
                        WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    r->lut3d = r2_texture(device, "no lut", 2, 2, 2, 1, WGPUTextureFormat_RGBA16Float, WGPUTextureUsage_TextureBinding,
                          WGPUTextureDimension_3D, WGPUTextureViewDimension_3D);
    r->shadowMap = r2_texture(device, "moon shadow", R2_SHADOW_SIZE, R2_SHADOW_SIZE, R2_CASCADES, 1, WGPUTextureFormat_Depth32Float,
                              WGPUTextureUsage_TextureBinding | WGPUTextureUsage_RenderAttachment, WGPUTextureDimension_2D,
                              WGPUTextureViewDimension_2DArray);
    for (int c = 0; c < R2_CASCADES; c++) r->shadowLayers[c] = r2_view(r->shadowMap.texture, WGPUTextureViewDimension_2D, 0, 1, c, 1);
    WGPUBufferUsage storage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    r->frameUniforms = r2_buffer(device, "frame", 4096, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    r->lightBuffer = r2_buffer(device, "lights", sizeof(R2GpuLight) * R2_MAX_LIGHTS, storage);
    int clusters = R2_CLUSTER_X * R2_CLUSTER_Y * R2_CLUSTER_Z;
    r->clusterRanges = r2_buffer(device, "cluster ranges", 8 * (uint64_t)clusters, storage);
    r->clusterLights = r2_buffer(device, "cluster lights", 4 * (uint64_t)clusters * 48, storage);
    r->clusterCounter = r2_buffer(device, "cluster counter", 16, storage);
    r->objectBuffer = r2_buffer(device, "objects", 192 * R2_MAX_OBJECTS, storage);
    r->shadowPassUniforms = r2_buffer(device, "shadow passes", 256 * (uint64_t)R2_SHADOW_SLOTS, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    r->lightFaces = r2_buffer(device, "light faces", 80 * 6 * (uint64_t)R2_MAX_LIGHTS, storage);
    r->lightAtlas = r2_texture(device, "light shadows", 1, 1, 1, 1, WGPUTextureFormat_Depth32Float, WGPUTextureUsage_TextureBinding,
                               WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    r->depthDummy2D = r2_view(r->depthDummy.texture, WGPUTextureViewDimension_2D, 0, 1, 0, 1);
    m4_identity(r->objectModel[0]);
    m4_identity(r->objectPrevModel[0]);
    r2_scene_init(r);
    r2_cars_init(r);
    r2_track_init(r);
    R2Bind sb[1] = { R2_BUF_SIZED(0, r->shadowPassUniforms, 64) };
    r->shadowPassGroup = r2_bind_group(device, r->shadowPassLayout, sb, 1);
    r2_brdf_lut(r);
    r2_probes_init(r);
    r2_passes_init(r);
    r->frameGroupsDirty = 1;
    return r;
}

void render2_destroy(R2Renderer *r)
{
    if (!r) return;
    r2_model_release(&r->world);
    for (int i = 0; i < r->ncarModels; i++) r2_model_release(&r->cars[i]);
    for (int i = 0; i < r->nmeshes; i++) r2_model_release(&r->meshes[i]);
    r2_model_release(&r->cardModel);
    r2_graph_free(&r->graph);
    free(r);   /* the device owns the rest; the host drops the device */
}

int render2_load_scene(R2Renderer *r, const char *folder) { r2_assets_load_scene(r, folder); return 0; }

float render2_load_progress(const R2Renderer *r)
{
    return r->totalLoads ? 1.0f - (float)r->pendingLoads / (float)r->totalLoads : 0.0f;
}

int render2_ready(const R2Renderer *r) { return r->world.ready && r->pendingLoads == 0 && r->probesCaptured; }

void render2_pump(R2Renderer *r)
{
    if (r->world.ready && r->pendingLoads == 0 && !r->probesCaptured && r->sky.width > 1) {
        if (!r->graph.allocated) { r2_graph_allocate(r, &r->graph, r->out.width, r->out.height); r2_passes_bind(r); }
        r2_shadow_cascades(r);
        if (!r->lightShadowsBaked) r2_light_shadows_bake(r);
        r2_probes_capture(r);
    }
}

void render2_resize(R2Renderer *r, int width, int height) { r->out.width = width; r->out.height = height; }

int render2_car_model(R2Renderer *r, const char *glbPath)
{
    if (r->ncarModels >= R2_MAX_CARS) return -1;
    r2_assets_load_car(r, r->ncarModels, glbPath);
    return r->ncarModels++;
}

/* drawable: loaded with every texture in (a body drawn before its textures came read white) */
int render2_car_ready(const R2Renderer *r, int model)
{
    if (model < 0 || model >= r->ncarModels || !r->cars[model].ready) return 0;
    const R2GpuModel *g = &r->cars[model];
    for (int i = 0; i < g->model.nmaterials; i++) if (g->materials[i].pendingTextures > 0) return 0;
    return 1;
}

void render2_set_cars(R2Renderer *r, const R2Car *cars, int count)
{
    if (count > R2_MAX_CARS) count = R2_MAX_CARS;
    for (int i = 0; i < count; i++) {
        memcpy(r->objectPrevModel[1 + i], i < r->ncars ? r->objectModel[1 + i] : cars[i].world, sizeof(float) * 16);
        memcpy(r->objectModel[1 + i], cars[i].world, sizeof(float) * 16);
        r->carState[i] = cars[i];
    }
    r->ncars = count;
}

void render2_debug_view(R2Renderer *r, int view) { r->debugView = view; r->historyValid = 0; }

int render2_pass_times(const R2Renderer *r, const char **names, float *ms, int max)
{
    if (!r->graph.measured) return 0;
    int n = 0;
    for (int p = 0; p < r->graph.npasses && n < max; p++) { names[n] = r->graph.passes[p].name; ms[n] = (float)r->graph.passMs[p]; n++; }
    return n;
}

static void camera_matrices(R2Renderer *r, const R2Camera *cam)
{
    r->camera = *cam;
    float up[3] = { cam->up[0], cam->up[1], cam->up[2] };
    if (up[0] == 0 && up[1] == 0 && up[2] == 0) up[1] = 1;
    m4_look(cam->eye, cam->forward, up, r->view);
    float aspect = cam->aspect > 0 ? cam->aspect : (float)r->out.width / (float)(r->out.height > 0 ? r->out.height : 1);
    m4_perspective_reversed(cam->fovY, aspect, cam->nearZ > 0 ? cam->nearZ : 0.1f, r->unjittered);
    r->unjittered[8] = -cam->centre[0];   /* NDC += centre (w = -z view) */
    r->unjittered[9] = -cam->centre[1];
    memcpy(r->prevJitter, r->jitter, sizeof r->jitter);
    int i8 = (int)(r->frameIndex % 8) + 1;
    r->jitter[0] = (r2_halton(i8, 2) - 0.5f) * 2.0f / (float)r->out.width;
    r->jitter[1] = (r2_halton(i8, 3) - 0.5f) * 2.0f / (float)r->out.height;
    memcpy(r->proj, r->unjittered, sizeof r->proj);
    r->proj[8] = -cam->centre[0] - r->jitter[0];   /* clip.xy += (centre + jitter) * w (w = -z view) */
    r->proj[9] = -cam->centre[1] - r->jitter[1];
    m4_inverse(r->view, r->invView);
    m4_mul(r->unjittered, r->view, r->viewProj);   /* unjittered: the culling's */
}

void render2_frame(R2Renderer *r, const R2Camera *camera, WGPUTextureView target, double dt)
{
    r->time += dt;
    r->targetView = target;
    render2_pump(r);
    int resized = r2_graph_allocate(r, &r->graph, r->out.width, r->out.height);
    if (resized || r->frameGroupsDirty) { r2_passes_bind(r); r->frameGroupsDirty = 0; r->historyValid = 0; }
    camera_matrices(r, camera);
    r2_cars_frame(r);
    r2_contact_frame(r);
    r2_shadow_cascades(r);
    for (int c = 0; c < R2_CASCADES; c++) wgpuQueueWriteBuffer(r->queue, r->shadowPassUniforms, (uint64_t)c * 256, r->cascades[c], 64);
    r2_write_frame_uniforms(r, r->view, r->proj, r->unjittered, 0, r->out.width, r->out.height);
    r2_pass_params(r);
    uint32_t zero[4] = { 0, 0, 0, 0 };
    wgpuQueueWriteBuffer(r->queue, r->clusterCounter, 0, zero, sizeof zero);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(r->device, NULL);
    r2_graph_execute(r, &r->graph, enc);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuQueueSubmit(r->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    wgpuCommandEncoderRelease(enc);
    r2_graph_after_submit(r, &r->graph);
    /* history for the next frame */
    m4_mul(r->unjittered, r->view, r->prevViewProj);
    for (int i = 0; i < 1 + r->ncars; i++) memcpy(r->objectPrevModel[i], r->objectModel[i], sizeof(float) * 16);
    r->historyValid = 1;
    r->frameIndex++;
    r->overlayOn = 0;   /* the host's 2D layer: set again for each frame that has one */
}

WGPUTexture render2_overlay_texture(R2Renderer *r)
{
    if (!r->overlay.texture) return NULL;
    r->overlayOn = 1;
    return r->overlay.texture;
}
